// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Who may read, write and list what, through dcfs and natively on the backing
// filesystem: every case is one user, one right (by mode, by an access list,
// by a capability, by a supplementary group) and one operation, and dcfs
// answers as the backing does, with the same error. Each case runs on a file
// dcfs has not seen and on one that another user's open made it cache.
//
// The objects are made on the backing filesystem itself, before dcfs mounts it
// (a change behind dcfs's back is not supported): on NFS that is the server's
// own directory (DCFS_BACKING_SERVER_DIR, nfs_backing_env.cc), where an access
// list can be set; through the NFS mount it is EOPNOTSUPP.
//
// The two cases of what the kernel's check of dcfs knows and the server's does
// not (F1628):
//  - CAP_DAC_READ_SEARCH: a process of a user with no right by mode or list,
//    holding that one capability, reads a file and lists a directory on the
//    backing filesystem where the server grants it nothing;
//  - a 17th group: the right comes by a supplementary group the NFS client's
//    AUTH_SYS does not send (it sends the first 16 of the sorted list), so the
//    group with the right has the HIGHEST gid; the same user with the right in
//    the lowest gid is let in by both.
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/escaping.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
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
constexpr std::string_view kTestutil = "/test/data/testutil";

// The users: alice owns things, bob is another user, dan holds one capability
// or many groups.
constexpr uid_t kAlice = 1000;
constexpr uid_t kBob = 1001;
constexpr uid_t kDan = 1003;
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

std::string AclBytes(const std::vector<AclEntry> &entries) {
  std::string bytes = {2, 0, 0, 0};
  auto le = [&bytes](uint64_t value, int width) {
    for (int i = 0; i < width; ++i) {
      bytes.push_back(static_cast<char>((value >> (8 * i)) & 0xff));
    }
  };
  for (const AclEntry &entry : entries) {
    le(entry.tag, 2);
    le(entry.perm, 2);
    le(entry.id, 4);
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

// The groups of dan, in an order that is not sorted.
std::string DansGroups() {
  std::vector<std::string> groups;
  for (gid_t gid = kLastGroup; gid >= kFirstGroup; --gid) {
    groups.push_back(absl::StrCat(gid));
  }
  std::swap(groups.front(), groups[groups.size() / 2]);
  return absl::StrJoin(groups, ",");
}

const std::vector<Case> &Cases() {
  static const absl::NoDestructor<std::vector<Case>> cases([] {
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
  return *cases;
}

std::string ServerDir() {
  const char *dir = std::getenv("DCFS_BACKING_SERVER_DIR");
  return dir == nullptr ? TestTmp() : std::string(dir);
}

std::string Variant(const Case &c, bool cached) {
  return absl::StrCat(c.name, cached ? "_cached" : "_fresh");
}

// Makes the object of `c` on the backing filesystem itself, as root.
absl::Status MakeObject(const Case &c, std::string_view path) {
  if (c.directory) {
    RETURN_IF_ERROR(syscalls::mkdir(path, 0700));
  } else {
    RETURN_IF_ERROR(WriteFile(path, "data\n"));
  }
  RETURN_IF_ERROR(syscalls::fchownat(DirFd::kCwd, path, c.owner, c.group, 0));
  RETURN_IF_ERROR(syscalls::chmod(path, c.mode));
  if (!c.access.empty()) {
    RETURN_IF_ERROR(syscalls::setxattr(path, "system.posix_acl_access",
                                       AsBytes(AclBytes(c.access)), 0));
  }
  if (!c.defaults.empty()) {
    RETURN_IF_ERROR(syscalls::setxattr(path, "system.posix_acl_default",
                                       AsBytes(AclBytes(c.defaults)), 0));
  }
  return absl::OkStatus();
}

// What running `op` as `who` on `path` says: its exit and its output with the
// path made out of it.
std::string Answer(const Who &who, Op op, std::string_view path,
                   std::string_view tag) {
  std::vector<std::string> argv = {"testutil", "runas"};
  if (who.capability != kNoCapability) {
    argv = {"testutil", "runascap", absl::StrCat(who.capability)};
  }
  argv.push_back(absl::StrCat(who.uid));
  argv.push_back(absl::StrCat(who.gid));
  argv.push_back(who.groups);
  argv.push_back("--");
  std::string p(path);
  switch (op) {
    case Op::kRead:
      argv.insert(argv.end(), {"cat", p});
      break;
    case Op::kWrite:
      argv.insert(argv.end(), {"sh", "-c", ": >> \"$0\"", p});
      break;
    case Op::kList:
      argv.insert(argv.end(), {"ls", "-1", p});
      break;
    case Op::kSetAcl:
      argv.insert(
          argv.end(),
          {std::string(kTestutil), "setxattrhex", p, "system.posix_acl_access",
           absl::BytesToHexString(AclBytes({{kUserObj, 6, kNoId},
                                            {kUser, 4, kBob},
                                            {kGroupObj, 4, kNoId},
                                            {kMask, 4, kNoId},
                                            {kOther, 4, kNoId}}))});
      break;
    case Op::kCreate:
      argv.insert(argv.end(),
                  {"sh", "-c",
                   "umask 022 && touch \"$0/f$1\" && mkdir \"$0/d$1\" && "
                   "stat -c '%a' \"$0/f$1\" \"$0/d$1\"",
                   p, std::string(tag)});
      break;
  }
  absl::StatusOr<ProgramRun> run =
      RunProgram(std::string(kTestutil), argv, Capture::kOutput);
  if (!run.ok()) return absl::StrCat("not run: ", run.status().ToString());
  std::string text = absl::StrReplaceAll(run->output, {{p, "PATH"}});
  return absl::StrCat("exit=", WEXITSTATUS(run->wait_status), " ",
                      absl::StripAsciiWhitespace(text));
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
    params.push_back({i, false});
    params.push_back({i, true});
  }
  return params;
}

struct Suite {
  std::string src;
  std::unique_ptr<DcfsMount> mount;
  bool nfs = false;
};

Suite &State() {
  static absl::NoDestructor<Suite> state;
  return *state;
}

class AccessTest : public ::testing::TestWithParam<Param> {
 protected:
  static void SetUpTestSuite() {
    absl::StatusOr<std::string> mode = BackingMode();
    ASSERT_THAT(mode, IsOk());
    State().nfs = *mode == "nfs42";
    State().src = absl::StrCat(TestTmp(), "/src");
    std::string server = absl::StrCat(ServerDir(), "/src");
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

TEST_P(AccessTest, DcfsAnswersAsTheBackingDoes) {
  const Case &c = Cases()[GetParam().index];
  std::string name = Variant(c, GetParam().cached);
  std::string native = absl::StrCat(State().src, "/", name);
  std::string served = absl::StrCat(kMnt, "/", name);
  // Another user's open first: dcfs has cached the object when the case asks.
  if (GetParam().cached) {
    std::vector<std::string> open = {
        "sh", "-c", "cat \"$0\" >/dev/null 2>&1; ls \"$0\" >/dev/null 2>&1",
        served};
    RunProgram("/bin/sh", open, Capture::kOutput).IgnoreError();
  }
  std::string backing = Answer(c.who, c.op, native, "n");
  std::string through_dcfs = Answer(c.who, c.op, served, "s");
  // What each says, in the log: a case that only agrees on an error of its own
  // would pass too.
  std::cout << "ANSWER " << name << "\n  backing: " << backing
            << "\n  dcfs:    " << through_dcfs << std::endl;
  if (c.native_refused_on_nfs && State().nfs) {
    EXPECT_THAT(backing, HasSubstr("Permission denied"))
        << "the server grants it, so the case judges nothing";
  }
  EXPECT_EQ(through_dcfs, backing) << name;
}

INSTANTIATE_TEST_SUITE_P(Cases, AccessTest, ::testing::ValuesIn(Params()),
                         ParamName);

}  // namespace
}  // namespace dcfs
