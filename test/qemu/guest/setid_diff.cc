// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The differential setid harness of 17.2f: its registry, checks and phases.
// Every case of the cross product runs on a directory of the backing file
// system itself
// (Native(), which dcfs never touches) and through the mount (/mnt), with
// native as the oracle; the phases are the warm one (the cache as the
// setup left it), and, after DropCachesQuiesced, the cold one on files made
// before the drop and the restat of the warm ones. The ids of the users are
// guest.h's; the callers that are more than a credential switch are made
// the way testutil's dropcap, userns and runascap make them, in the child.
//
// A difference between the sides is a divergence-table row or a finding;
// both are handled in CheckCase and judged against the table in the last
// test. The tables are data: an operation family has its cells in kPorted
// and kAliased and one source of its own (setid_diff_<op>.cc) that selects
// it; a row in Divergences() records an approved price.

#include "test/qemu/guest/setid_diff.h"

#include <fcntl.h>
#include <linux/capability.h>
#include <linux/falloc.h>
#include <linux/posix_acl.h>
#include <linux/posix_acl_xattr.h>
#include <linux/prctl.h>
#include <sched.h>
#include <sys/socket.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/fixed_array.h"
#include "absl/container/flat_hash_map.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/escaping.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/capabilities.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs::setid_diff {

using ::absl_testing::IsOk;

std::string_view CallerName(CallerKind kind) {
  switch (kind) {
    case CallerKind::kOwner:
      return "owner";
    case CallerKind::kOther:
      return "other";
    case CallerKind::kMember:
      return "member";
    case CallerKind::kRoot:
      return "root";
    case CallerKind::kNoFsetid:
      return "nofsetid";
    case CallerKind::kUserNs:
      return "userns";
    case CallerKind::kUserNsMapped:
      return "usernsmapped";
    case CallerKind::kFsetid:
      return "fsetid";
    case CallerKind::kCapChown:
      return "capchown";
  }
  return "unknown";
}

std::optional<Identity> CallerIdentity(CallerKind kind) {
  switch (kind) {
    case CallerKind::kOwner:
    case CallerKind::kOther:
      return Identity{.uid = kBobUid, .gid = kBobGid, .groups = {kBobGid}};
    case CallerKind::kMember:
      return Identity{.uid = kAliceUid,
                      .gid = kAliceGid,
                      .groups = {kAliceGid, kSharedGroup}};
    case CallerKind::kRoot:
    case CallerKind::kNoFsetid:
    case CallerKind::kUserNs:
    case CallerKind::kUserNsMapped:
    case CallerKind::kFsetid:
    case CallerKind::kCapChown:
      return std::nullopt;
  }
  return std::nullopt;
}

uid_t CallerFileUid(CallerKind kind) {
  return kind == CallerKind::kOwner ? kBobUid : 0;
}

std::string_view OpName(OpKind op) {
  switch (op) {
    case OpKind::kWrite:
      return "write";
    case OpKind::kFallocate:
      return "fallocate";
    case OpKind::kPunchHole:
      return "punch";
    case OpKind::kZeroRange:
      return "zero";
    case OpKind::kCopyFileRange:
      return "copy_file_range";
    case OpKind::kTruncate:
      return "truncate";
    case OpKind::kOTrunc:
      return "otrunc";
    case OpKind::kChown:
      return "chown";
    case OpKind::kSetAcl:
      return "setacl";
  }
  return "unknown";
}

// The uid of a case's file: its file_uid, or its caller's default.
uid_t CaseFileUid(const CaseSpec &spec) {
  return spec.file_uid.value_or(CallerFileUid(spec.caller));
}

absl::StatusOr<FileState> ReadState(std::string_view path) {
  ASSIGN_OR_RETURN(struct stat st, syscalls::stat(path));
  FileState state{.uid = st.st_uid,
                  .gid = st.st_gid,
                  .mode = static_cast<mode_t>(st.st_mode & kModeBits),
                  .xattrs = {}};
  // chosen: 4 KiB, one page. The name list of a file whose only xattr is
  // the 20-byte file capability is 20 bytes ("security.capability" and its
  // NUL); a buffer too short fails with ERANGE rather than truncating
  // (listxattr(2)).
  constexpr size_t kListBytes = 4096;
  absl::FixedArray<char> list(kListBytes);
  ASSIGN_OR_RETURN(size_t n,
                   backing::Listxattr(path, list.data(), list.size()));
  for (size_t i = 0; i < n;) {
    std::string name(list.data() + i);
    i += name.size() + 1;
    absl::FixedArray<char> value(kListBytes);
    ASSIGN_OR_RETURN(size_t got,
                     backing::Getxattr(path, name, value.data(), value.size()));
    state.xattrs.push_back(absl::StrCat(
        name, "=",
        absl::BytesToHexString(std::string_view(value.data(), got))));
  }
  absl::c_sort(state.xattrs);
  return state;
}

std::string StateText(const FileState &state) {
  return absl::StrFormat("%u:%u %o %s", state.uid, state.gid, state.mode,
                         state.xattrs.empty()
                             ? std::string_view("-")
                             : absl::StrJoin(state.xattrs, ","));
}

bool NameMatches(std::string_view pattern, std::string_view name) {
  // A glob with * and ?, matched iteratively (misc-no-recursion): a literal
  // or ? consumes one character, a * is remembered with where its match
  // started, and on a mismatch the match of the last * is backed up by one
  // character; the pattern must end in *s to match a consumed name.
  size_t star = std::string_view::npos;  // the last * in the pattern
  size_t star_name = 0;                  // where its match had started
  size_t p = 0;
  size_t n = 0;
  while (n < name.size()) {
    if (p < pattern.size() && (pattern[p] == '?' || pattern[p] == name[n])) {
      ++p;
      ++n;
    } else if (p < pattern.size() && pattern[p] == '*') {
      star = p++;
      star_name = n;
    } else if (star != std::string_view::npos) {
      p = star + 1;
      n = ++star_name;
    } else {
      return false;
    }
  }
  while (p < pattern.size() && pattern[p] == '*') {
    ++p;
  }
  return p == pattern.size();
}

namespace {

// guest/init made the mount point and the directory of the cache database.
constexpr std::string_view kMnt = "/mnt";

// The directory of the mount's files, relative to the mount point.
constexpr std::string_view kMountSubdir = "pub";

// The mode of a file with no setid bit, rw for everyone: what every case's
// file is made with except where its axes name another, and what a
// chmod-while-held case's file starts as.
constexpr mode_t kNoSetidMode = 0666;
// The overflow uid, an owner other than root and the guest's users.
constexpr uid_t kNobody = 65534;

// The backing directory (on the test's disk, so on the file system under
// test), the directory dcfs never touches inside it, and the backing path
// of the mount's files.
const std::string &Src() {
  static const absl::NoDestructor<std::string> kSrc(
      absl::StrCat(TestTmp(), "/src"));
  return *kSrc;
}
const std::string &Native() {
  static const absl::NoDestructor<std::string> kNative(
      absl::StrCat(Src(), "/native"));
  return *kNative;
}
const std::string &MountDir() {
  static const absl::NoDestructor<std::string> kMountDir(
      absl::StrCat(Src(), "/", kMountSubdir));
  return *kMountDir;
}

std::string Path(std::string_view dir, std::string_view name) {
  return absl::StrCat(dir, "/", name);
}

// Root without CAP_FSETID, as `testutil dropcap 4` leaves a program: the
// capability is out of the bounding set, so no exec brings it back, and out
// of the sets this child keeps (no exec happens here, so the capset is
// what the exec would rederive).
absl::Status BecomeNoFsetid() {
  RETURN_IF_ERROR(syscalls::prctl<PR_CAPBSET_DROP>(CAP_FSETID));
  ASSIGN_OR_RETURN(syscalls::CapabilitySets have, syscalls::capget());
  return syscalls::capset(
      {.effective = testonly::Without(have.effective, CAP_FSETID),
       .permitted = testonly::Without(have.permitted, CAP_FSETID),
       .inheritable = testonly::Without(have.inheritable, CAP_FSETID)});
}

// What `op` returns, run as bob holding `capability`, as `testutil runascap`
// leaves a program: bob's ids, and the capability raised from the permitted
// set. The setresuid keeps the permitted set because cap_emulate_setxuid
// clears it only when the real, effective and saved ids all leave 0
// (security/commoncap.c:cap_emulate_setxuid (Linux v7.3-rc7)); the saved id
// stays 0. It does clear the effective set when the effective id leaves 0,
// which the capset raises again. No ambient capability is needed: nothing
// here execs, and the effective set is what capable() reads and /proc shows.
absl::StatusOr<std::string> RunAsBobHolding(
    int capability, absl::FunctionRef<absl::StatusOr<std::string>()> op) {
  return InChild([capability, op]() -> absl::StatusOr<std::string> {
    std::vector<gid_t> groups = {kBobGid};
    RETURN_IF_ERROR(syscalls::setgroups(groups));
    RETURN_IF_ERROR(syscalls::setresgid(kBobGid, kBobGid, kBobGid));
    RETURN_IF_ERROR(syscalls::setresuid(kBobUid, kBobUid, 0));
    CapabilitySet capabilities;
    capabilities.Add(capability);
    RETURN_IF_ERROR(syscalls::capset({.effective = capabilities,
                                      .permitted = capabilities,
                                      .inheritable = capabilities}));
    return op();
  });
}

// Writes `text` to the procfs file `path` in one write(2), as a user
// namespace's map must be written (user_namespaces(7)). The three helpers
// of the user namespace are caller_capabilities_test.cc's, which pins the
// same namespace facts this caller's cases run among.
absl::Status WriteProc(std::string_view path, std::string_view text) {
  ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(path, O_WRONLY));
  return backing::Write(fd, text.data(), text.size()).status();
}

// Reads a pid from `socket`, maps that process's user namespace (uid 0
// alone, and the gids of `gid_map`), and tells it so with one byte.
absl::Status MapUserNamespace(const FileDescriptor &socket,
                              std::string_view gid_map) {
  pid_t pid = 0;
  ASSIGN_OR_RETURN(size_t n, backing::Read(socket, &pid, sizeof(pid)));
  if (n != sizeof(pid)) {
    return InternalErrorBuilder()
           << "The child sent no pid (" << n << " bytes)";
  }
  RETURN_IF_ERROR(WriteProc(absl::StrCat("/proc/", pid, "/uid_map"), "0 0 1"));
  RETURN_IF_ERROR(WriteProc(absl::StrCat("/proc/", pid, "/gid_map"), gid_map));
  return backing::Write(socket, "m", 1).status();
}

// What `fn` returns, run in a child that is the root of a user namespace of
// its own, mapping uid 0 and the gids of `gid_map` to themselves, with no
// supplementary groups. It holds every capability in that namespace and
// none outside it. A map of more than the creator's own ids takes a writer
// with CAP_SETUID and CAP_SETGID over the parent namespace
// (user_namespaces(7)), so a thread of this process writes the maps once
// the child has unshared.
absl::StatusOr<std::string> InUserNamespace(
    std::string_view gid_map,
    absl::FunctionRef<absl::StatusOr<std::string>()> fn) {
  ASSIGN_OR_RETURN(auto ends, syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  auto &[here, there] = ends;
  std::future<absl::Status> mapped = std::async(
      std::launch::async, MapUserNamespace, std::cref(here), gid_map);
  absl::StatusOr<std::string> result =
      InChild([&]() -> absl::StatusOr<std::string> {
        RETURN_IF_ERROR(syscalls::unshare(CLONE_NEWUSER));
        pid_t pid = syscalls::getpid();
        RETURN_IF_ERROR(backing::Write(there, &pid, sizeof(pid)).status());
        char ack = 0;
        ASSIGN_OR_RETURN(size_t n, backing::Read(there, &ack, 1));
        if (n != 1) {
          return InternalErrorBuilder() << "The user namespace was not mapped";
        }
        RETURN_IF_ERROR(syscalls::setgroups({}));
        return fn();
      });
  {
    // The mapper's read ends, if the child sent nothing, once no end of
    // `there` is left: the child's went with it.
    FileDescriptor closing = std::move(there);
  }
  RETURN_IF_ERROR(mapped.get());
  return result;
}

// Runs `op` in a child as `kind`: with its identity where that is one
// credential switch away, otherwise with the child making itself the
// caller first.
absl::StatusOr<std::string> RunAsCaller(
    CallerKind kind, absl::FunctionRef<absl::StatusOr<std::string>()> op) {
  std::optional<Identity> identity = CallerIdentity(kind);
  switch (kind) {
    case CallerKind::kOwner:
    case CallerKind::kOther:
    case CallerKind::kMember:
      // These callers always name an identity (CallerIdentity).
      return InChild(op, identity);
    case CallerKind::kRoot:
      return InChild(op);
    case CallerKind::kNoFsetid:
      return InChild([op]() -> absl::StatusOr<std::string> {
        RETURN_IF_ERROR(BecomeNoFsetid());
        return op();
      });
    case CallerKind::kFsetid:
      return RunAsBobHolding(CAP_FSETID, op);
    case CallerKind::kCapChown:
      return RunAsBobHolding(CAP_CHOWN, op);
    case CallerKind::kUserNs:
      return InUserNamespace("0 0 1", op);
    case CallerKind::kUserNsMapped:
      return InUserNamespace("0 0 1\n2000 2000 1\n", op);
  }
  return InternalErrorBuilder() << "no such caller";
}

// "ok", or the errno's name.
std::string Outcome(const absl::Status &status) {
  if (status.ok()) return "ok";
  return ErrnoToErrorName(StatusToErrno(status));
}

// The operation of the write case: the caller appends a line to `path`. A
// failed open is the outcome too (the sides must fail the same way), not an
// error of the case.
absl::StatusOr<std::string> WriteOutcome(std::string_view path) {
  absl::StatusOr<FileDescriptor> fd = syscalls::open(path, O_WRONLY | O_APPEND);
  if (!fd.ok()) return Outcome(fd.status());
  return Outcome(backing::Write(*fd, "x\n", 2).status());
}

// The allocation cases mutate the first 4096 bytes.
constexpr off_t kAllocationBytes = 4096;

absl::StatusOr<std::string> FallocateOutcome(std::string_view path, int mode) {
  absl::StatusOr<FileDescriptor> fd = syscalls::open(path, O_WRONLY);
  if (!fd.ok()) return Outcome(fd.status());
  return Outcome(backing::Fallocate(*fd, mode, 0, kAllocationBytes));
}

constexpr std::string_view kCopySourceData = "source\n";

absl::StatusOr<std::string> CopyFileRangeOutcome(std::string_view path) {
  absl::StatusOr<FileDescriptor> dst = syscalls::open(path, O_WRONLY);
  if (!dst.ok()) return Outcome(dst.status());

  absl::StatusOr<FileDescriptor> src =
      syscalls::open(absl::StrCat(path, ".source"), O_RDONLY);
  if (!src.ok()) return Outcome(src.status());

  // dcfs/backing_syscalls.h:CopyFileRange copies up to len bytes at explicit
  // offsets without moving either descriptor's offset.
  return Outcome(
      backing::CopyFileRange(*src, 0, *dst, 0, kCopySourceData.size(), 0)
          .status());
}

// The truncate(2) of the truncate cases, by path, to 4 bytes.
constexpr off_t kTruncateBytes = 4;

absl::StatusOr<std::string> TruncateOutcome(std::string_view path) {
  return Outcome(backing::Truncate(path, kTruncateBytes));
}

// The O_TRUNC open of the otrunc cases: what the shell's ": >file" does on an
// existing file, an open with O_WRONLY | O_TRUNC (no O_CREAT) and an immediate
// close. The open's status is the outcome,
// as the shell's is; the close's is not checked.
absl::StatusOr<std::string> OTruncOutcome(std::string_view path) {
  return Outcome(syscalls::open(path, O_WRONLY | O_TRUNC).status());
}

// The chown cases' operation: chown(path, uid, -1), with (uid_t)-1 for the
// ported cases, what `testutil lchown PATH -1 -1` runs (fchownat with
// AT_SYMLINK_NOFOLLOW, tools/testutil.c, cmd_lchown). That changes no id and
// so reaches dcfs as the SETATTR that sets nothing (docs/design.md, "Caller
// credentials"); a case with chown_uid changes the owner instead.
absl::StatusOr<std::string> ChownOutcome(std::string_view path, uid_t uid) {
  return Outcome(backing::Fchownat(
      DirFd::Cwd(), path, uid, static_cast<gid_t>(-1), AT_SYMLINK_NOFOLLOW));
}

// The setacl cases' operation: the caller sets the access ACL
// user::rw- group::rw- other::rw- (include/uapi/linux/posix_acl_xattr.h,
// posix_acl.h (Linux v7.3-rc7)), a minimal ACL. It names no user or group,
// so a user namespace that maps neither 1000 nor 2000 can still write it. It
// is equivalent to a mode, so the file systems store no xattr and set the
// mode's permission bits instead; setgid goes for a caller outside the
// file's group without CAP_FSETID over it
// (fs/posix_acl.c:posix_acl_update_mode, fs/inode.c:in_group_or_capable
// (Linux v7.3-rc7)). Only the owner, or a holder of CAP_FOWNER, may set it.
absl::StatusOr<std::string> SetAclOutcome(std::string_view path) {
  // chosen: the three entries of a minimal ACL.
  constexpr size_t kAclEntries = 3;
  constexpr uint16_t kReadWrite = ACL_READ | ACL_WRITE;
  constexpr auto kNoId = static_cast<uint32_t>(ACL_UNDEFINED_ID);
  struct {
    posix_acl_xattr_header header;
    posix_acl_xattr_entry entries[kAclEntries];
  } acl = {
      .header = {.a_version = POSIX_ACL_XATTR_VERSION},
      .entries = {{.e_tag = ACL_USER_OBJ, .e_perm = kReadWrite, .e_id = kNoId},
                  {.e_tag = ACL_GROUP_OBJ, .e_perm = kReadWrite, .e_id = kNoId},
                  {.e_tag = ACL_OTHER, .e_perm = kReadWrite, .e_id = kNoId}}};
  return Outcome(backing::Setxattr(
      path, "system.posix_acl_access",
      std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(&acl),
                               sizeof(acl)),
      0));
}

// A version 2 file capability granting CAP_NET_RAW (struct vfs_cap_data in
// include/uapi/linux/capability.h, Linux v7.3-rc7), the one the
// cases' setup sets (SetFileCapability, called from RunOpOnSide).
vfs_cap_data FileCapability() {
  vfs_cap_data capability{};
  capability.magic_etc = VFS_CAP_REVISION_2;
  capability.data[0].permitted = 1U << CAP_NET_RAW;
  return capability;
}

absl::Status SetFileCapability(std::string_view path) {
  vfs_cap_data capability = FileCapability();
  return backing::Setxattr(
      path, "security.capability",
      std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(&capability),
                               sizeof(capability)),
      0);
}

// The cells of the setid cross product pinned by name, by every axis of a
// case, with the check name each logs (the name the plan and the docs
// cite); file_uid is nullopt except where a pinned cell's file belongs to
// someone other than its caller's default, and chown_uid except where a
// chown changes the owner. The table holds every operation the registry runs.
struct PortedCase {
  // A constructor, so the table below reads as one row per line of axes.
  constexpr PortedCase(CallerKind caller_in, OpKind op_in, mode_t mode_in,
                       HeldKind held_in, bool file_capability_in,
                       SetupKind setup_in, std::optional<uid_t> file_uid_in,
                       std::string_view name_in,
                       std::optional<uid_t> chown_uid_in = std::nullopt)
      : caller(caller_in),
        op(op_in),
        mode(mode_in),
        held(held_in),
        file_capability(file_capability_in),
        setup(setup_in),
        file_uid(file_uid_in),
        name(name_in),
        chown_uid(chown_uid_in) {}

  CallerKind caller;
  OpKind op;
  mode_t mode;
  HeldKind held;
  bool file_capability;
  SetupKind setup;
  std::optional<uid_t> file_uid;
  std::string_view name;
  std::optional<uid_t> chown_uid;
};

constexpr PortedCase kPorted[] = {
    {CallerKind::kOther, OpKind::kFallocate, 06666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-suid-other-fallocate"},
    {CallerKind::kOther, OpKind::kCopyFileRange, 06666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-suid-other-copy"},
    {CallerKind::kOther, OpKind::kFallocate, 02666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-sgid-other-fallocate"},
    {CallerKind::kOther, OpKind::kCopyFileRange, 02666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-sgid-other-copy"},
    {CallerKind::kOther, OpKind::kFallocate, 04666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-setuid-other-fallocate"},
    {CallerKind::kOther, OpKind::kCopyFileRange, 04666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-setuid-other-copy"},
    {CallerKind::kMember, OpKind::kFallocate, 06776, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-suid-gx-member-fallocate"},
    {CallerKind::kNoFsetid, OpKind::kFallocate, 04666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-setuid-nofsetid-fallocate"},
    {CallerKind::kNoFsetid, OpKind::kCopyFileRange, 04666, HeldKind::kNone,
     false, SetupKind::kPlain, std::nullopt, "sgid2b-setuid-nofsetid-copy"},
    {CallerKind::kFsetid, OpKind::kFallocate, 06666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-suid-fsetid-fallocate"},
    {CallerKind::kFsetid, OpKind::kCopyFileRange, 06666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-suid-fsetid-copy"},
    {CallerKind::kFsetid, OpKind::kFallocate, 02666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-sgid-fsetid-fallocate"},
    {CallerKind::kFsetid, OpKind::kCopyFileRange, 02666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-sgid-fsetid-copy"},
    {CallerKind::kOther, OpKind::kTruncate, 06666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-suid-other-truncate"},
    {CallerKind::kOther, OpKind::kTruncate, 02666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-sgid-other-truncate"},
    {CallerKind::kOther, OpKind::kTruncate, 04666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-setuid-other-truncate"},
    {CallerKind::kOther, OpKind::kOTrunc, 04666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-setuid-other-otrunc"},
    {CallerKind::kRoot, OpKind::kOTrunc, 04666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-setuid-root-otrunc"},
    {CallerKind::kOther, OpKind::kOTrunc, 06666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-suid-other-otrunc"},
    {CallerKind::kMember, OpKind::kOTrunc, 02776, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-sgid-gx-member-otrunc"},
    {CallerKind::kNoFsetid, OpKind::kTruncate, 04666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-setuid-nofsetid-truncate"},
    {CallerKind::kNoFsetid, OpKind::kOTrunc, 02666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-sgid-nofsetid-otrunc"},
    {CallerKind::kFsetid, OpKind::kTruncate, 06666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-suid-fsetid-truncate"},
    {CallerKind::kFsetid, OpKind::kOTrunc, 06666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-suid-fsetid-otrunc"},
    {CallerKind::kFsetid, OpKind::kTruncate, 02666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-sgid-fsetid-truncate"},
    {CallerKind::kOther, OpKind::kChown, 02666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-sgid-other-chown"},
    {CallerKind::kRoot, OpKind::kChown, 04666, HeldKind::kWrite, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-setuid-root-chownheld"},
    {CallerKind::kRoot, OpKind::kChown, 02776, HeldKind::kWrite, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-sgid-gx-root-chownheld"},
    {CallerKind::kRoot, OpKind::kChown, 02666, HeldKind::kWrite, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-sgid-root-chownheld"},
    {CallerKind::kOther, OpKind::kChown, 02666, HeldKind::kWrite, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-sgid-other-chownheld"},
    {CallerKind::kRoot, OpKind::kChown, 04666, HeldKind::kWrite, true,
     SetupKind::kPlain, std::nullopt, "sgid2b-setuid-root-capchownheld"},
    {CallerKind::kFsetid, OpKind::kChown, 02666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-sgid-fsetid-chown"},
    {CallerKind::kNoFsetid, OpKind::kChown, 04666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-setuid-nofsetid-chown"},
    {CallerKind::kRoot, OpKind::kChown, 02666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-sgid-root-chown"},
    {CallerKind::kNoFsetid, OpKind::kChown, 02776, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-sgid-gx-nofsetid-chown"},
    {CallerKind::kNoFsetid, OpKind::kChown, 02666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-sgid-nofsetid-chown"},
    // A non-root CAP_CHOWN holder gives root's file away; the native
    // backing's answer is the oracle here too.
    {CallerKind::kCapChown, OpKind::kChown, kNoSetidMode, HeldKind::kNone,
     false, SetupKind::kPlain, std::nullopt, "cap-chown-nonroot-chown",
     kNobody},
    {CallerKind::kOwner, OpKind::kWrite, 06666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-suid-owner-write"},
    {CallerKind::kOther, OpKind::kWrite, 06666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-suid-other-write"},
    {CallerKind::kMember, OpKind::kWrite, 06666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-suid-member-write"},
    {CallerKind::kRoot, OpKind::kWrite, 06666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-suid-root-write"},
    {CallerKind::kOther, OpKind::kWrite, 02666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-sgid-other-write"},
    {CallerKind::kMember, OpKind::kWrite, 02666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-sgid-member-write"},
    {CallerKind::kRoot, OpKind::kWrite, 02666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-sgid-root-write"},
    {CallerKind::kOther, OpKind::kWrite, 04666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-setuid-other-write"},
    {CallerKind::kOwner, OpKind::kWrite, 04666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-setuid-owner-write"},
    {CallerKind::kRoot, OpKind::kWrite, 04666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-setuid-root-write"},
    {CallerKind::kOther, OpKind::kWrite, 02776, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-sgid-gx-other-write"},
    {CallerKind::kMember, OpKind::kWrite, 02776, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-sgid-gx-member-write"},
    {CallerKind::kRoot, OpKind::kWrite, 02776, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-sgid-gx-root-write"},
    {CallerKind::kMember, OpKind::kWrite, 06776, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-suid-gx-member-write"},
    {CallerKind::kNoFsetid, OpKind::kWrite, 04666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-setuid-nofsetid-write"},
    {CallerKind::kNoFsetid, OpKind::kWrite, 02666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-sgid-nofsetid-write"},
    {CallerKind::kUserNs, OpKind::kWrite, 04666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-setuid-userns-write"},
    {CallerKind::kUserNs, OpKind::kWrite, 06666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-suid-userns-write"},
    {CallerKind::kFsetid, OpKind::kWrite, 06666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-suid-fsetid-write"},
    {CallerKind::kOther, OpKind::kWrite, 06666, HeldKind::kRead, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-suid-other-held"},
    {CallerKind::kOther, OpKind::kWrite, 02666, HeldKind::kRead, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-sgid-other-held"},
    {CallerKind::kMember, OpKind::kWrite, 02776, HeldKind::kRead, false,
     SetupKind::kPlain, std::nullopt, "sgid2b-sgid-gx-member-held"},
    // credentials.sh's 17.2 control: alice, in the file's group, writes
    // bob's own 02666 file, where the product's member cell writes root's.
    {CallerKind::kMember, OpKind::kWrite, 02666, HeldKind::kNone, false,
     SetupKind::kPlain, kBobUid, "sgid-group-member-write"},
    {CallerKind::kRoot, OpKind::kWrite, 02755, HeldKind::kNone, true,
     SetupKind::kPlain, std::nullopt, "sgid2b-sgid-gx-root-capwrite"},
    {CallerKind::kRoot, OpKind::kWrite, 04666, HeldKind::kNone, true,
     SetupKind::kPlain, std::nullopt, "sgid2b-setuid-root-capwrite"},
    {CallerKind::kOther, OpKind::kWrite, 04666, HeldKind::kNone, true,
     SetupKind::kPlain, std::nullopt, "sgid2b-setuid-other-capwrite"},
    // The capability block: a write removes security.capability from
    // anyone's file; a non-owner's write of a plain 0666 one, root's of the
    // same and root's of a 04666 one. Each file is written once more after
    // its final chmod and before the capability is set
    // (kWriteBeforeCapability). For the first two that write leaves
    // S_NOSEC on the inode, which setting the capability must clear; the
    // 04666 file is never marked (the inode_has_no_xattr citation in
    // setid_diff.h, SetupKind::kWriteBeforeCapability) and takes the write
    // all the same.
    {CallerKind::kOther, OpKind::kWrite, kNoSetidMode, HeldKind::kNone, true,
     SetupKind::kWriteBeforeCapability, std::nullopt, "cap-other-write"},
    {CallerKind::kRoot, OpKind::kWrite, kNoSetidMode, HeldKind::kNone, true,
     SetupKind::kWriteBeforeCapability, std::nullopt, "cap-root-write"},
    {CallerKind::kRoot, OpKind::kWrite, 04666, HeldKind::kNone, true,
     SetupKind::kWriteBeforeCapability, std::nullopt, "cap-root-setuid-write"},
    {CallerKind::kNoFsetid, OpKind::kWrite, 04666, HeldKind::kNone, true,
     SetupKind::kPlain, std::nullopt, "sgid2b-setuid-nofsetid-capwrite"},
    {CallerKind::kUserNs, OpKind::kWrite, 04666, HeldKind::kNone, true,
     SetupKind::kPlain, std::nullopt, "sgid2b-setuid-userns-capwrite"},
    {CallerKind::kOther, OpKind::kWrite, 06666, HeldKind::kWrite, false,
     SetupKind::kChmodWhileHeld, std::nullopt, "sgid2b-suid-other-chmodheld"},
    {CallerKind::kMember, OpKind::kWrite, 06666, HeldKind::kWrite, false,
     SetupKind::kChmodWhileHeld, std::nullopt, "sgid2b-suid-member-chmodheld"},
};

// The checks of credentials.sh's setgid block that a product cell subsumes,
// by every axis (and the file's owner): bob's mutation (write, fallocate,
// punch, zero, copy_file_range or truncate) of his own 02666 file, and
// alice's, whose results the same cell's comparison answers.
struct AliasedCase {
  constexpr AliasedCase(CallerKind caller_in, OpKind op_in, mode_t mode_in,
                        HeldKind held_in, bool file_capability_in,
                        SetupKind setup_in, std::optional<uid_t> file_uid_in,
                        std::string_view warm_first_in,
                        std::string_view warm_second_in,
                        std::string_view cold_in)
      : caller(caller_in),
        op(op_in),
        mode(mode_in),
        held(held_in),
        file_capability(file_capability_in),
        setup(setup_in),
        file_uid(file_uid_in),
        warm_first(warm_first_in),
        warm_second(warm_second_in),
        cold(cold_in) {}

  CallerKind caller;
  OpKind op;
  mode_t mode;
  HeldKind held;
  bool file_capability;
  SetupKind setup;
  std::optional<uid_t> file_uid;
  std::string_view warm_first;
  std::string_view warm_second;
  std::string_view cold;
  std::optional<uid_t> chown_uid = std::nullopt;
};

// credentials.sh's setgid block checked each operation's mode once, and
// re-read it after the caches dropped. "sgid-<op>-cold-cache" now answers the
// cold instance, which runs the operation after the drop and compares
// everything, a stronger check than the old re-read; the old names keep their
// place.
constexpr AliasedCase kAliased[] = {
    {CallerKind::kOwner, OpKind::kFallocate, 02666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid-op-fallocate",
     "sgid-fallocate-matches-native", "sgid-fallocate-cold-cache"},
    {CallerKind::kOwner, OpKind::kPunchHole, 02666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid-op-punch",
     "sgid-punch-matches-native", "sgid-punch-cold-cache"},
    {CallerKind::kOwner, OpKind::kZeroRange, 02666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid-op-zero",
     "sgid-zero-matches-native", "sgid-zero-cold-cache"},
    {CallerKind::kOwner, OpKind::kCopyFileRange, 02666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid-op-copy",
     "sgid-copy_file_range-matches-native", "sgid-copy_file_range-cold-cache"},
    {CallerKind::kOwner, OpKind::kTruncate, 02666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid-op-truncate",
     "sgid-truncate-matches-native", "sgid-truncate-cold-cache"},
    {CallerKind::kOwner, OpKind::kWrite, 02666, HeldKind::kNone, false,
     SetupKind::kPlain, std::nullopt, "sgid-op-write",
     "sgid-write-matches-native", "sgid-write-cold-cache"},
    // The control's mode check: alice's write leaves bob's 02666 file as the
    // native one is left, setgid kept.
    {CallerKind::kMember, OpKind::kWrite, 02666, HeldKind::kNone, false,
     SetupKind::kPlain, kBobUid, "sgid-group-member-keeps", "", ""},
};

// The check name of a case the registry derives: the mode, the caller, the
// operation, then each axis beyond them that is not its default, in a fixed
// order. A case a kPorted row pins carries that row's name instead.
std::string DerivedBase(CallerKind caller, OpKind op, mode_t mode,
                        HeldKind held, bool file_capability, SetupKind setup) {
  std::string name = absl::StrFormat("%04o-%s-%s", static_cast<unsigned>(mode),
                                     CallerName(caller), OpName(op));
  if (file_capability) {
    absl::StrAppend(&name, "-cap");
  }
  switch (held) {
    case HeldKind::kNone:
      break;
    case HeldKind::kRead:
      absl::StrAppend(&name, "-held");
      break;
    case HeldKind::kWrite:
      absl::StrAppend(&name, "-heldwrite");
      break;
  }
  if (setup == SetupKind::kChmodWhileHeld) {
    absl::StrAppend(&name, "-chmodheld");
  }
  if (setup == SetupKind::kWriteBeforeCapability) {
    absl::StrAppend(&name, "-writecap");
  }
  return name;
}

// Whether a table row is about the same cell of the axes as `c` (the cache
// apart: a row names both its instances).
template <typename Row>
bool SameCell(const Row &row, const CaseSpec &c) {
  return row.caller == c.caller && row.op == c.op && row.mode == c.mode &&
         row.held == c.held && row.file_capability == c.file_capability &&
         row.setup == c.setup && row.file_uid == c.file_uid &&
         row.chown_uid == c.chown_uid;
}

// The extra check names the instance `c` of an aliased cell answers.
void AddAliases(const AliasedCase &a, CaseSpec &c) {
  if (c.cache == CacheKind::kCold) {
    if (!a.cold.empty()) c.aliases.emplace_back(a.cold);
    return;
  }
  if (!a.warm_first.empty()) c.aliases.emplace_back(a.warm_first);
  if (!a.warm_second.empty()) c.aliases.emplace_back(a.warm_second);
}

CaseSpec MakeCase(CallerKind caller, OpKind op, mode_t mode, HeldKind held,
                  bool file_capability, SetupKind setup, CacheKind cache,
                  std::optional<uid_t> file_uid,
                  std::optional<uid_t> chown_uid = std::nullopt) {
  CaseSpec c{
      .base = DerivedBase(caller, op, mode, held, file_capability, setup),
      .caller = caller,
      .op = op,
      .mode = mode,
      .held = held,
      .file_capability = file_capability,
      .setup = setup,
      .cache = cache,
      .file_uid = file_uid,
      .chown_uid = chown_uid};
  for (const PortedCase &p : kPorted) {
    if (SameCell(p, c)) c.base = std::string(p.name);
  }
  for (const AliasedCase &a : kAliased) {
    if (SameCell(a, c)) AddAliases(a, c);
  }
  return c;
}

// The file states of the product: setuid, setgid with and without group
// execute, both (with and without group execute), and neither.
constexpr mode_t kProductModes[] = {06666, 04666, 02666,
                                    02776, 06776, kNoSetidMode};

constexpr CallerKind kProductCallers[] = {
    CallerKind::kOwner,        CallerKind::kOther,    CallerKind::kMember,
    CallerKind::kRoot,         CallerKind::kNoFsetid, CallerKind::kUserNs,
    CallerKind::kUserNsMapped, CallerKind::kFsetid,
};

// Why a combination of the axes is not a case, or nullopt where it is one.
// The product is every combination of the axes minus these; the reasons are
// logged by the last test.
std::optional<std::string_view> ExclusionReason(mode_t mode, HeldKind held,
                                                SetupKind setup) {
  if (setup == SetupKind::kChmodWhileHeld && held != HeldKind::kWrite) {
    return "a chmod while held needs root's writable hold, which is the "
           "case's hold, so its held is always for writing";
  }
  if (setup == SetupKind::kChmodWhileHeld && mode == kNoSetidMode) {
    return "the chmod to 0666 changes nothing, so the case would be the "
           "plain one";
  }
  return std::nullopt;
}

// The exclusions' reasons, each once, for the log.
std::vector<std::string_view> ExclusionReasons() {
  std::vector<std::string_view> reasons;
  for (mode_t mode : kProductModes) {
    for (HeldKind held : {HeldKind::kNone, HeldKind::kRead, HeldKind::kWrite}) {
      for (SetupKind setup : {SetupKind::kPlain, SetupKind::kChmodWhileHeld}) {
        std::optional<std::string_view> why =
            ExclusionReason(mode, held, setup);
        if (why.has_value() && absl::c_find(reasons, *why) == reasons.end()) {
          reasons.push_back(*why);
        }
      }
    }
  }
  return reasons;
}

// Every combination of the remaining axes for one operation, caller and file
// state, minus the exclusions, as `add` takes them.
void AddAxesOf(OpKind op, CallerKind caller, mode_t mode,
               absl::FunctionRef<void(const CaseSpec &)> add) {
  for (HeldKind held : {HeldKind::kNone, HeldKind::kRead, HeldKind::kWrite}) {
    for (bool file_capability : {false, true}) {
      for (SetupKind setup : {SetupKind::kPlain, SetupKind::kChmodWhileHeld}) {
        if (ExclusionReason(mode, held, setup).has_value()) continue;
        for (CacheKind cache : {CacheKind::kWarm, CacheKind::kCold}) {
          add(MakeCase(caller, op, mode, held, file_capability, setup, cache,
                       std::nullopt));
        }
      }
    }
  }
}

void AddPortedAxesOf(const PortedCase &p,
                     absl::FunctionRef<void(const CaseSpec &)> add) {
  if (p.op != SelectedOperation()) return;
  for (CacheKind cache : {CacheKind::kWarm, CacheKind::kCold}) {
    add(MakeCase(p.caller, p.op, p.mode, p.held, p.file_capability, p.setup,
                 cache, p.file_uid, p.chown_uid));
  }
}

std::vector<CaseSpec> BuildCases() {
  std::vector<CaseSpec> cases;
  auto add = [&](const CaseSpec &c) {
    for (const CaseSpec &have : cases) {
      if (have.base == c.base && have.cache == c.cache) return;
    }
    cases.push_back(c);
  };
  for (CallerKind caller : kProductCallers) {
    for (mode_t mode : kProductModes) {
      AddAxesOf(SelectedOperation(), caller, mode, add);
    }
  }
  // The cells a credentials.sh row pins that the product does not hold: a
  // mode or file owner beyond it.
  for (const PortedCase &p : kPorted) {
    AddPortedAxesOf(p, add);
  }
  return cases;
}

}  // namespace

const std::vector<CaseSpec> &AllCases() {
  static const absl::NoDestructor<std::vector<CaseSpec>> kCases(BuildCases());
  return *kCases;
}

const std::vector<Divergence> &Divergences() {
  std::span<const Divergence> rows = OperationDivergences();
  static const absl::NoDestructor<std::vector<Divergence>> kDivergences(
      rows.begin(), rows.end());
  return *kDivergences;
}

namespace {

// The file of the case's instance in its tree: the warm one's, or the cold
// one's own, made beside the warm one before the caches dropped.
std::string FileName(const CaseSpec &c) {
  return c.cache == CacheKind::kCold ? c.base + ".cold" : c.base;
}

// The check names the instance logs: its own, with the cold instance's
// "-cold-cache", and the aliases of the checks it answers.
std::vector<std::string> InstanceNames(const CaseSpec &c) {
  std::vector<std::string> names = {
      c.cache == CacheKind::kCold ? c.base + "-cold-cache" : c.base};
  names.insert(names.end(), c.aliases.begin(), c.aliases.end());
  return names;
}

// The paths of one side: where the operation happens, and the same file
// seen on the backing file system (for the native side they are the same
// path; for the mount side the backing path is the one dcfs serves).
struct Sides {
  std::string op_path;
  std::string backing_path;
};

Sides NativeSides(const CaseSpec &c) {
  std::string file = FileName(c);
  return {.op_path = Path(Native(), file),
          .backing_path = Path(Native(), file)};
}

Sides MountSides(const CaseSpec &c) {
  std::string file = FileName(c);
  return {.op_path = Path(kMnt, absl::StrCat(kMountSubdir, "/", file)),
          .backing_path = Path(MountDir(), file)};
}

// The case's file at `path`, with contents, owned by `owner`:group, in its
// mode. A kChmodWhileHeld case's file starts at 0666: its chmod to the
// case's mode happens inside the case, with the hold open, so that the
// backing file and the passthrough were set up while it was 0666.
absl::Status MakeCaseFile(const CaseSpec &c, std::string_view path,
                          uid_t owner) {
  if (c.op == OpKind::kCopyFileRange) {
    // The source is not under test: root owns it and every caller can read it.
    std::string source = absl::StrCat(path, ".source");
    RETURN_IF_ERROR(WriteFile(source, kCopySourceData));
    RETURN_IF_ERROR(backing::Fchownat(DirFd::Cwd(), source, 0, 0, 0));
    RETURN_IF_ERROR(syscalls::chmod(source, 0644));
  }
  RETURN_IF_ERROR(WriteFile(path, "test-data\n"));
  RETURN_IF_ERROR(
      backing::Fchownat(DirFd::Cwd(), path, owner, kSharedGroup, 0));
  return syscalls::chmod(
      path, c.setup == SetupKind::kChmodWhileHeld ? kNoSetidMode : c.mode);
}

// The reason a divergence row carries while it is a finding on this branch;
// the orchestrator's allocator issues the row id before the review.
constexpr std::string_view kFindingReason = "finding, F???";

// The verdict on one case instance: the sides agree, the difference is a
// table row's, the row's answers moved, or there is no row (a finding).
enum class Verdict { kSame, kKnownDivergence, kChangedRow, kFinding };

struct CaseRecord {
  std::string name;
  std::string native;
  std::string mount;
  std::string backing;
  bool diverged;
};

// What the phases ran, for the table's test: suite-wide state.
std::vector<CaseRecord> &Records() {
  static absl::NoDestructor<std::vector<CaseRecord>> records;
  return *records;
}

// What one instance answered: the operation's outcome and the file's state
// natively ("ok 0:2000 666 -"), the same through the mount, the mount's state
// alone, and the backing file's.
struct Answers {
  std::string native;
  std::string dcfs;
  std::string mount_state;
  std::string backing;
};

// The warm runs' outcomes (native, mount) by case, for the restat of the
// same files after the caches dropped.
absl::flat_hash_map<std::string, std::pair<std::string, std::string>> &
WarmOutcomes() {
  static absl::NoDestructor<
      absl::flat_hash_map<std::string, std::pair<std::string, std::string>>>
      warm;
  return *warm;
}

// The verdict of `answers` for the case named `name` against `table`, and
// the row it was judged by, if any: the sides agree (and the backing file
// with the mount), the difference is a row's, or the row's answers moved, or
// no row covers it.
Verdict Judge(std::span<const Divergence> table, std::string_view name,
              const Answers &answers, const Divergence **row) {
  *row = nullptr;
  if (answers.native == answers.dcfs &&
      answers.mount_state == answers.backing) {
    return Verdict::kSame;
  }
  for (const Divergence &d : table) {
    if (NameMatches(d.pattern, name)) {
      *row = &d;
      break;
    }
  }
  if (*row == nullptr) return Verdict::kFinding;
  if ((*row)->native == answers.native && (*row)->dcfs == answers.dcfs &&
      answers.mount_state == answers.backing) {
    return Verdict::kKnownDivergence;
  }
  return Verdict::kChangedRow;
}

// Logs one check-name line, so a case name is findable in the log whatever
// its verdict.
void Log(std::string_view verdict, const std::vector<std::string> &names) {
  for (const std::string &name : names) {
    absl::PrintF("SETID-DIFF %s %s\n", verdict, name);
  }
}

// Judges the instance against the table, logs its names with the verdict
// (after it is known), fails the test on a finding or a changed row, and
// records it for the table's test.
void Report(const std::vector<std::string> &names, const Answers &answers) {
  const Divergence *row = nullptr;
  Verdict verdict = Judge(Divergences(), names.front(), answers, &row);
  switch (verdict) {
    case Verdict::kSame:
      Log("PASS", names);
      break;
    case Verdict::kKnownDivergence:
      Log(absl::StrCat("PASS (divergence ", row->pattern, ")"), names);
      break;
    case Verdict::kChangedRow:
      Log("FAIL (the divergence row changed)", names);
      ADD_FAILURE() << names.front() << ": the divergence row " << row->pattern
                    << " pins native '" << row->native << "' and dcfs '"
                    << row->dcfs << "', and this run answered native '"
                    << answers.native << "', dcfs '" << answers.dcfs
                    << "', backing '" << answers.backing << "'";
      break;
    case Verdict::kFinding:
      Log(absl::StrCat("FAIL (", kFindingReason, ")"), names);
      ADD_FAILURE() << names.front() << ": " << kFindingReason
                    << " -- no approved divergence row matches. native '"
                    << answers.native << "', dcfs '" << answers.dcfs
                    << "', backing '" << answers.backing
                    << "'. The row to add:\n"
                    << absl::StrFormat(
                           R"({"%s", "%s", "%s", "%s", "<approval>"},)",
                           names[0], answers.native, answers.dcfs,
                           kFindingReason);
      break;
  }
  Records().push_back({.name = names.front(),
                       .native = answers.native,
                       .mount = answers.dcfs,
                       .backing = answers.backing,
                       .diverged = verdict != Verdict::kSame});
}

// Runs the case's operation on one side, as its caller, with the root steps
// its axes ask for done first, in this order: the kChmodWhileHeld setup (the
// writable hold, then the chmod), the kWriteBeforeCapability write, the
// capability, then the hold the operation runs beside. The steps are the
// parent's (root's), the caller's operation the child's.
absl::StatusOr<std::string> RunOpOnSide(const CaseSpec &c, const Sides &sides) {
  std::optional<FileDescriptor> hold;
  if (c.setup == SetupKind::kChmodWhileHeld) {
    ASSIGN_OR_RETURN(FileDescriptor fd,
                     syscalls::open(sides.op_path, O_WRONLY | O_APPEND));
    hold = std::move(fd);
    RETURN_IF_ERROR(syscalls::chmod(sides.op_path, c.mode));
  }
  if (c.setup == SetupKind::kWriteBeforeCapability) {
    ASSIGN_OR_RETURN(FileDescriptor fd,
                     syscalls::open(sides.op_path, O_WRONLY | O_APPEND));
    RETURN_IF_ERROR(backing::Write(fd, "x\n", 2).status());
  }
  if (c.file_capability) {
    RETURN_IF_ERROR(SetFileCapability(sides.op_path));
  }
  if (c.held == HeldKind::kRead ||
      (c.held == HeldKind::kWrite && c.setup != SetupKind::kChmodWhileHeld)) {
    ASSIGN_OR_RETURN(FileDescriptor fd,
                     syscalls::open(sides.op_path, c.held == HeldKind::kRead
                                                       ? O_RDONLY
                                                       : O_WRONLY | O_APPEND));
    hold = std::move(fd);
  }
  switch (c.op) {
    case OpKind::kWrite:
      return RunAsCaller(c.caller, [&] { return WriteOutcome(sides.op_path); });
    // fallocate(2), "Allocating disk space", "Deallocating file space" and
    // "Zeroing file space": mode 0 allocates; punching and zeroing keep the
    // size, as credentials.sh's testutil fallocate cases did (FALLOC_FL_
    // ZERO_RANGE | FALLOC_FL_KEEP_SIZE, tools/testutil.c).
    // https://man7.org/linux/man-pages/man2/fallocate.2.html
    case OpKind::kFallocate:
      return RunAsCaller(c.caller,
                         [&] { return FallocateOutcome(sides.op_path, 0); });
    case OpKind::kPunchHole:
      return RunAsCaller(c.caller, [&] {
        return FallocateOutcome(sides.op_path,
                                FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE);
      });
    case OpKind::kZeroRange:
      return RunAsCaller(c.caller, [&] {
        return FallocateOutcome(sides.op_path,
                                FALLOC_FL_ZERO_RANGE | FALLOC_FL_KEEP_SIZE);
      });
    case OpKind::kCopyFileRange:
      return RunAsCaller(c.caller,
                         [&] { return CopyFileRangeOutcome(sides.op_path); });
    case OpKind::kTruncate:
      return RunAsCaller(c.caller,
                         [&] { return TruncateOutcome(sides.op_path); });
    case OpKind::kOTrunc:
      return RunAsCaller(c.caller,
                         [&] { return OTruncOutcome(sides.op_path); });
    case OpKind::kChown:
      return RunAsCaller(c.caller, [&] {
        return ChownOutcome(sides.op_path,
                            c.chown_uid.value_or(static_cast<uid_t>(-1)));
      });
    case OpKind::kSetAcl:
      return RunAsCaller(c.caller,
                         [&] { return SetAclOutcome(sides.op_path); });
  }
  return InternalErrorBuilder() << "no such operation";
}

// One case, one instance: the operation natively and through the mount, the
// three states, the verdict, the log line and the gtest failures. The
// native result is the oracle: nothing else decides what the answers must
// be, but a table row may pin an approved difference.
void CheckCase(const CaseSpec &c) {
  std::vector<std::string> names = InstanceNames(c);
  Sides native_sides = NativeSides(c);
  Sides mount_sides = MountSides(c);

  ASSERT_OK_AND_ASSIGN(std::string native_outcome,
                       RunOpOnSide(c, native_sides));
  ASSERT_OK_AND_ASSIGN(std::string mount_outcome, RunOpOnSide(c, mount_sides));
  ASSERT_OK_AND_ASSIGN(FileState native_state,
                       ReadState(native_sides.backing_path));
  ASSERT_OK_AND_ASSIGN(FileState mount_state, ReadState(mount_sides.op_path));
  ASSERT_OK_AND_ASSIGN(FileState backing_state,
                       ReadState(mount_sides.backing_path));

  Answers answers = {
      .native = absl::StrCat(native_outcome, " ", StateText(native_state)),
      .dcfs = absl::StrCat(mount_outcome, " ", StateText(mount_state)),
      .mount_state = StateText(mount_state),
      .backing = StateText(backing_state)};
  if (c.cache == CacheKind::kWarm) {
    // What the restat of this warm file answers for the operation, which
    // does not run again.
    WarmOutcomes()[c.base] = {native_outcome, mount_outcome};
  }
  Report(names, answers);
}

// The warm file of a case, re-read after the caches dropped, judged as the
// case itself was: the operation's outcome is the warm run's, the states are
// read again, and the same table row (or none) must still describe them.
void RestatWarm(const CaseSpec &c) {
  auto warm = WarmOutcomes().find(c.base);
  ASSERT_TRUE(warm != WarmOutcomes().end())
      << c.base << " has no warm run: run the whole suite, not a filter";
  Sides native_sides = NativeSides(c);
  Sides mount_sides = MountSides(c);
  ASSERT_OK_AND_ASSIGN(FileState native_state,
                       ReadState(native_sides.backing_path));
  ASSERT_OK_AND_ASSIGN(FileState mount_state, ReadState(mount_sides.op_path));
  ASSERT_OK_AND_ASSIGN(FileState backing_state,
                       ReadState(mount_sides.backing_path));
  Answers answers = {
      .native = absl::StrCat(warm->second.first, " ", StateText(native_state)),
      .dcfs = absl::StrCat(warm->second.second, " ", StateText(mount_state)),
      .mount_state = StateText(mount_state),
      .backing = StateText(backing_state)};
  Report({c.base + "-restat"}, answers);
}

// Whether some case this run diverged, and its name is one the row covers.
bool RowExercised(const Divergence &d) {
  return absl::c_any_of(Records(), [&](const CaseRecord &r) {
    return r.diverged && NameMatches(d.pattern, r.name);
  });
}

// Whether some row of the table covers the case named `name`.
bool HasRow(std::string_view name) {
  return absl::c_any_of(Divergences(), [&](const Divergence &d) {
    return NameMatches(d.pattern, name);
  });
}

TEST(SetidDiffTest, EveryOperationMatchesTheBackingNativelyAndThroughTheMount) {
  for (const CaseSpec &c : AllCases()) {
    SCOPED_TRACE(c.base);
    // The files of both cache kinds are made now, so the cache holds the
    // cold ones when the caches drop: name.cold beside name, before any
    // check.
    ASSERT_THAT(MakeCaseFile(c, NativeSides(c).op_path, CaseFileUid(c)),
                IsOk());
    ASSERT_THAT(MakeCaseFile(c, MountSides(c).op_path, CaseFileUid(c)), IsOk());
    if (c.cache == CacheKind::kWarm) {
      ASSERT_NO_FATAL_FAILURE(CheckCase(c));
    }
  }
}

size_t WarmCaseCount() {
  return absl::c_count_if(AllCases(), [](const CaseSpec &c) {
    return c.cache == CacheKind::kWarm;
  });
}

// The tests share files and records, in the order they are written: a filter
// or a shuffle that skips the first would pass the others on nothing.
TEST(SetidDiffTest, TheAnswersSurviveAColdCache) {
  ASSERT_EQ(WarmOutcomes().size(), WarmCaseCount())
      << "the warm cases did not run first: run the whole suite in order, "
         "do not filter or shuffle it";
  ASSERT_THAT(DropCachesQuiesced(Src()), IsOk());
  for (const CaseSpec &c : AllCases()) {
    SCOPED_TRACE(c.base);
    if (c.cache == CacheKind::kCold) {
      ASSERT_NO_FATAL_FAILURE(CheckCase(c));
    } else {
      ASSERT_NO_FATAL_FAILURE(RestatWarm(c));
    }
  }
  // The files of an approved divergence differ between the trees by design:
  // each was judged against its row above, so they leave the comparison.
  for (const CaseSpec &c : AllCases()) {
    if (!HasRow(InstanceNames(c).front())) continue;
    ASSERT_THAT(syscalls::unlink(NativeSides(c).op_path), IsOk());
    ASSERT_THAT(syscalls::unlink(MountSides(c).op_path), IsOk());
  }
  ASSERT_THAT(CompareTrees(Native(), MountDir()), IsOk())
      << "the two trees differ";
}

TEST(SetidDiffTest, EveryDivergenceHasARowAndEveryRowDiverges) {
  // Every case answered once, and every warm one a second time (its restat).
  ASSERT_EQ(Records().size(), AllCases().size() + WarmCaseCount())
      << "the earlier tests did not run: run the whole suite in order, do "
         "not filter or shuffle it";
  absl::PrintF("SETID-DIFF CASES %d\n", AllCases().size());
  for (std::string_view reason : ExclusionReasons()) {
    absl::PrintF("SETID-DIFF EXCLUDED %s\n", reason);
  }
  for (const Divergence &d : Divergences()) {
    EXPECT_TRUE(RowExercised(d))
        << "the divergence row " << d.pattern
        << " is vanished: no case this run diverged the way it pins";
  }
  for (const CaseRecord &r : Records()) {
    if (!r.diverged) continue;
    EXPECT_TRUE(HasRow(r.name))
        << "the divergence of " << r.name << " has no approved row: native '"
        << r.native << "', dcfs '" << r.mount << "'";
  }
}

// The matcher and the verdicts, over a table of their own: they do not need
// the mount, and the real table's rows may all be exercised or all gone.
TEST(SetidDiffJudgeTest, NameMatchesGlobs) {
  EXPECT_TRUE(NameMatches("a*", "abc"));
  EXPECT_TRUE(NameMatches("a?c", "abc"));
  EXPECT_TRUE(NameMatches("*-cap*", "2666-root-write-cap-held"));
  EXPECT_TRUE(NameMatches("abc", "abc"));
  EXPECT_FALSE(NameMatches("a?c", "ac"));
  EXPECT_FALSE(NameMatches("abc", "abcd"));
  EXPECT_FALSE(NameMatches("*-cap", "x-cap-held"));
}

TEST(SetidDiffJudgeTest, VerdictsOfAFakeTable) {
  std::vector<Divergence> table = {{.pattern = "6*-x-write",
                                    .native = "ok 0:0 2666 -",
                                    .dcfs = "ok 0:0 666 -",
                                    .reason = "reason",
                                    .approval = "approval"}};
  const Divergence *row = nullptr;
  Answers same = {.native = "ok 0:0 666 -",
                  .dcfs = "ok 0:0 666 -",
                  .mount_state = "0:0 666 -",
                  .backing = "0:0 666 -"};
  EXPECT_EQ(Judge(table, "6666-x-write", same, &row), Verdict::kSame);
  Answers known = {.native = "ok 0:0 2666 -",
                   .dcfs = "ok 0:0 666 -",
                   .mount_state = "0:0 666 -",
                   .backing = "0:0 666 -"};
  EXPECT_EQ(Judge(table, "6666-x-write", known, &row),
            Verdict::kKnownDivergence);
  ASSERT_NE(row, nullptr);
  EXPECT_EQ(row->pattern, "6*-x-write");
  EXPECT_EQ(Judge(table, "2666-y-write", known, &row), Verdict::kFinding);
  EXPECT_EQ(row, nullptr);
  Answers moved = {.native = "ok 0:0 2666 -",
                   .dcfs = "ok 0:0 4666 -",
                   .mount_state = "0:0 666 -",
                   .backing = "0:0 666 -"};
  EXPECT_EQ(Judge(table, "6666-x-write", moved, &row), Verdict::kChangedRow);
  // The sides agree, but the mount and its backing file do not, and no row
  // covers it: a finding, not the same.
  Answers backing_split = {.native = "ok 0:0 666 -",
                           .dcfs = "ok 0:0 666 -",
                           .mount_state = "0:0 666 -",
                           .backing = "0:0 2666 -"};
  EXPECT_EQ(Judge(table, "2666-y-write", backing_split, &row),
            Verdict::kFinding);
  Answers split = {.native = "ok 0:0 2666 -",
                   .dcfs = "ok 0:0 666 -",
                   .mount_state = "0:0 666 -",
                   .backing = "0:0 2666 -"};
  EXPECT_EQ(Judge(table, "6666-x-write", split, &row), Verdict::kChangedRow);
  EXPECT_EQ(Judge({}, "6666-x-write", known, &row), Verdict::kFinding);
}

// The mount, and the two directories the cases live in.
class SetidDiffEnvironment : public ::testing::Environment {
 public:
  void SetUp() override { ASSERT_THAT(Prepare(), IsOk()); }

  void TearDown() override {
    // SetUp may have failed before it mounted.
    if (mount_ != nullptr) EXPECT_THAT(mount_->Unmount(), IsOk());
  }

 private:
  absl::Status Prepare() {
    RETURN_IF_ERROR(Mkdir(Src()));
    RETURN_IF_ERROR(Mkdir(Native()));
    RETURN_IF_ERROR(Mkdir(MountDir()));
    ASSIGN_OR_RETURN(mount_, DcfsMount::Start({.source = Src(),
                                               .mountpoint = std::string(kMnt),
                                               .cache_db = "/cache/dcfs.db"}));
    return absl::OkStatus();
  }

  std::unique_ptr<DcfsMount> mount_;
};

::testing::Environment *const kEnvironment =
    ::testing::AddGlobalTestEnvironment(new SetidDiffEnvironment);

}  // namespace

}  // namespace dcfs::setid_diff
