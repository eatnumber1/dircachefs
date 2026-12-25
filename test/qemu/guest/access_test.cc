// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Who may read, write and list what, through dcfs and natively on the backing
// filesystem: one user, one right (mode, access list, capability, supplementary
// group), one operation; dcfs answers as the backing does. Each case runs on an
// object dcfs has not seen and on one another user's open made it cache. The
// objects are made on the backing itself before dcfs mounts it (on NFS in the
// server's own directory, where an access list can be set). F1628: dcfs's
// kernel check knows CAP_DAC_READ_SEARCH and a 17th group, which the server
// does not: AUTH_SYS sends the first 16 of the sorted list, so the group with
// the right has the HIGHEST gid; the lowest is the counterpart.
#include <fcntl.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <sys/wait.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/escaping.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/nfs_backing.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::HasSubstr;

constexpr std::string_view kMnt = "/mnt";
// chosen: a directory is made closed, then given its mode.
constexpr mode_t kClosedDirMode = 0700;
constexpr mode_t kNewDirMode = 0755;
constexpr std::string_view kTestutil = "/test/data/testutil";

// The users: alice owns things, bob is another user, dan holds one capability
// or many groups.
constexpr uid_t kAlice = 1000;
constexpr uid_t kBob = 1001;
constexpr uid_t kDan = 1003;
// The user the NFS server lists when it runs --manage-gids (nfs_backing.h).
constexpr uid_t kErin = kNfsManagedUser;
// A group only this guest's client knows: the server's group database has
// none of this number.
constexpr gid_t kClientOnlyGroup = 7001;
// chosen: AUTH_SYS sends sixteen groups (RFC 5531, 8.1: at most 16 gids).
constexpr size_t kAuthSysGroups = 16;
// chosen: dan's groups are 6001 to 6017, one more than AUTH_SYS carries.
constexpr gid_t kFirstGroup = 6001;
constexpr gid_t kLastGroup = kFirstGroup + kAuthSysGroups;
// CAP_DAC_READ_SEARCH (<linux/capability.h>).
constexpr int kCapDacReadSearch = 2;
constexpr int kNoCapability = -1;

// An entry of an access list in its xattr form (struct posix_acl_xattr_header,
// version 2, then 8-byte entries, little-endian), as hex.
constexpr uint16_t kUserObj = 0x01;
constexpr uint16_t kUser = 0x02;
constexpr uint16_t kGroupObj = 0x04;
constexpr uint16_t kMask = 0x10;
constexpr uint16_t kOther = 0x20;
constexpr uint32_t kNoId = 0xffffffff;

struct AclEntry {
  uint16_t tag;
  uint16_t perm;
  uint32_t id;
};

constexpr uint64_t kAclVersion = 2;
constexpr int kVersionWidth = 4;  // the header is its u32 version
constexpr int kTagWidth = 2;
constexpr int kPermWidth = 2;
constexpr int kIdWidth = 4;
constexpr int kBitsPerByte = 8;
constexpr uint64_t kByteMask = 0xff;

std::string AclBytes(const std::vector<AclEntry> &entries) {
  std::string bytes;
  auto le = [&bytes](uint64_t value, int width) {
    for (int i = 0; i < width; ++i) {
      bytes.push_back(
          static_cast<char>((value >> (kBitsPerByte * i)) & kByteMask));
    }
  };
  le(kAclVersion, kVersionWidth);
  for (const AclEntry &entry : entries) {
    le(entry.tag, kTagWidth);
    le(entry.perm, kPermWidth);
    le(entry.id, kIdWidth);
  }
  return bytes;
}

std::vector<uint8_t> AsBytes(const std::string &text) {
  return {text.begin(), text.end()};
}

enum class Op { kRead, kWrite, kList, kSetAcl, kCreate };

struct Who {
  uid_t uid;
  gid_t gid;
  std::string groups;  // "-" or a comma-separated list
  int capability;
};

constexpr uid_t kRoot = 0;
const Who kRootWho = {
    .uid = kRoot, .gid = kRoot, .groups = "-", .capability = kNoCapability};

struct Case {
  std::string name;
  Who who;
  Op op;
  bool directory;
  uid_t owner;
  gid_t group;
  mode_t mode;
  std::vector<AclEntry> access = {};    // the access list, if any
  std::vector<AclEntry> defaults = {};  // the default list, if any
  // On NFS the native answer must be a refusal: the proof that the case judges
  // something (the server does not know what dcfs's kernel check does).
  bool native_refused_on_nfs = false;
};

// The tables are read by column: modes, permission bits and ids are the data,
// and a field name on every cell would hide it.
// NOLINTBEGIN(cppcoreguidelines-avoid-magic-numbers,modernize-use-designated-initializers)

// The groups of dan, in an order that is not sorted.
std::string DansGroups() {
  std::vector<std::string> groups;
  for (gid_t gid = kLastGroup; gid >= kFirstGroup; --gid) {
    groups.push_back(absl::StrCat(gid));
  }
  std::swap(groups.front(), groups[groups.size() / 2]);
  return absl::StrJoin(groups, ",");
}

// The list a user sets through the mount: both backings refuse it alike.
std::string SetAclValue() {
  return absl::BytesToHexString(AclBytes({{kUserObj, 6, kNoId},
                                          {kUser, 4, kBob},
                                          {kGroupObj, 4, kNoId},
                                          {kMask, 4, kNoId},
                                          {kOther, 4, kNoId}}));
}

const std::vector<Case> &Cases() {
  static const absl::NoDestructor<std::vector<Case>> kCases([] {
    Who bob = {kBob, kBob, "-", kNoCapability};
    Who alice = {kAlice, kAlice, "-", kNoCapability};
    Who capable = {kDan, kDan, "-", kCapDacReadSearch};
    Who many = {kDan, kDan, DansGroups(), kNoCapability};
    // alice 0664 with bob denied by name; root 0640 with bob granted read.
    std::vector<AclEntry> deny = {{kUserObj, 6, kNoId},
                                  {kUser, 0, kBob},
                                  {kGroupObj, 4, kNoId},
                                  {kMask, 6, kNoId},
                                  {kOther, 4, kNoId}};
    std::vector<AclEntry> grant = {{kUserObj, 6, kNoId},
                                   {kUser, 4, kBob},
                                   {kGroupObj, 4, kNoId},
                                   {kMask, 4, kNoId},
                                   {kOther, 0, kNoId}};
    std::vector<AclEntry> deny_list = {{kUserObj, 7, kNoId},
                                       {kUser, 0, kBob},
                                       {kGroupObj, 5, kNoId},
                                       {kMask, 5, kNoId},
                                       {kOther, 5, kNoId}};
    std::vector<AclEntry> inherit = {
        {kUserObj, 7, kNoId}, {kGroupObj, 7, kNoId}, {kOther, 7, kNoId}};
    std::vector<Case> out;
    out.push_back(
        {"acl_deny_read", bob, Op::kRead, false, kAlice, kAlice, 0664, deny});
    out.push_back({"acl_grant_read", bob, Op::kRead, false, 0, 0, 0640, grant});
    out.push_back(
        {"acl_grant_write", bob, Op::kWrite, false, 0, 0, 0640, grant});
    out.push_back(
        {"acl_deny_list", bob, Op::kList, true, 0, 0, 0755, deny_list});
    out.push_back({"acl_set_through_the_mount", alice, Op::kSetAcl, false,
                   kAlice, kAlice, 0664});
    out.push_back({"acl_default_inherited",
                   alice,
                   Op::kCreate,
                   true,
                   kAlice,
                   kAlice,
                   0755,
                   {},
                   inherit});
    // CAP_DAC_READ_SEARCH: the right of a capability the server cannot see.
    out.push_back({"cap_read",
                   capable,
                   Op::kRead,
                   false,
                   kAlice,
                   kAlice,
                   0600,
                   {},
                   {},
                   true});
    out.push_back(
        {"cap_write", capable, Op::kWrite, false, kAlice, kAlice, 0600});
    out.push_back({"cap_list",
                   capable,
                   Op::kList,
                   true,
                   kAlice,
                   kAlice,
                   0700,
                   {},
                   {},
                   true});
    // The 17th group: the group with the right has the highest gid.
    out.push_back({"group17_read",
                   many,
                   Op::kRead,
                   false,
                   0,
                   kLastGroup,
                   0040,
                   {},
                   {},
                   true});
    out.push_back({"group17_write",
                   many,
                   Op::kWrite,
                   false,
                   0,
                   kLastGroup,
                   0020,
                   {},
                   {},
                   true});
    out.push_back({"group17_list",
                   many,
                   Op::kList,
                   true,
                   0,
                   kLastGroup,
                   0050,
                   {},
                   {},
                   true});
    // The counterpart: the same right in the lowest gid is let in by both.
    out.push_back(
        {"group1_read", many, Op::kRead, false, 0, kFirstGroup, 0040});
    out.push_back(
        {"group1_write", many, Op::kWrite, false, 0, kFirstGroup, 0020});
    out.push_back({"group1_list", many, Op::kList, true, 0, kFirstGroup, 0050});
    return out;
  }());
  return *kCases;
}
// NOLINTEND(cppcoreguidelines-avoid-magic-numbers,modernize-use-designated-initializers)

std::string Variant(const Case &c, bool cached) {
  return absl::StrCat(c.name, cached ? "_cached" : "_fresh");
}

// Makes the object of `c` on the backing filesystem itself, as root.
absl::Status MakeObject(const Case &c, std::string_view path) {
  if (c.directory) {
    RETURN_IF_ERROR(BackingMkdirat(DirFd::kCwd, path, kClosedDirMode));
  } else {
    RETURN_IF_ERROR(WriteFile(path, "data\n"));
  }
  RETURN_IF_ERROR(BackingFchownat(DirFd::kCwd, path, c.owner, c.group, 0));
  RETURN_IF_ERROR(BackingFchmodat(DirFd::kCwd, path, c.mode, 0));
  if (!c.access.empty()) {
    RETURN_IF_ERROR(BackingSetxattr(path, "system.posix_acl_access",
                                    AsBytes(AclBytes(c.access)), 0));
  }
  if (!c.defaults.empty()) {
    RETURN_IF_ERROR(BackingSetxattr(path, "system.posix_acl_default",
                                    AsBytes(AclBytes(c.defaults)), 0));
  }
  return absl::OkStatus();
}

// `command` run as `who` through testutil: the exit and the output, with
// `path` made out of it as `label`.
std::string RunAs(const Who &who, const std::vector<std::string> &command,
                  std::string_view path, std::string_view label) {
  std::vector<std::string> argv = {"testutil"};
  if (who.capability == kNoCapability) {
    argv.emplace_back("runas");
  } else {
    argv.emplace_back("runascap");
    argv.emplace_back(absl::StrCat(who.capability));
  }
  argv.emplace_back(absl::StrCat(who.uid));
  argv.emplace_back(absl::StrCat(who.gid));
  argv.emplace_back(who.groups);
  argv.emplace_back("--");
  argv.insert(argv.end(), command.begin(), command.end());
  absl::StatusOr<ProgramRun> run =
      RunProgram(std::string(kTestutil), argv, Capture::kOutput);
  if (!run.ok()) return absl::StrCat("not run: ", run.status().ToString());
  std::string text =
      absl::StrReplaceAll(run->output, {{std::string(path), label}});
  return absl::StrCat("exit=", WEXITSTATUS(run->wait_status), " ",
                      absl::StripAsciiWhitespace(text));
}

constexpr std::string_view kCreateScript =
    R"(umask 022 && touch "$0/f$1" && mkdir "$0/d$1" && stat -c '%a' "$0/f$1" "$0/d$1")";

// What running `op` as `who` on `path` says.
std::string Answer(const Who &who, Op op, std::string_view path,
                   std::string_view tag) {
  std::string p(path);
  std::vector<std::string> command;
  switch (op) {
    case Op::kRead:
      command = {"cat", p};
      break;
    case Op::kWrite:
      command = {"sh", "-c", R"(: >> "$0")", p};
      break;
    case Op::kList:
      command = {"ls", "-1", p};
      break;
    case Op::kSetAcl:
      command = {std::string(kTestutil), "setxattrhex", p,
                 "system.posix_acl_access", SetAclValue()};
      break;
    case Op::kCreate:
      command = {"sh", "-c", std::string(kCreateScript), p, std::string(tag)};
      break;
  }
  return RunAs(who, command, path, "PATH");
}

struct Param {
  size_t index;
  bool cached;
};

std::string ParamName(const ::testing::TestParamInfo<Param> &info) {
  return Variant(Cases()[info.param.index], info.param.cached);
}

std::vector<Param> Params() {
  std::vector<Param> params;
  for (size_t i = 0; i < Cases().size(); ++i) {
    params.push_back({.index = i, .cached = false});
    params.push_back({.index = i, .cached = true});
  }
  return params;
}

struct Suite {
  std::string src;
  std::unique_ptr<DcfsMount> absl_nullable mount;
  bool nfs = false;
  // The server of the guest runs rpc.mountd --manage-gids (nfs_manage_gids=1
  // on the kernel command line).
  bool manage_gids = false;
};

Suite &State() {
  static absl::NoDestructor<Suite> state;
  return *state;
}

// A difference that is known and declared: on NFS, where the server cannot be
// told what dcfs's kernel check decides alone, the case's two answers are
// exactly these; if they become equal, or another pair, the case fails, so
// that a declaration is taken out once it holds no more.
struct Known {
  std::string row;
  std::string reason;
  std::string backing;
  std::string dcfs;
  // The kernel release the difference is seen on, by prefix; every kernel
  // when empty.
  std::string kernel = {};
  // Seen only where the server replaces the group list of a request with its
  // own (rpc.mountd --manage-gids).
  bool manage_gids = false;
};

// Whether the running kernel's release starts with `prefix` (every kernel
// when it is empty).
bool KernelIs(std::string_view prefix) {
  absl::StatusOr<struct utsname> name = syscalls::uname();
  return name.ok() && absl::StartsWith(name->release, prefix);
}

// A known difference of the listing cases (the table of Cases) on the 7.3
// kernel: the mount and dcfs both refuse with EACCES, and the call that
// refuses differs: the 7.3 client refuses at the stat of the directory (ls
// prints "ls: PATH: ..."), dcfs at the open, as the 6.12 and 6.18 mounts do.
// Where ext4 refuses (acl_deny_list_cached) its answer is dcfs's; where it
// lists (cap_list_cached, group17_list_cached) the refusal is the mount's and
// dcfs gives the mount's answer by the other call. Russ, 2026-12-25: "where
// the behavior of the two differ, DCFS is allowed to pick either behavior,
// whichever is more reasonable or more efficient".
const absl::flat_hash_map<std::string, Known> &KnownListMessages() {
  static const absl::NoDestructor<absl::flat_hash_map<std::string, Known>>
      kKnown([] {
        absl::flat_hash_map<std::string, Known> known;
        constexpr std::string_view kReason =
            "both refuse with EACCES, the call that refuses differs: the "
            "7.3 client at the stat of the directory, dcfs at the open";
        for (std::string_view name : {"acl_deny_list_cached", "cap_list_cached",
                                      "group17_list_cached"}) {
          known[name] = {"none", std::string(kReason),
                         "exit=1 ls: PATH: Permission denied",
                         "exit=1 ls: can't open 'PATH': Permission denied",
                         "7.3."};
        }
        return known;
      }());
  return *kKnown;
}

class AccessTest : public ::testing::TestWithParam<Param> {
 public:
  static void SetUpTestSuite() {
    absl::StatusOr<std::string> mode = BackingMode();
    ASSERT_THAT(mode, IsOk());
    State().nfs = *mode == "nfs42";
    State().src = absl::StrCat(TestTmp(), "/src");
    std::string server = absl::StrCat(BackingServerDir(), "/src");
    ASSERT_THAT(Mkdir(server), IsOk());
    for (const Case &c : Cases()) {
      for (bool cached : {false, true}) {
        ASSERT_THAT(
            MakeObject(c, absl::StrCat(server, "/", Variant(c, cached))),
            IsOk())
            << Variant(c, cached);
      }
    }
    syscalls::sync();
    ASSERT_OK_AND_ASSIGN(State().mount,
                         DcfsMount::Start({.source = State().src,
                                           .mountpoint = std::string(kMnt),
                                           .cache_db = "/cache/dcfs.db"}));
  }

  static void TearDownTestSuite() {
    if (State().mount != nullptr) {
      EXPECT_THAT(State().mount->Unmount(), IsOk());
    }
  }
};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(AccessTest, DcfsAnswersAsTheBackingDoes) {
  const Case &c = Cases()[GetParam().index];
  std::string name = Variant(c, GetParam().cached);
  std::string native = absl::StrCat(State().src, "/", name);
  std::string served = absl::StrCat(kMnt, "/", name);
  // Another user's open first: dcfs has cached the object when the case asks.
  if (GetParam().cached) {
    std::vector<std::string> open = {
        "sh", "-c", R"(cat "$0" >/dev/null 2>&1; ls "$0" >/dev/null 2>&1)",
        served};
    RunProgram("/bin/sh", open, Capture::kOutput).IgnoreError();
  }
  std::string backing = Answer(c.who, c.op, native, "n");
  std::string through_dcfs = Answer(c.who, c.op, served, "s");
  // What each says, in the log: a case that only agrees on an error of its own
  // would pass too.
  absl::PrintF("ANSWER %s\n  backing: %s\n  dcfs:    %s\n", name,
               absl::CEscape(backing), absl::CEscape(through_dcfs));
  if (c.native_refused_on_nfs && State().nfs) {
    EXPECT_THAT(backing, HasSubstr("Permission denied"))
        << "the server grants it, so the case judges nothing";
  }
  auto declared = KnownListMessages().find(name);
  if (declared != KnownListMessages().end() && State().nfs &&
      KernelIs(declared->second.kernel)) {
    const Known &known = declared->second;
    EXPECT_EQ(backing, known.backing) << name << ": " << known.row;
    EXPECT_EQ(through_dcfs, known.dcfs) << name << ": " << known.row;
    EXPECT_NE(backing, through_dcfs)
        << name << ": the answers are equal now; take the declaration ("
        << known.row << ": " << known.reason << ") out";
    return;
  }
  EXPECT_EQ(through_dcfs, backing) << name;
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(Cases, AccessTest, ::testing::ValuesIn(Params()),
                         ParamName);

// --- What opens nothing, and the path --------------------------------------
//
// Create, unlink, rename, mkdir, rmdir, link, symlink in a directory; chmod,
// chown, utimes, truncate by path, user.* xattrs; readlink and stat in a
// directory without search right; the path to a file through a closed
// directory; access(2) and chdir(2); user.* xattrs of a file whose contents
// the server refuses; execve of a file only its owner may read. Each is made
// afresh on the backing for each case and for each side (the backing and
// dcfs), and what a case leaves on the backing is compared as well as its
// answer.

constexpr int kCapDacOverride = 1;
constexpr int kCapFowner = 3;
struct Obj {
  std::string path;  // below the case's directory
  char kind;         // d directory, f file, l symlink, x executable
  uid_t owner;
  gid_t group;
  mode_t mode;
  std::string text = {};  // a file's contents, a symlink's target
  bool xattr = false;     // user.t on it
};

struct Scenario {
  std::string name;
  Who who;
  std::string script;  // `sh -c`, $0 is the case's directory
  std::vector<Obj> objects;
  bool mutates;  // a change on the backing is meant
  // Compared by exit and errno, not by the tool's words (busybox says "can't
  // stat" or "can't remove" by which step fails first).
  bool by_errno = false;
  // The right comes by a supplementary group the client alone knows. A server
  // that takes the groups of the request (the default) sees it; one that runs
  // --manage-gids does not (net/sunrpc/svcauth_unix.c: the cache entry of the
  // uid replaces the list of the request), and the native NFS client takes the
  // server's answer: for a directory it asks (fs/nfs/dir.c: nfs_permission,
  // nfs_do_access: an ACCESS call, whose reply the cached right is), and where
  // it asks nothing (a directory written, not read) the server's operation
  // says EACCES. So on NFS the backing answers as the server's groups say.
  bool client_group_only = false;
};

struct Kind {
  std::string name;
  Who who;
  gid_t group;
  mode_t dir_mode;
  mode_t closed_mode;  // no search right
  uid_t file_owner;
  gid_t file_group;
  mode_t file_mode;
};

struct Operation {
  std::string name;
  std::string script;
  bool mutates;
  bool closed;  // the directory without search right
};

// The tables are read by column: modes, permission bits and ids are the data,
// and a field name on every cell would hide it.
// NOLINTBEGIN(cppcoreguidelines-avoid-magic-numbers,modernize-use-designated-initializers)

// Whether the tool's words are left out of the comparison of an operation.
bool ErrnoOnly(std::string_view op) {
  return op == "unlink" || op == "rename" || op == "rename_across" ||
         op == "link";
}

std::vector<Obj> DirectoryObjects(const Kind &k, bool closed, mode_t sticky) {
  mode_t mode = (closed ? k.closed_mode : k.dir_mode) | sticky;
  return {{"d", 'd', kRoot, k.group, mode},
          {"d2", 'd', kRoot, k.group, mode},
          {"d/f", 'f', k.file_owner, k.file_group, k.file_mode, "data\n", true},
          {"d/s", 'd', kRoot, kRoot, 0755},
          {"d/l", 'l', kRoot, kRoot, 0777, "f"}};
}

const std::vector<Scenario> &Scenarios() {
  static const absl::NoDestructor<std::vector<Scenario>> kScenarios([] {
    Who many = {kDan, kDan, DansGroups(), kNoCapability};
    Who bob = {kBob, kBob, "-", kNoCapability};
    auto capable = [](int cap) { return Who{kDan, kDan, "-", cap}; };
    std::vector<Kind> kinds = {
        {"group17", many, kLastGroup, 0070, 0060, kRoot, kLastGroup, 0060},
        {"group1", many, kFirstGroup, 0070, 0060, kRoot, kFirstGroup, 0060},
        {"cap_read_search", capable(kCapDacReadSearch), kRoot, 0700, 0600,
         kRoot, kRoot, 0600},
        {"cap_override", capable(kCapDacOverride), kRoot, 0700, 0600, kRoot,
         kRoot, 0600},
        {"cap_fowner", capable(kCapFowner), kRoot, 0777, 0666, kAlice, kAlice,
         0644}};
    std::vector<Operation> operations = {
        {"create", R"(: > "$0/d/new")", true, false},
        {"unlink", R"(rm "$0/d/f")", true, false},
        {"rename", R"(mv "$0/d/f" "$0/d/g")", true, false},
        {"rename_across", R"(mv "$0/d/f" "$0/d2/f")", true, false},
        {"mkdir", R"(mkdir "$0/d/n")", true, false},
        {"rmdir", R"(rmdir "$0/d/s")", true, false},
        {"link", R"(ln "$0/d/f" "$0/d/h")", true, false},
        {"symlink", R"(ln -s f "$0/d/k")", true, false},
        {"chmod", R"(testutil lchmod "$0/d/f" 600)", true, false},
        {"chown", R"(testutil lchown "$0/d/f" 1001 1001)", true, false},
        {"utimes", R"(testutil utimens "$0/d/f" 1000000000 0)", true, false},
        {"truncate", R"(testutil truncate "$0/d/f" 0)", true, false},
        {"setxattr", R"(testutil setxattr "$0/d/f" user.u v)", true, false},
        {"removexattr", R"(testutil removexattr "$0/d/f" user.t)", true, false},
        {"readlink", R"(readlink "$0/d/l")", false, true},
        {"stat", R"(stat -c '%a %u:%g %s' "$0/d/f")", false, true}};
    std::vector<Scenario> out;
    for (const Kind &kind : kinds) {
      for (const Operation &op : operations) {
        out.push_back({absl::StrCat(kind.name, "_", op.name), kind.who,
                       op.script, DirectoryObjects(kind, op.closed, 0),
                       op.mutates, ErrnoOnly(op.name)});
      }
    }
    // CAP_FOWNER and a sticky directory: it removes what another user owns.
    Kind fowner = kinds.back();
    out.push_back({"cap_fowner_sticky_unlink", fowner.who, R"(rm "$0/d/f")",
                   DirectoryObjects(fowner, false, 01000), true, true});
    // The path through a directory that is closed to the caller: a 0644 file
    // in another user's 0700 directory, and one more directory down.
    auto path_objects = [](uid_t owner, gid_t group, mode_t mode) {
      return std::vector<Obj>{{"p", 'd', owner, group, mode},
                              {"p/f", 'f', kRoot, kRoot, 0644, "data\n"},
                              {"p/q", 'd', owner, group, 0755},
                              {"p/q/f", 'f', kRoot, kRoot, 0644, "data\n"}};
    };
    struct PathUser {
      std::string name;
      Who who;
      std::vector<Obj> objects;
    };
    std::vector<PathUser> path_users = {
        {"cap_read_search", capable(kCapDacReadSearch),
         path_objects(kAlice, kAlice, 0700)},
        {"group17", many, path_objects(kRoot, kLastGroup, 0050)}};
    // An ordinary user with no right at all: both refuse (undeclared).
    std::vector<Obj> closed = path_objects(kAlice, kAlice, 0700);
    for (const auto &[name, script] :
         {std::pair<std::string, std::string>{"read", R"(cat "$0/p/f")"},
          {"stat", R"(stat -c '%a' "$0/p/f")"},
          {"read_deep", R"(cat "$0/p/q/f")"}}) {
      out.push_back({"ordinary_path_" + name, bob, script, closed, false});
    }
    // The limit of the path: the contents of a file that the server refuses
    // by the file's own mode stay refused below such a directory too.
    std::vector<Obj> limit = path_objects(kAlice, kAlice, 0700);
    limit.push_back({"p/secret", 'f', kAlice, kAlice, 0600, "data\n"});
    std::vector<Obj> limit_group = path_objects(kRoot, kLastGroup, 0050);
    limit_group.push_back({"p/secret", 'f', kAlice, kAlice, 0600, "data\n"});
    out.push_back({"cap_read_search_path_secret_read",
                   capable(kCapDacReadSearch), R"(cat "$0/p/secret")", limit,
                   false});
    out.push_back({"group17_path_secret_read", many, R"(cat "$0/p/secret")",
                   limit_group, false});
    for (const PathUser &user : path_users) {
      for (std::string_view where :
           {std::string_view("p/f"), std::string_view("p/q/f")}) {
        std::string name = absl::StrCat(
            user.name, "_path_", absl::StrReplaceAll(where, {{"/", "_"}}));
        out.push_back({name + "_read", user.who,
                       absl::StrCat(R"(cat "$0/)", where, R"(")"), user.objects,
                       false});
        out.push_back({name + "_write", user.who,
                       absl::StrCat(R"(: >> "$0/)", where, R"(")"),
                       user.objects, true});
        out.push_back(
            {name + "_stat", user.who,
             absl::StrCat(R"(stat -c '%a %u:%g %s' "$0/)", where, R"(")"),
             user.objects, false});
      }
      // access(2) (testutil: busybox's test(1) does not always ask the
      // kernel) and chdir(2), the answer alone.
      out.push_back(
          {user.name + "_access", user.who,
           R"sh(for t in r w x; do echo "$t=$(testutil access "$0/p" $t)"; )sh"
           R"sh(done; )sh"
           R"((cd "$0/p" 2>/dev/null); echo cd=$?)",
           user.objects, false});
      out.push_back({user.name + "_access_deep", user.who,
                     R"(for t in r w x; do )"
                     R"sh(echo "$t=$(testutil access "$0/p/q/f" $t)"; )sh"
                     R"sh(done; )sh"
                     R"((cd "$0/p/q" 2>/dev/null); echo cd=$?)",
                     user.objects, false});
    }
    // user.* xattrs of a file whose contents the server refuses. This user
    // has not touched it on the native side, so the client has not yet asked
    // the server for their rights, and listxattr says EACCES (an access(2)
    // before it did not change that, in four runs).
    std::vector<Obj> secret = {
        {"s", 'f', kAlice, kAlice, 0600, "data\n", true}};
    std::vector<Obj> group_secret = {
        {"s", 'f', kRoot, kLastGroup, 0040, "data\n", true}};
    for (const auto &[name, who, objects] :
         {std::tuple<std::string, Who, std::vector<Obj>>{"xattr_other", bob,
                                                         secret},
          {"xattr_cap_read_search", capable(kCapDacReadSearch), secret},
          {"xattr_group17", many, group_secret}}) {
      out.push_back({name + "_get", who, R"(testutil getxattr "$0/s" user.t)",
                     objects, false});
      out.push_back({name + "_list", who, R"(testutil listxattr "$0/s")",
                     objects, false});
    }
    // A directory of a group that this user has on the client alone: listed,
    // an xattr of a file in it, a link made in it (see Scenario).
    Who erin = {kErin, kErin, absl::StrCat(kClientOnlyGroup), kNoCapability};
    std::vector<Obj> group_tree = {
        {"g750", 'd', kRoot, kClientOnlyGroup, 0750},
        {"g750/f", 'f', kRoot, kClientOnlyGroup, 0640, "data\n", true},
        {"g770", 'd', kRoot, kClientOnlyGroup, 0770},
        {"g770/f", 'f', kRoot, kClientOnlyGroup, 0660, "data\n", true}};
    out.push_back({"gids_list", erin, R"(ls -1 "$0/g750")", group_tree, false,
                   false, true});
    out.push_back({"gids_getxattr", erin,
                   R"(testutil getxattr "$0/g770/f" user.t)", group_tree, false,
                   false, true});
    out.push_back({"gids_link", erin, R"(ln "$0/g770/f" "$0/g770/l")",
                   group_tree, true, false, true});
    // execve of a file only its owner may read, by another user: what the
    // mount gives, nobody may lose.
    out.push_back({"exec_0711",
                   bob,
                   R"("$0/x" nothing 2>&1 | head -1)",
                   {{"x", 'x', kRoot, kRoot, 0711}},
                   false});
    return out;
  }());
  return *kScenarios;
}

const absl::flat_hash_map<std::string, Known> &KnownDifferences() {
  static const absl::NoDestructor<absl::flat_hash_map<std::string, Known>> kKnown([] {
    absl::flat_hash_map<std::string, Known> known;
    constexpr std::string_view kPathReason =
        "a 0700 directory stays closed through dcfs to every ordinary "
        "user, as on the mount; it is open only to a process with a "
        "capability over that inode, or to a user whose right to the "
        "directory comes by a group past the 16th (dcfs opens by handle, "
        "so the server never sees the path); an exception to behaving like "
        "the backing, granted by russ 2026-12-25: \"I will grant this "
        "exception to the behave like the backing rule. In a sense, you're "
        "lo- behaving like the backing underneath NFS. Document this "
        "limitation.\"";
    constexpr std::string_view kAccessReason =
        "native's answer: access(2) on ext4 allows the read a group past "
        "the 16th gives, as dcfs does; the NFS server does not see that "
        "group and refuses every right (russ, 2026-12-25: \"where the "
        "behavior of the two differ, DCFS is allowed to pick either "
        "behavior, whichever is more reasonable or more efficient\")";
    constexpr std::string_view kCallReason =
        "each call has one side's answer (russ, 2026-12-25: \"where the "
        "behavior of the two differ, DCFS is allowed to pick either "
        "behavior, whichever is more reasonable or more efficient\"): "
        "ln: the stat of the source is native's (ext4 allows it), the "
        "link(2) the mount's (EACCES)";
    constexpr std::string_view kSeesReason =
        "it sees names and attributes below it (a capability over the "
        "directory's inode)";
    constexpr std::string_view kOwnerReason =
        "native's answer: ext4 says EPERM to somebody who is not the owner, "
        "as dcfs does (the kernel's own check, default_permissions); the "
        "NFS server says EACCES; no right is gained";
    known["gids_link"] = {"none",
                          std::string(kCallReason),
                          R"(exit=1 ln: DIR/g770/f: Permission denied)",
                          R"(exit=1 ln: DIR/g770/l: Permission denied)",
                          "",
                          true};
    constexpr std::string_view kListCallReason =
        "the mount's refusal and dcfs's are both EACCES; the call that "
        "refuses differs (russ, 2026-12-25: \"where the behavior of the "
        "two differ, DCFS is allowed to pick either behavior, whichever is "
        "more reasonable or more efficient\"): the 7.3 client refuses at "
        "the stat of the directory, dcfs at the open, as the kernel of the "
        "6.12 and 6.18 mounts does";
    known["gids_list#cached"] = {
        "none",
        std::string(kListCallReason),
        R"(exit=1 ls: DIR/g750: Permission denied)",
        R"(exit=1 ls: can\'t open \'DIR/g750\': Permission denied)",
        "7.3.",
        true};
    known["group17_access"] = {
        "none", std::string(kAccessReason),
        R"(exit=0 r=ERR EACCES\nw=ERR EACCES\nx=ERR EACCES\nDIR: line 0: can\'t create /dev/null: Permission denied\ncd=1)",
        R"(exit=0 r=ok\nw=ERR EACCES\nx=ok\nDIR: line 0: can\'t create /dev/null: Permission denied\ncd=1)"};
    known["group17_access_deep"] = {
        "none", std::string(kAccessReason),
        R"(exit=0 r=ERR EACCES\nw=ERR EACCES\nx=ERR EACCES\nDIR: line 0: can\'t create /dev/null: Permission denied\ncd=1)",
        R"(exit=0 r=ok\nw=ERR EACCES\nx=ERR EACCES\nDIR: line 0: can\'t create /dev/null: Permission denied\ncd=1)"};
    for (std::string_view user : {"cap_read_search", "group17"}) {
      for (std::string_view where : {"p/f", "p/q/f"}) {
        std::string name = absl::StrCat(
            user, "_path_", absl::StrReplaceAll(where, {{"/", "_"}}));
        known[name + "_read"] = {
            "F3093", std::string(kPathReason),
            absl::StrCat(R"(exit=1 cat: can\'t open \'DIR/)", where,
                         R"(\': Permission denied)"),
            "exit=0 data"};
        known[name + "_stat"] = {
            "F3093", std::string(kPathReason),
            absl::StrCat(R"(exit=1 stat: can\'t stat \'DIR/)", where,
                         R"(\': Permission denied)"),
            "exit=0 644 0:0 5"};
      }
    }
    for (std::string_view user : {"cap_read_search", "cap_override"}) {
      known[absl::StrCat(user, "_readlink")] = {
          "F3093", std::string(kSeesReason), "exit=1 ", "exit=0 f"};
      known[absl::StrCat(user, "_stat")] = {
          "F3093", std::string(kSeesReason),
          R"(exit=1 stat: can\'t stat \'DIR/d/f\': Permission denied)",
          "exit=0 600 0:0 5"};
    }
    for (std::string_view user :
         {"cap_read_search", "cap_override", "group17"}) {
      for (std::string_view op : {"chmod", "chown", "utimes"}) {
        known[absl::StrCat(user, "_", op)] = {
            "lasting", std::string(kOwnerReason), "exit=1 ERR EACCES",
            "exit=1 ERR EPERM"};
      }
    }
    return known;
  }());
  return *kKnown;
}
// NOLINTEND(cppcoreguidelines-avoid-magic-numbers,modernize-use-designated-initializers)

std::string Script(std::string_view script) {
  // No terminal to ask on: a prompt would wait for ever.
  return absl::StrCat(
      "exec <&-; ",
      absl::StrReplaceAll(script, {{"testutil", std::string(kTestutil)}}));
}

// `script` run as `who` with `dir` as $0: the exit and the output.
std::string RunScript(const Who &who, std::string_view script,
                      std::string_view dir) {
  return RunAs(who, {"sh", "-c", Script(script), std::string(dir)}, dir, "DIR");
}

// What is on the backing below `dir` (as the server has it): names, modes,
// owners, sizes, types and the user xattrs of the file.
std::string StateBelow(std::string_view dir) {
  std::string script = absl::StrCat(
      "cd \"$0\" && find . -exec stat -c '%n %a %u:%g %s %F' {} \\; | sort; "
      "for f in d/f s; do ",
      std::string(kTestutil), " listxattr \"$f\" 2>/dev/null; done");
  return RunScript(kRootWho, script, dir);
}

absl::Status MakeScenario(const Scenario &scenario, std::string_view dir) {
  RETURN_IF_ERROR(BackingMkdirat(DirFd::kCwd, dir, kNewDirMode));
  for (const Obj &obj : scenario.objects) {
    std::string path = absl::StrCat(dir, "/", obj.path);
    switch (obj.kind) {
      case 'd':
        RETURN_IF_ERROR(BackingMkdirat(DirFd::kCwd, path, kClosedDirMode));
        break;
      case 'l':
        RETURN_IF_ERROR(BackingSymlinkat(obj.text, DirFd::kCwd, path));
        break;
      case 'x': {
        std::vector<std::string> copy = {"cp", std::string(kTestutil), path};
        RETURN_IF_ERROR(RunProgram("/bin/cp", copy, Capture::kOutput).status());
        break;
      }
      default:
        RETURN_IF_ERROR(WriteFile(path, obj.text));
        break;
    }
    if (obj.xattr) {
      RETURN_IF_ERROR(
          BackingSetxattr(path, "user.t", AsBytes(std::string("v")), 0));
    }
    if (obj.kind == 'l') {
      RETURN_IF_ERROR(BackingFchownat(DirFd::kCwd, path, obj.owner, obj.group,
                                      AT_SYMLINK_NOFOLLOW));
    } else {
      RETURN_IF_ERROR(
          BackingFchownat(DirFd::kCwd, path, obj.owner, obj.group, 0));
      RETURN_IF_ERROR(BackingFchmodat(DirFd::kCwd, path, obj.mode, 0));
    }
  }
  return absl::OkStatus();
}

std::vector<std::string> &Differences() {
  static absl::NoDestructor<std::vector<std::string>> differences;
  return *differences;
}

class OpsTest : public ::testing::TestWithParam<Param> {
 public:
  static void SetUpTestSuite() {
    absl::StatusOr<std::string> mode = BackingMode();
    ASSERT_THAT(mode, IsOk());
    State().nfs = *mode == "nfs42";
    absl::StatusOr<std::string> gids = CmdlineValue("nfs_manage_gids");
    ASSERT_THAT(gids, IsOk());
    State().manage_gids = *gids == "1";
    State().src = absl::StrCat(TestTmp(), "/ops");
    std::string server = absl::StrCat(BackingServerDir(), "/ops");
    ASSERT_THAT(Mkdir(server), IsOk());
    for (const Scenario &scenario : Scenarios()) {
      for (bool cached : {false, true}) {
        for (std::string_view side :
             {std::string_view("n"), std::string_view("s")}) {
          ASSERT_THAT(MakeScenario(scenario,
                                   absl::StrCat(server, "/", scenario.name,
                                                cached ? "_c_" : "_f_", side)),
                      IsOk())
              << scenario.name;
        }
      }
    }
    syscalls::sync();
    ASSERT_OK_AND_ASSIGN(State().mount,
                         DcfsMount::Start({.source = State().src,
                                           .mountpoint = std::string(kMnt),
                                           .cache_db = "/cache/ops.db"}));
  }

  static void TearDownTestSuite() {
    if (State().mount != nullptr) {
      EXPECT_THAT(State().mount->Unmount(), IsOk());
    }
    // What differs, in one place, the changes first.
    std::sort(Differences().begin(), Differences().end());
    for (const std::string &line : Differences()) {
      absl::PrintF("DIFFERS %s\n", line);
    }
  }
};

// An answer without the tool's words: its exit and the last thing it says (the
// error text), as "exit=1 rm: can't remove 'X': Permission denied" and "...
// can't stat ..." are the same refusal.
std::string ErrnoOf(const std::string &answer) {
  size_t space = answer.find(' ');
  size_t colon = answer.rfind(": ");
  if (space == std::string::npos || colon == std::string::npos ||
      colon < space) {
    return answer;
  }
  return absl::StrCat(answer.substr(0, space + 1), answer.substr(colon + 2));
}

std::string KindOfDifference(const Scenario &scenario,
                             const std::string &backing,
                             const std::string &served,
                             const std::string &state_backing,
                             const std::string &state_served) {
  bool backing_ok = absl::StartsWith(backing, "exit=0");
  bool served_ok = absl::StartsWith(served, "exit=0");
  if (served_ok && !backing_ok) {
    return scenario.mutates ? "1-dcfs-does-what-the-mount-refuses"
                            : "2-dcfs-reads-what-the-mount-refuses";
  }
  if (!served_ok && backing_ok) return "3-dcfs-refuses-what-the-mount-allows";
  if (state_backing != state_served) return "4-the-state-differs";
  return "5-another-answer";
}

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(OpsTest, DcfsDoesAsTheBackingDoes) {
  const Scenario &scenario = Scenarios()[GetParam().index];
  bool cached = GetParam().cached;
  std::string base = absl::StrCat(scenario.name, cached ? "_c_" : "_f_");
  std::string server = absl::StrCat(BackingServerDir(), "/ops/", base);
  std::string native = absl::StrCat(State().src, "/", base, "n");
  std::string served = absl::StrCat(kMnt, "/", base, "s");
  if (cached) {
    // The owner's walk: dcfs has the names (and the attributes) cached.
    for (const std::string &dir : {native, served}) {
      RunScript(kRootWho, R"(find "$0" -exec stat -c %n {} \; >/dev/null 2>&1)",
                dir);
    }
  }
  std::string backing = RunScript(scenario.who, scenario.script, native);
  std::string through_dcfs = RunScript(scenario.who, scenario.script, served);
  std::string state_backing = StateBelow(absl::StrCat(server, "n"));
  std::string state_served = StateBelow(absl::StrCat(server, "s"));
  absl::PrintF("ANSWER %s %s\n  backing: %s\n  dcfs:    %s\n", scenario.name,
               cached ? "cached" : "fresh", absl::CEscape(backing),
               absl::CEscape(through_dcfs));
  if (scenario.client_group_only && State().nfs) {
    // The expected value is the native NFS client's: refused where the server
    // does not see the group, let in where it does.
    EXPECT_EQ(!absl::StartsWith(backing, "exit=0"), State().manage_gids)
        << scenario.name << ": " << backing;
  }
  // A difference of one variant is declared as "name#fresh" or "name#cached",
  // one of both as "name".
  auto declared = KnownDifferences().find(
      absl::StrCat(scenario.name, cached ? "#cached" : "#fresh"));
  if (declared == KnownDifferences().end()) {
    declared = KnownDifferences().find(scenario.name);
  }
  if (declared != KnownDifferences().end() && State().nfs &&
      KernelIs(declared->second.kernel) &&
      (!declared->second.manage_gids || State().manage_gids)) {
    const Known &known = declared->second;
    EXPECT_EQ(absl::CEscape(backing), known.backing)
        << scenario.name << ": " << known.row;
    EXPECT_EQ(absl::CEscape(through_dcfs), known.dcfs)
        << scenario.name << ": " << known.row;
    EXPECT_NE(backing, through_dcfs)
        << scenario.name << ": the answers are equal now; take the "
        << "declaration (" << known.row << ": " << known.reason << ") out";
    EXPECT_EQ(state_served, state_backing) << scenario.name;
    return;
  }
  std::string said_backing = scenario.by_errno ? ErrnoOf(backing) : backing;
  std::string said_dcfs =
      scenario.by_errno ? ErrnoOf(through_dcfs) : through_dcfs;
  if (said_backing != said_dcfs || state_backing != state_served) {
    absl::PrintF("  state(backing):\n%s\n  state(dcfs):\n%s\n", state_backing,
                 state_served);
    Differences().push_back(
        absl::StrCat(KindOfDifference(scenario, backing, through_dcfs,
                                      state_backing, state_served),
                     " ", scenario.name, cached ? " cached" : " fresh"));
  }
  EXPECT_EQ(said_dcfs, said_backing);
  EXPECT_EQ(state_served, state_backing);
}

std::vector<Param> OpsParams() {
  std::vector<Param> params;
  for (size_t i = 0; i < Scenarios().size(); ++i) {
    params.push_back({.index = i, .cached = false});
    params.push_back({.index = i, .cached = true});
  }
  return params;
}

std::string OpsParamName(const ::testing::TestParamInfo<Param> &info) {
  return absl::StrCat(Scenarios()[info.param.index].name,
                      info.param.cached ? "_cached" : "_fresh");
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(Scenarios, OpsTest, ::testing::ValuesIn(OpsParams()),
                         OpsParamName);

}  // namespace
}  // namespace dcfs
