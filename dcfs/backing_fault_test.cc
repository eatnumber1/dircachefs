// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Fault-injection tests for the xattr and group reads in dcfs/backing.cc: the
// value or the list of xattrs can grow between the size query and the read
// that follows (and a thread's group list between getgroups(2)'s count and
// its read), and no real filesystem can be made to do that
// deterministically; for a symlink target longer than any this kernel's test
// filesystems hold, or that fills its buffer; for a capget(2) that
// fails, which only an LSM policy makes it do; for the sets a capset(2) is
// given, and one that fails where no real call would; and for the birth time a
// statx(2) reports (BtimeFault: a dummy under a clear bit, an omitted one,
// a reported epoch), which no real filesystem reports wrongly (the btime
// design note's fault tests, on the backing stack of BackingBtimeFaultTest
// below, as backing_test.cc's BackingTest); for a statx(2) that gives no
// unique mount id; and for the start and the stop with each of their SQLite
// calls failing in turn (StartFaultTest), which no real database can be made
// to do one call at a time. A separate binary (see
// BUILD.bazel) because its link-time symbol wrapping (-Wl,--wrap=...) rewrites
// every reference to the wrapped symbols in the whole binary it links into.
//
// Each wrapped libc function (__wrap_X below) is a thin, test-local fake:
// by default it forwards straight to the real implementation (__real_X),
// and only deviates when a test has armed FaultState for the specific path
// it cares about. No production code is touched by any of this.

#include <fcntl.h>
#include <linux/capability.h>
#include <linux/fs.h>  // FS_IOC_GETFLAGS
#include <linux/limits.h>
#include <linux/stat.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>

#include <algorithm>
#include <cerrno>
#include <cstdarg>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/fixed_array.h"
#include "absl/container/flat_hash_map.h"
#include "absl/functional/function_ref.h"
#include "absl/log/log_entry.h"
#include "absl/log/log_sink.h"
#include "absl/log/log_sink_registry.h"
#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/capability_set.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/wrapper_calls.h"
#include "dcfs/as_caller.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/exit_status.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_fds.h"
#include "dcfs/mounts_below.h"
#include "dcfs/protocol_events.h"
#include "dcfs/sqlite.h"
#include "dcfs/testonly/cache_rows.h"
#include "dcfs/testonly/cache_vs_backing.h"
#include "dcfs/testonly/capabilities.h"
#include "dcfs/testonly/trace_recorder.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "sqlite3.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::Optional;

// The dummy a poisoned birth time holds (btime design note, section 0):
// statx(2) man-pages 6.7, a filesystem that does not support a field "will
// fill in a dummy value ... if one is available". chosen: a value no real
// birth time holds (the test files are created at run time), so a stored
// dummy never reads as reported.
constexpr int64_t kDummyBtimeSeconds = 1;
constexpr uint32_t kDummyBtimeNanoseconds = 2;

// What statx(2) reports for the birth time while `btime_fault` is armed
// (the btime design note's fault tests): kPoison, the STATX_BTIME bit is
// clear and the field holds a nonzero dummy; kOmit, the bit is clear and
// the field is 0,0; kKnownZero, the bit is set and the field is 0,0 (a
// reported epoch, ruling R1). Reset with the rest of FaultState.
enum class BtimeFault { kNone, kPoison, kOmit, kKnownZero };

// Shared, test-local state the __wrap_* functions below consult. Reset by
// BackingFaultTest::TearDown() after every test, so tests never leak their
// fault into one another.
struct FaultState {
  // getxattr: once this path/name pair is seen on a size-query call
  // (value == nullptr, size == 0), setxattr()s `grow_value` onto it for
  // real -- between the query and the read that immediately follows -- so
  // the subsequent read call gets a genuine ERANGE from the kernel.
  std::string getxattr_path;
  std::string getxattr_name;
  std::string grow_value;
  bool grown = false;
  // The calls on that path (and name) so far, sizing and reading alike.
  int getxattr_calls = 0;
  int listxattr_calls = 0;

  // listxattr: once this path is seen on a size-query call, setxattr()s a
  // brand new xattr (name `grow_new_name`) onto it for real, growing the
  // list between the query and the read that immediately follows.
  std::string listxattr_path;
  std::string grow_new_name;

  // readlinkat and statx: for this descriptor (read with an empty path), the
  // symlink's target is `fake_target`, truncated to the buffer as the kernel
  // does, never delegating to the real readlinkat(2). With
  // `fake_statx_size` set, statx reports that size for it, as a filesystem
  // whose targets are longer than any this kernel's test filesystems hold
  // would.
  int fake_link_fd = -1;
  std::string fake_target;
  std::optional<uint64_t> fake_statx_size;
  // readlinkat of a descriptor (an empty path): if nonzero, fails with this
  // errno, as on a device that cannot read the target.
  int readlink_errno = 0;

  // capget: if nonzero, fails every call with this errno, as an LSM's
  // security_capget can (kernel/capability.c:cap_get_target_pid (Linux
  // v7.3-rc7); SELinux's PROCESS__GETCAP check,
  // security/selinux/hooks.c:selinux_capget), after the first
  // `capget_calls_before_errno` calls, which succeed.
  int capget_errno = 0;
  int capget_calls_before_errno = 0;
  // Every capget call so far.
  int capget_calls = 0;

  // capset: the effective set of every call, in order; and, if
  // `capset_errno` is nonzero, every call after the first
  // `capset_calls_before_errno` fails with it, as capset(2) does with EPERM
  // for a set it refuses (kernel/capability.c:SYSCALL_DEFINE2(capset) (Linux
  // v7.3-rc7)).
  std::vector<CapabilitySet> capset_effective;
  int capset_errno = 0;
  int capset_calls_before_errno = 0;

  // fcntl: the F_SETLEASE calls so far, and, if nonzero, the errno F_SETSIG
  // (ENOMEM: fs/fcntl.c:f_owner_sig (Linux v7.3-rc7)) or F_SETLEASE fails with.
  int setsig_errno = 0;
  int setlease_errno = 0;
  int setlease_calls = 0;

  // getgroups: if set, the call after the first (the read that follows the
  // count) fails with EINVAL, as the kernel's does when the list has grown
  // past the buffer (kernel/groups.c:177 (Linux v7.3-rc7)); it does not
  // look at the size, since a process with no supplementary groups counts 0
  // and reads with size 0. `getgroups_calls` counts every call.
  bool getgroups_list_grew = false;
  int getgroups_calls = 0;

  // statx: the birth time the kernel reports while armed (BtimeFault).
  BtimeFault btime_fault = BtimeFault::kNone;
  // statx: if nonzero, a call that asks for the unique mount id fails with
  // this errno; if `statx_no_unique_mount_id`, it answers without one, as a
  // kernel before 98d2b4308197 (Linux v6.8) does.
  int statx_unique_mount_id_errno = 0;
  bool statx_no_unique_mount_id = false;

  // SQLite: while `sqlite_counting`, the first prepare and step of each
  // statement and the first bind of each of its integer parameters are
  // counted (`sqlite_seen`: the repeats are the same code), and the one that
  // makes `sqlite_calls` reach `sqlite_fail_at` (1 is the first) fails with
  // SQLITE_IOERR_READ without being made.
  bool sqlite_counting = false;
  absl::flat_hash_map<std::string, int> sqlite_seen;
  // How many of each are counted: one, or from the end of a start's probe on
  // (RereadBegins), where the re-read makes them again, two.
  int sqlite_repeats = 1;
  int sqlite_calls = 0;
  int sqlite_fail_at = 0;

  // BackingFstat: if nonzero, every call fails with this errno.
  int fstat_errno = 0;
};

FaultState &GetFaultState() {
  static FaultState *state = new FaultState();
  return *state;
}

// The text `stmt` was prepared from, or "" if SQLite kept none.
std::string_view TextOf(sqlite3_stmt *stmt) {
  return absl::NullSafeStringView(sqlite3_sql(stmt));
}

// Whether this SQLite call of `db` is the one to fail (FaultState::
// sqlite_fail_at); if so, `db` reports the failure as SQLite would. `what`
// and the statement's text `sql` say which call it is.
bool FailThisSqliteCall(::sqlite3 *db, std::string_view what,
                        std::string_view sql) {
  FaultState &st = GetFaultState();
  if (!st.sqlite_counting ||
      ++st.sqlite_seen[absl::StrCat(what, " ", sql)] > st.sqlite_repeats ||
      ++st.sqlite_calls != st.sqlite_fail_at) {
    return false;
  }
  sqlite3_set_errmsg(db, SQLITE_IOERR_READ, "injected");
  return true;
}

}  // namespace
}  // namespace dcfs

extern "C" {

// (The text pointers as void: only their address is passed on.)
int __real_sqlite3_prepare_v3(sqlite3 *db, const void *sql, int size,
                              unsigned int flags, sqlite3_stmt **stmt,
                              const void **tail);
int __real_sqlite3_step(sqlite3_stmt *stmt);
int __real_sqlite3_bind_int64(sqlite3_stmt *stmt, int index,
                              sqlite3_int64 value);
// The prototype of each function the linker's --wrap calls instead.
decltype(__real_sqlite3_prepare_v3) __wrap_sqlite3_prepare_v3;
decltype(__real_sqlite3_step) __wrap_sqlite3_step;
decltype(__real_sqlite3_bind_int64) __wrap_sqlite3_bind_int64;

int __wrap_sqlite3_prepare_v3(sqlite3 *db, const void *sql, int size,
                              unsigned int flags, sqlite3_stmt **stmt,
                              const void **tail) {
  if (dcfs::FailThisSqliteCall(db, "prepare",
                               std::string_view(static_cast<const char *>(sql),
                                                static_cast<size_t>(size)))) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "sqlite3_prepare_v3"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    *stmt = nullptr;
    return SQLITE_IOERR_READ;
  }
  return __real_sqlite3_prepare_v3(db, sql, size, flags, stmt, tail);
}

int __wrap_sqlite3_step(sqlite3_stmt *stmt) {
  if (dcfs::FailThisSqliteCall(sqlite3_db_handle(stmt), "step",
                               dcfs::TextOf(stmt))) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "sqlite3_step"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    return SQLITE_IOERR_READ;
  }
  return __real_sqlite3_step(stmt);
}

int __wrap_sqlite3_bind_int64(sqlite3_stmt *stmt, int index,
                              sqlite3_int64 value) {
  if (dcfs::FailThisSqliteCall(sqlite3_db_handle(stmt),
                               absl::StrCat("bind ", index),
                               dcfs::TextOf(stmt))) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "sqlite3_bind_int64"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    return SQLITE_IOERR_READ;
  }
  return __real_sqlite3_bind_int64(stmt, index, value);
}

ssize_t __real_getxattr(const char *path, const char *name, void *value,
                        size_t size);
ssize_t __real_listxattr(const char *path, char *list, size_t size);
decltype(__real_getxattr) __wrap_getxattr;
decltype(__real_listxattr) __wrap_listxattr;

ssize_t __wrap_getxattr(const char *path, const char *name, void *value,
                        size_t size) {
  dcfs::FaultState &st = dcfs::GetFaultState();
  ssize_t rc = __real_getxattr(path, name, value, size);
  if (path != nullptr && name != nullptr && st.getxattr_path == path &&
      st.getxattr_name == name) {
    ++st.getxattr_calls;
  }
  // Only the size-query shape triggers the fault, and only once.
  if (!st.grown && value == nullptr && size == 0 && path != nullptr &&
      st.getxattr_path == path && name != nullptr && st.getxattr_name == name) {
    st.grown = true;
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "getxattr"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    EXPECT_THAT(
        dcfs::BackingSetxattr(path, name, dcfs::BlobOf(st.grow_value), 0),
        ::absl_testing::IsOk())
        << "test setup: setxattr to grow " << name;
  }
  return rc;
}

ssize_t __wrap_listxattr(const char *path, char *list, size_t size) {
  dcfs::FaultState &st = dcfs::GetFaultState();
  ssize_t rc = __real_listxattr(path, list, size);
  if (path != nullptr && st.listxattr_path == path) ++st.listxattr_calls;
  if (!st.grown && list == nullptr && size == 0 && path != nullptr &&
      st.listxattr_path == path) {
    st.grown = true;
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "listxattr"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    EXPECT_THAT(
        dcfs::BackingSetxattr(path, st.grow_new_name, dcfs::BlobOf("v"), 0),
        ::absl_testing::IsOk())
        << "test setup: setxattr to grow the list failed";
  }
  return rc;
}

ssize_t __real_readlinkat(int dirfd, const char *pathname, char *buf,
                          size_t bufsize);
int __real_statx(int dirfd, const char *pathname, int flags, unsigned int mask,
                 struct statx *statxbuf);
decltype(__real_readlinkat) __wrap_readlinkat;
decltype(__real_statx) __wrap_statx;

ssize_t __wrap_readlinkat(int dirfd, const char *pathname, char *buf,
                          size_t bufsize) {
  dcfs::FaultState &st = dcfs::GetFaultState();
  if (st.readlink_errno != 0 && pathname != nullptr &&
      std::string_view(pathname).empty()) {
    errno = st.readlink_errno;
    return -1;
  }
  if (dirfd == st.fake_link_fd && pathname != nullptr &&
      std::string_view(pathname).empty()) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "readlinkat"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    size_t n = std::min(bufsize, st.fake_target.size());
    std::copy_n(st.fake_target.data(), n, buf);
    return static_cast<ssize_t>(n);
  }
  return __real_readlinkat(dirfd, pathname, buf, bufsize);
}

int __wrap_statx(int dirfd, const char *pathname, int flags, unsigned int mask,
                 struct statx *statxbuf) {
  dcfs::FaultState &st = dcfs::GetFaultState();
  if ((mask & STATX_MNT_ID_UNIQUE) != 0 &&
      st.statx_unique_mount_id_errno != 0) {
    errno = st.statx_unique_mount_id_errno;
    return -1;
  }
  int rc = __real_statx(dirfd, pathname, flags, mask, statxbuf);
  if (rc == 0 && st.statx_no_unique_mount_id) {
    statxbuf->stx_mask &= ~STATX_MNT_ID_UNIQUE;
    statxbuf->stx_mnt_id = 0;
  }
  if (rc == 0 && (st.btime_fault != dcfs::BtimeFault::kNone ||
                  st.fake_statx_size.has_value())) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "statx"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
  }
  if (rc == 0) {
    // The birth time fault (see BtimeFault): what the kernel reports for it.
    switch (st.btime_fault) {
      case dcfs::BtimeFault::kPoison:
        statxbuf->stx_mask &= ~STATX_BTIME;
        statxbuf->stx_btime = {.tv_sec = dcfs::kDummyBtimeSeconds,
                               .tv_nsec = dcfs::kDummyBtimeNanoseconds,
                               .__reserved = 0};
        break;
      case dcfs::BtimeFault::kOmit:
        statxbuf->stx_mask &= ~STATX_BTIME;
        statxbuf->stx_btime = {.tv_sec = 0, .tv_nsec = 0, .__reserved = 0};
        break;
      case dcfs::BtimeFault::kKnownZero:
        statxbuf->stx_mask |= STATX_BTIME;
        statxbuf->stx_btime = {.tv_sec = 0, .tv_nsec = 0, .__reserved = 0};
        break;
      case dcfs::BtimeFault::kNone:
        break;
    }
  }
  if (rc == 0 && st.fake_statx_size.has_value() && dirfd == st.fake_link_fd &&
      pathname != nullptr && std::string_view(pathname).empty()) {
    statxbuf->stx_size = *st.fake_statx_size;
  }
  return rc;
}

int __real_fcntl64(int fd, int cmd, ...);
decltype(__real_fcntl64) __wrap_fcntl64;

// Every fcntl(2) of the program, SQLite's included: each command's argument,
// if it has one, is an int or a pointer, passed on as it came.
int __wrap_fcntl64(int fd, int cmd, ...) {
  va_list args;
  va_start(args, cmd);
  void *arg = va_arg(args, void *);
  va_end(args);
  dcfs::FaultState &st = dcfs::GetFaultState();
  if (cmd == F_SETLEASE) ++st.setlease_calls;
  int fails_with = 0;
  if (cmd == F_SETSIG) fails_with = st.setsig_errno;
  if (cmd == F_SETLEASE) fails_with = st.setlease_errno;
  if (fails_with != 0) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "fcntl64"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    errno = fails_with;
    return -1;
  }
  return __real_fcntl64(fd, cmd, arg);
}

int __real_getgroups(int size, gid_t *list);
decltype(__real_getgroups) __wrap_getgroups;

int __wrap_getgroups(int size, gid_t *list) {
  dcfs::FaultState &st = dcfs::GetFaultState();
  ++st.getgroups_calls;
  if (st.getgroups_list_grew && st.getgroups_calls == 2) {
    st.getgroups_list_grew = false;
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "getgroups"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    errno = EINVAL;
    return -1;
  }
  return __real_getgroups(size, list);
}

int __real_capget(cap_user_header_t header, cap_user_data_t data);
decltype(__real_capget) __wrap_capget;

int __wrap_capget(cap_user_header_t header, cap_user_data_t data) {
  dcfs::FaultState &st = dcfs::GetFaultState();
  ++st.capget_calls;
  if (st.capget_calls_before_errno > 0) {
    --st.capget_calls_before_errno;
    return __real_capget(header, data);
  }
  if (int err = st.capget_errno; err != 0) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "capget"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    errno = err;
    return -1;
  }
  return __real_capget(header, data);
}

int __real_capset(cap_user_header_t header, cap_user_data_t data);
decltype(__real_capset) __wrap_capset;

int __wrap_capset(cap_user_header_t header, cap_user_data_t data) {
  dcfs::FaultState &st = dcfs::GetFaultState();
  // Records every call (the test reads capset_effective): the one place
  // the wrapper acts, since only the code under test calls capset.
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit dcfs::WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "capset"){dcfs::WrapperScope::kScenario, ""};
  calls.Fired();
  // The second word holds capabilities 32 to 63 (_LINUX_CAPABILITY_VERSION_3).
  constexpr int kBitsPerWord = 32;
  auto words = dcfs::SpanOf(data, _LINUX_CAPABILITY_U32S_3);
  st.capset_effective.push_back(dcfs::CapabilitySet::FromKernel(
      words[0].effective | (uint64_t{words[1].effective} << kBitsPerWord)));
  if (st.capset_calls_before_errno > 0) {
    --st.capset_calls_before_errno;
    return __real_capset(header, data);
  }
  if (int err = st.capset_errno; err != 0) {
    errno = err;
    return -1;
  }
  return __real_capset(header, data);
}

}  // extern "C"

namespace dcfs {

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names, so
// they must be external
absl::StatusOr<struct stat> RealFstat(const FileDescriptor &) asm(
    "__real__ZN4dcfs12BackingFstatERKNS_14FileDescriptorE");
absl::StatusOr<struct stat> WrapFstat(const FileDescriptor &fd) asm(
    "__wrap__ZN4dcfs12BackingFstatERKNS_14FileDescriptorE");
absl::StatusOr<struct stat> WrapFstat(const FileDescriptor &fd) {
  if (int error = GetFaultState().fstat_errno; error != 0) {
    [[gnu::section("dcfs_wrappers"), gnu::used]] static constinit WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "_ZN4dcfs12BackingFstatERKNS_14FileDescriptorE"){
            WrapperScope::kScenario, ""};
    calls.Fired();
    return ErrnoToStatus(error, "fstat (failed by the test)");
  }
  return RealFstat(fd);
}
// NOLINTEND(misc-use-internal-linkage)

namespace {

// SetAttrFd's callers here have no user namespace of their own.
CapabilitySet NoNamespace(uid_t /*uid*/, gid_t /*gid*/) { return {}; }

class BackingFaultTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const char *tmpdir = std::getenv("TEST_TMPDIR");
    ASSERT_NE(tmpdir, nullptr);
    ASSERT_OK_AND_ASSIGN(
        tmpdir_fd_, BackingOpenat(DirFd::Cwd(), tmpdir, O_PATH | O_DIRECTORY));
    ASSERT_OK_AND_ASSIGN(file_fd_, BackingOpenat(tmpdir_fd_, "test_file",
                                                 O_CREAT | O_RDWR, 0600));
  }

  void TearDown() override { GetFaultState() = FaultState(); }

  std::string ProcPath() const { return ProcFdPath(file_fd_); }

  absl::Status SetXattr(std::string_view name, std::string_view value) {
    return BackingFsetxattr(file_fd_, name, BlobOf(value), 0);
  }

  FileDescriptor tmpdir_fd_;
  FileDescriptor file_fd_;
};

// getxattr(2): a value that grew between the size query and the read is
// ERANGE, and the program asks again; dcfs does not ask again for it. The
// backing alone answers ERANGE to the same two calls, and a client's two
// requests through dcfs's function make exactly those two.
// __wrap_getxattr (above) grows the value for real in that window, so the
// read gets a genuine ERANGE from the kernel -- no timing dependency at all.
TEST_F(BackingFaultTest, AValueThatGrewAfterItsSizingIsErangeOnce) {
  const std::string grown_value(256, 'y');
  if (absl::Status set = SetXattr("user.dcfs_native", "x"); !set.ok()) {
    GTEST_SKIP() << "user xattrs unsupported here: " << set;
  }
  ASSERT_THAT(SetXattr("user.dcfs_erange", "x"), IsOk());
  FaultState &st = GetFaultState();
  st.getxattr_path = ProcPath();
  st.getxattr_name = "user.dcfs_native";
  st.grow_value = grown_value;
  absl::StatusOr<size_t> size =
      BackingGetxattr(ProcPath(), "user.dcfs_native", nullptr, 0);
  ASSERT_THAT(size, IsOkAndHolds(1u));
  char buf[1];
  absl::StatusOr<size_t> read =
      BackingGetxattr(ProcPath(), "user.dcfs_native", buf, *size);
  EXPECT_EQ(StatusToErrno(read.status()), ERANGE) << read.status();

  st = FaultState();
  st.getxattr_path = ProcPath();
  st.getxattr_name = "user.dcfs_erange";
  st.grow_value = grown_value;
  ASSERT_THAT(ReadXattrFdSized(file_fd_, "user.dcfs_erange", 0),
              IsOkAndHolds(Optional(Field(&XattrBytes::length, 1u))));
  auto value = ReadXattrFdSized(file_fd_, "user.dcfs_erange", 1);
  EXPECT_EQ(StatusToErrno(value.status()), ERANGE) << value.status();
  EXPECT_EQ(st.getxattr_calls, 2) << "one sizing and one read";
}

// As AValueThatGrewAfterItsSizingIsErangeOnce, for the list: a new xattr
// appears between the size query and the read.
TEST_F(BackingFaultTest, AListThatGrewAfterItsSizingIsErangeOnce) {
  if (absl::Status set = SetXattr("user.dcfs_list_a", "v"); !set.ok()) {
    GTEST_SKIP() << "user xattrs unsupported here: " << set;
  }
  FaultState &st = GetFaultState();
  st.listxattr_path = ProcPath();
  st.grow_new_name = "user.dcfs_list_b";
  absl::StatusOr<size_t> size = BackingListxattr(ProcPath(), nullptr, 0);
  ASSERT_THAT(size, IsOk());
  absl::FixedArray<char> buf(*size);
  absl::StatusOr<size_t> read =
      BackingListxattr(ProcPath(), buf.data(), buf.size());
  EXPECT_EQ(StatusToErrno(read.status()), ERANGE) << read.status();

  st = FaultState();
  st.listxattr_path = ProcPath();
  st.grow_new_name = "user.dcfs_list_c";
  ASSERT_THAT(ListXattrsFdSized(file_fd_, 0), IsOk());
  auto names = ListXattrsFdSized(file_fd_, *size);
  EXPECT_EQ(StatusToErrno(names.status()), ERANGE) << names.status();
  EXPECT_EQ(st.listxattr_calls, 2) << "one sizing and one read";
}

// getgroups(2): EINVAL when the list has grown past the buffer. A thread's
// own list cannot change under it, so this only happens to a fake; it is
// reported, not asked about again.
TEST_F(BackingFaultTest, AGroupListThatGrewAfterItsCountIsEinvalOnce) {
  FaultState &st = GetFaultState();
  st.getgroups_list_grew = true;
  absl::StatusOr<std::vector<gid_t>> groups = GetGroups();
  EXPECT_EQ(StatusToErrno(groups.status()), EINVAL) << groups.status();
  EXPECT_EQ(st.getgroups_calls, 2) << "one count and one read";
}

// A symlink target longer than the old PATH_MAX*4 read cap is read whole,
// sized from the size the filesystem reports. Real filesystems hold such a
// target only where FUSE's folios are large; statx and readlinkat are faked.
TEST_F(BackingFaultTest, ASymlinkTargetLongerThanTheOldCapIsReadWhole) {
  std::string target;
  for (size_t i = 0; i < 20000; ++i) {
    target += static_cast<char>('a' + (i % 26));
  }
  ASSERT_THAT(BackingSymlinkat("x", tmpdir_fd_, "long_link"), IsOk());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor link,
      BackingOpenat(tmpdir_fd_, "long_link", O_PATH | O_NOFOLLOW));
  FaultState &st = GetFaultState();
  st.fake_link_fd = DescriptorNumber(link);
  st.fake_target = target;
  st.fake_statx_size = target.size();

  EXPECT_THAT(ReadSymlinkFd(link), IsOkAndHolds(target));
}

// readlinkat(2) filling the buffer sized from the symlink's size plus one
// means the target is not the one that size described: ERANGE, as for an
// xattr that grew between the size query and the read.
TEST_F(BackingFaultTest, ASymlinkTargetThatFillsTheBufferIsReportedChanged) {
  ASSERT_THAT(BackingSymlinkat("abc", tmpdir_fd_, "full_link"), IsOk());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor link,
      BackingOpenat(tmpdir_fd_, "full_link", O_PATH | O_NOFOLLOW));
  FaultState &st = GetFaultState();
  st.fake_link_fd = DescriptorNumber(link);
  st.fake_target = "abcdefgh";

  absl::StatusOr<std::string> target = ReadSymlinkFd(link);
  EXPECT_EQ(StatusToErrno(target.status()), ERANGE) << target.status();
}

// A link that reports size 0 is read into a PATH_MAX buffer; a target that
// fills it is reported as not fitting, not as longer than "0 bytes".
TEST_F(BackingFaultTest, ASizeZeroLinkThatFillsTheBufferSaysItDoesNotFit) {
  ASSERT_THAT(BackingSymlinkat("x", tmpdir_fd_, "zero_link"), IsOk());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor link,
      BackingOpenat(tmpdir_fd_, "zero_link", O_PATH | O_NOFOLLOW));
  FaultState &st = GetFaultState();
  st.fake_link_fd = DescriptorNumber(link);
  st.fake_target = std::string(PATH_MAX, 'a');
  st.fake_statx_size = 0;

  absl::StatusOr<std::string> target = ReadSymlinkFd(link);
  EXPECT_EQ(StatusToErrno(target.status()), ERANGE) << target.status();
  EXPECT_THAT(target.status(),
              StatusIs(::testing::_,
                       ::testing::AllOf(
                           ::testing::HasSubstr("PATH_MAX"),
                           ::testing::Not(::testing::HasSubstr("0 bytes")))));
}

// An unappended write to an append-only file lands as an append when its
// offset is the end of the file (WriteAt), and is refused at any other. Where
// the size cannot be read nothing says which it is: the write is not made,
// and the caller gets the failure of that read, not an EPERM that may be
// untrue.
TEST_F(BackingFaultTest, AnUnappendedWriteWhoseSizeCannotBeReadFailsAsTheRead) {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor appending,
      BackingOpenat(tmpdir_fd_, "test_file", O_WRONLY | O_APPEND));
  Credentials caller{.uid = 0, .gid = 0, .groups = {}, .capabilities = {}};
  constexpr std::string_view kText = "xy";
  int flags = 0;
  ASSERT_THAT(BackingIoctl<FS_IOC_GETFLAGS>(file_fd_, &flags), IsOk());
  int append_only = flags | FS_APPEND_FL;
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(file_fd_, &append_only), IsOk());

  GetFaultState().fstat_errno = EIO;
  absl::StatusOr<size_t> refused =
      WriteFile(caller, appending, kText, 0, FileIo::kBuffered);
  GetFaultState().fstat_errno = 0;
  EXPECT_EQ(StatusToErrno(refused.status()), EIO);
  absl::StatusOr<struct stat> after_refusal = BackingFstat(file_fd_);
  // The control: the same write, its size readable, is the append it is.
  absl::StatusOr<size_t> appended =
      WriteFile(caller, appending, kText, 0, FileIo::kBuffered);
  absl::StatusOr<struct stat> after_append = BackingFstat(file_fd_);

  // The file is the fixture's, shared by the tests: left as it was found.
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(file_fd_, &flags), IsOk());
  ASSERT_THAT(BackingFtruncate(file_fd_, 0), IsOk());
  ASSERT_THAT(after_refusal, IsOk());
  EXPECT_EQ(after_refusal->st_size, 0);
  EXPECT_THAT(appended, IsOkAndHolds(kText.size()));
  ASSERT_THAT(after_append, IsOk());
  EXPECT_EQ(after_append->st_size, static_cast<off_t>(kText.size()));
}

// A backing call that keeps CAP_FSETID reads the thread's capabilities
// first; where capget(2) fails, the call fails with its errno and makes no
// backing syscall.
TEST_F(BackingFaultTest, AFallocateFailsWhereCapgetFails) {
  GetFaultState().capget_errno = EACCES;
  absl::Status fallocated = FallocateFd(
      Credentials{.uid = 1000, .gid = 1000, .groups = {}, .capabilities = {}},
      file_fd_, 0, 0, 4096);
  GetFaultState().capget_errno = 0;
  EXPECT_EQ(StatusToErrno(fallocated), EACCES) << fallocated;
  ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstat(file_fd_));
  EXPECT_EQ(st.st_size, 0);
}

// The startup check reads the same capabilities: where capget(2) fails, it
// fails with capget's errno, not with a verdict on any capability.
TEST_F(BackingFaultTest, TheCapabilityCheckFailsWhereCapgetFails) {
  EXPECT_THAT(RequireFullPrivileges("dcfs"), IsOk());
  GetFaultState().capget_errno = EACCES;
  absl::Status checked = RequireFullPrivileges("dcfs");
  GetFaultState().capget_errno = 0;
  EXPECT_EQ(StatusToErrno(checked), EACCES) << checked;
}

// A root whose effective set lacks a capability its permitted set holds (a
// process whose real uid alone is 0 gets no effective set at an exec:
// security/commoncap.c:handle_privileged_root (Linux v6.18.68)) is not a
// fully privileged one: the check names the capability and the set, and
// passes again once the effective set is whole. The thread's own sets, put
// back by the test.
TEST_F(BackingFaultTest, TheCapabilityCheckNamesOneMissingFromTheEffectiveSet) {
  ASSERT_OK_AND_ASSIGN(syscalls::CapabilitySets whole, syscalls::capget());
  ASSERT_THAT(
      syscalls::capset({.effective = Without(whole.effective, CAP_SYS_PTRACE),
                        .permitted = whole.permitted,
                        .inheritable = whole.inheritable}),
      IsOk());
  absl::Status checked = RequireFullPrivileges("dcfs");
  ASSERT_THAT(syscalls::capset(whole), IsOk());
  EXPECT_THAT(checked,
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("dcfs lacks CAP_SYS_PTRACE (effective)")));
  EXPECT_THAT(RequireFullPrivileges("dcfs"), IsOk());
}

// A chown by a caller other than root that lacks CAP_FSETID
// (Credentials::cap_fsetid_wrt_inode false) still reads the thread's
// capabilities, to take out of the effective set those the caller lacks:
// where capget(2) fails, the chown fails with its errno and the process
// goes on (fail closed: the call is not made with a capability the caller may
// lack).
TEST_F(BackingFaultTest, ANonRootChownWithoutCapFsetidFailsWhereCapgetFails) {
  // chosen: any id but 0.
  constexpr uid_t kNonRoot = 1000;
  GetFaultState().capget_errno = EACCES;
  absl::Status chowned = SetAttrFd(
      Credentials{
          .uid = kNonRoot, .gid = kNonRoot, .groups = {}, .capabilities = {}},
      file_fd_,
      /*update=*/{}, NoNamespace);
  GetFaultState().capget_errno = 0;
  EXPECT_EQ(StatusToErrno(chowned), EACCES) << chowned;
}

// The object's owner and mode are read first: nothing is set without them.
TEST_F(BackingFaultTest, ASetattrOfNoDescriptorIsAnError) {
  EXPECT_EQ(
      StatusToErrno(SetAttrFd(
          Credentials{.uid = 0, .gid = 0, .groups = {}, .capabilities = {}},
          FileDescriptor(), /*update=*/{}, NoNamespace)),
      EBADF);
}

// A chown by a caller other than root that holds CAP_FSETID raises it after
// the switch of its fsuid took it away, which reads the capabilities first:
// where capget(2) fails, the chown fails with its errno.
TEST_F(BackingFaultTest, ANonRootChownWithCapFsetidFailsWhereCapgetFails) {
  // chosen: any id but 0.
  constexpr uid_t kNonRoot = 1000;
  GetFaultState().capget_errno = EACCES;
  absl::Status chowned = SetAttrFd(Credentials{.uid = kNonRoot,
                                               .gid = kNonRoot,
                                               .groups = {},
                                               .cap_fsetid_wrt_inode = true,
                                               .capabilities = {}},
                                   file_fd_, /*update=*/{}, NoNamespace);
  GetFaultState().capget_errno = 0;
  EXPECT_EQ(StatusToErrno(chowned), EACCES) << chowned;
}

// The group a MakeSetgidOutsideRootsGroups file has: not root's, which the
// callers below run as with no supplementary group. chosen: any gid but 0.
constexpr gid_t kOtherGroup = 2000;

// The permission bits of a MakeSetgidOutsideRootsGroups file besides
// setgid: read and write for all, no execute (group execute would clear
// setgid on any chown). chosen: 0666.
constexpr mode_t kReadWriteForAll =
    S_IRUSR | S_IWUSR | S_IRGRP | S_IWGRP | S_IROTH | S_IWOTH;

// The fixture's file as setgid without group execute, of group kOtherGroup:
// a chown by root without CAP_FSETID clears setgid from it
// (fs/attr.c:setattr_should_drop_sgid (Linux v7.3-rc7)).
absl::Status MakeSetgidOutsideRootsGroups(const FileDescriptor &fd) {
  RETURN_IF_ERROR(BackingFchownat(fd, "", 0, kOtherGroup, AT_EMPTY_PATH));
  return BackingFchmod(fd, S_ISGID | kReadWriteForAll);
}

// Root without CAP_FSETID chowns with the capability out of the effective
// set, which it reads first: where capget(2) fails, the chown fails with its
// errno, makes no backing syscall, and the process goes on.
TEST_F(BackingFaultTest, ARootChownWithoutCapFsetidFailsWhereCapgetFails) {
  ASSERT_THAT(MakeSetgidOutsideRootsGroups(file_fd_), IsOk());
  GetFaultState().capget_errno = EACCES;
  absl::Status chowned = SetAttrFd(
      Credentials{.uid = 0, .gid = 0, .groups = {}, .capabilities = {}},
      file_fd_,
      /*update=*/{}, NoNamespace);
  GetFaultState().capget_errno = 0;
  EXPECT_EQ(StatusToErrno(chowned), EACCES) << chowned;
  ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstat(file_fd_));
  EXPECT_EQ(st.st_mode & ALLPERMS, S_ISGID | kReadWriteForAll);
}

// Root without CAP_FSETID chowns with the capability out of the effective
// set and puts it back afterwards from the sets it read before the chown:
// one capget(2), one capset that lowers it, one that raises it, and nothing
// else between the chown and that raise (a failure after the chown runs as
// the wrong credentials until the process exits). The thread holds it again.
TEST_F(BackingFaultTest, ARootChownRaisesCapFsetidFromTheSetsReadBefore) {
  ASSERT_OK_AND_ASSIGN(syscalls::CapabilitySets before, syscalls::capget());
  ASSERT_TRUE(before.effective.Has(CAP_FSETID));
  ASSERT_THAT(MakeSetgidOutsideRootsGroups(file_fd_), IsOk());
  FaultState &st = GetFaultState();
  st.capget_calls = 0;
  EXPECT_THAT(
      SetAttrFd(
          Credentials{.uid = 0, .gid = 0, .groups = {}, .capabilities = {}},
          file_fd_,
          /*update=*/{}, NoNamespace),
      IsOk());
  EXPECT_EQ(st.capget_calls, 1);
  ASSERT_EQ(st.capset_effective.size(), 2u);
  EXPECT_EQ(st.capset_effective[0].ToKernel(),
            Without(before.effective, CAP_FSETID).ToKernel());
  EXPECT_EQ(st.capset_effective[1].ToKernel(), before.effective.ToKernel());
  ASSERT_OK_AND_ASSIGN(syscalls::CapabilitySets after, syscalls::capget());
  EXPECT_EQ(after.effective.ToKernel(), before.effective.ToKernel());
  EXPECT_EQ(after.permitted.ToKernel(), before.permitted.ToKernel());
  EXPECT_EQ(after.inheritable.ToKernel(), before.inheritable.ToKernel());
  // The chown ran without CAP_FSETID: setgid is gone.
  ASSERT_OK_AND_ASSIGN(struct stat chowned, BackingFstat(file_fd_));
  EXPECT_EQ(chowned.st_mode & ALLPERMS, kReadWriteForAll);
}

// What a child that must exit at once leaves behind, in two files of the
// test's directory, both created before the body runs (the body may lose the
// capabilities that creating them needs). The log sink holds its lines in
// memory and writes them only when flushed, so the file holds them only if
// the exit flushed the log first; the static object writes into its file
// only if the process ran its static destructors (as exit() does and
// _Exit() does not).
class WritesAtFlush final : public absl::LogSink {
 public:
  explicit WritesAtFlush(FileDescriptor file) : file_(std::move(file)) {
    absl::AddLogSink(this);
  }
  WritesAtFlush(const WritesAtFlush &) = delete;
  WritesAtFlush &operator=(const WritesAtFlush &) = delete;
  WritesAtFlush(WritesAtFlush &&) = delete;
  WritesAtFlush &operator=(WritesAtFlush &&) = delete;
  ~WritesAtFlush() override { absl::RemoveLogSink(this); }
  void Send(const absl::LogEntry &entry) override {
    lines_.append(entry.text_message());
    lines_.append("\n");
  }
  void Flush() override {
    BackingWrite(file_, lines_.data(), lines_.size()).status().IgnoreError();
  }

 private:
  FileDescriptor file_;
  std::string lines_;
};

// Where WriteAtStaticDestruction writes, in the child.
const FileDescriptor *absl_nullable g_static_destruction_marker = nullptr;

// Run by std::exit where a static object's destructor would be: it destroys
// those objects and calls the functions std::atexit was given in one reverse
// order (C++23 [support.start.term]), and std::_Exit and _exit(2) do neither.
void WriteAtStaticDestruction() {
  constexpr std::string_view kText = "static destructors ran\n";
  BackingWrite(*g_static_destruction_marker, kText.data(), kText.size())
      .status()
      .IgnoreError();
}

// The exit statuses of the child `ExpectsAnExitAtOnce` runs when its body
// returns (the failed restore must never let it), and when its two files
// cannot be made.
constexpr int kBodyReturned = 42;
constexpr int kNoFiles = 43;

// The most `ContentsOf` reads: more than the log line and marker hold.
constexpr size_t kMostRead = 4096;

// Sets `text` to the whole of `name` in `dir`, which exists.
void ContentsOf(const FileDescriptor &dir, std::string_view name,
                std::string &text) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor file, BackingOpenat(dir, name, O_RDONLY));
  text.assign(kMostRead, '\0');
  ASSERT_OK_AND_ASSIGN(size_t got, BackingRead(file, text.data(), text.size()));
  text.resize(got);
}

// A restore of root's filesystem credentials that fails ends the process at
// once (russ, 2026-12-17: "the calling thread itself is now poison because
// it's running as the wrong user, and must not touch the backing again"):
// `body`, run in a forked child, causes one. The child exits with
// kMountExitFailure, not by returning from `body`; the log line saying why has
// been flushed to its file; and no static destructor ran.
void ExpectsAnExitAtOnce(const FileDescriptor &dir,
                         absl::FunctionRef<void()> body) {
  constexpr std::string_view kLog = "exit_log";
  constexpr std::string_view kMarker = "exit_marker";
  // chosen: an ordinary private file's mode.
  constexpr mode_t kFileMode = 0600;
  ASSERT_OK_AND_ASSIGN(pid_t child, syscalls::fork());
  if (child == 0) {
    absl::StatusOr<FileDescriptor> log_file =
        BackingOpenat(dir, kLog, O_CREAT | O_WRONLY | O_TRUNC, kFileMode);
    absl::StatusOr<FileDescriptor> marker_file =
        BackingOpenat(dir, kMarker, O_CREAT | O_WRONLY | O_TRUNC, kFileMode);
    if (!log_file.ok() || !marker_file.ok()) syscalls::_exit(kNoFiles);
    WritesAtFlush log(*std::move(log_file));
    g_static_destruction_marker = &*marker_file;
    if (std::atexit(WriteAtStaticDestruction) != 0) syscalls::_exit(kNoFiles);
    body();
    syscalls::_exit(kBodyReturned);
  }
  int wait_status = -1;
  ASSERT_THAT(syscalls::waitpid(child, &wait_status, 0), IsOkAndHolds(child));
  ASSERT_TRUE(WIFEXITED(wait_status)) << wait_status;
  EXPECT_EQ(WEXITSTATUS(wait_status), kMountExitFailure);
  std::string logged;
  ContentsOf(dir, kLog, logged);
  EXPECT_THAT(logged,
              HasSubstr("cannot restore root's filesystem credentials"));
  std::string marked;
  ContentsOf(dir, kMarker, marked);
  EXPECT_EQ(marked, "") << "static destructors ran";
  BackingUnlinkat(dir, kLog, 0).IgnoreError();
  BackingUnlinkat(dir, kMarker, 0).IgnoreError();
}

// After that chown, CAP_FSETID goes back into the effective set; where it
// cannot (the raise's capset(2) fails, after the lowering's succeeded), the
// thread would go on as root without it: the process exits at once.
TEST_F(BackingFaultTest, ARootChownThatCannotRaiseCapFsetidAgainExits) {
  ASSERT_THAT(MakeSetgidOutsideRootsGroups(file_fd_), IsOk());
  ExpectsAnExitAtOnce(tmpdir_fd_, [&] {
    GetFaultState().capset_errno = EPERM;
    // The lowering's capset.
    GetFaultState().capset_calls_before_errno = 1;
    SetAttrFd(Credentials{.uid = 0, .gid = 0, .groups = {}, .capabilities = {}},
              file_fd_,
              /*update=*/{}, NoNamespace)
        .IgnoreError();
  });
}

// The thread's effective set holds CAP_SYS_RESOURCE and CAP_SYS_ADMIN, as
// the daemon's does (it runs as root): the precondition of the tests below.
absl::Status HoldsRootsCapabilities() {
  ASSIGN_OR_RETURN(syscalls::CapabilitySets sets, syscalls::capget());
  if (!sets.effective.Has(CAP_SYS_RESOURCE) ||
      !sets.effective.Has(CAP_SYS_ADMIN)) {
    return FailedPreconditionErrorBuilder()
           << "the test runs without CAP_SYS_RESOURCE or CAP_SYS_ADMIN";
  }
  return absl::OkStatus();
}

// chosen: any id but 0.
constexpr uid_t kNonRootCaller = 1000;

// A backing call for a caller other than root runs with the caller's own
// capabilities alone: one without any goes without CAP_SYS_RESOURCE (ext4's
// reserve and quota hard limits ask for it), CAP_SYS_ADMIN or CAP_SETUID, but
// keeps CAP_SETFCAP (the kernel's own killpriv REMOVEXATTR comes as the
// caller); the thread has them all again afterwards, which the switch back to
// fsuid 0 would not do (security/commoncap.c:cap_task_fix_setuid (Linux
// v7.3-rc7)). For a chown(path, -1, -1) (AsCaller) and a fallocate
// (AsCallerKeepingCapFsetid, whose CAP_FSETID goes into the same capset(2)):
// one capget(2), one capset that lowers them, one that puts them back: the
// cost docs/design.md ("Caller credentials") states.
TEST_F(BackingFaultTest, ACallerCallsWithItsOwnCapabilitiesAlone) {
  ASSERT_THAT(HoldsRootsCapabilities(), IsOk());
  Credentials caller{.uid = kNonRootCaller,
                     .gid = kNonRootCaller,
                     .groups = {},
                     .capabilities = {}};
  FaultState &st = GetFaultState();
  for (bool fallocate : {false, true}) {
    SCOPED_TRACE(fallocate ? "fallocate" : "chown");
    st.capset_effective.clear();
    st.capget_calls = 0;
    EXPECT_THAT(fallocate
                    ? FallocateFd(caller, file_fd_, 0, 0, 1)
                    : SetAttrFd(caller, file_fd_, /*update=*/{}, NoNamespace),
                IsOk());
    EXPECT_EQ(st.capget_calls, 1);
    ASSERT_EQ(st.capset_effective.size(), 2u);
    CapabilitySet want;
    want.Add(CAP_SETFCAP);
    if (fallocate) want.Add(CAP_FSETID);
    EXPECT_EQ(st.capset_effective[0].ToKernel(), want.ToKernel());
    EXPECT_TRUE(st.capset_effective[1].Has(CAP_SYS_RESOURCE));
    EXPECT_TRUE(st.capset_effective[1].Has(CAP_SYS_ADMIN));
    EXPECT_THAT(HoldsRootsCapabilities(), IsOk());
  }
}

// A caller other than root that holds CAP_SYS_RESOURCE (as /proc vouched
// for it: Credentials::capabilities) keeps it over the call, and still goes
// without the daemon's CAP_SYS_ADMIN, which it lacks.
TEST_F(BackingFaultTest, ACallerHoldingCapSysResourceKeepsIt) {
  ASSERT_THAT(HoldsRootsCapabilities(), IsOk());
  Credentials caller{.uid = kNonRootCaller,
                     .gid = kNonRootCaller,
                     .groups = {},
                     .capabilities = {}};
  caller.capabilities.Add(CAP_SYS_RESOURCE);
  EXPECT_THAT(SetAttrFd(caller, file_fd_, /*update=*/{}, NoNamespace), IsOk());
  const std::vector<CapabilitySet> &sets = GetFaultState().capset_effective;
  ASSERT_EQ(sets.size(), 2u);
  EXPECT_TRUE(sets[0].Has(CAP_SYS_RESOURCE));
  EXPECT_FALSE(sets[0].Has(CAP_SYS_ADMIN));
  EXPECT_THAT(HoldsRootsCapabilities(), IsOk());
}

// A forwarded ioctl as a caller other than root (DirCacheFS::Ioctl's sets)
// goes with the caller's capabilities alone, as the calls above: ext4's
// journal-data flag asks for CAP_SYS_RESOURCE, xfs's FS_IOC_FSSETXATTR for
// CAP_FSETID. The fixture's file system may lack the flags (ENOTTY): the
// sets are lowered and put back either way.
TEST_F(BackingFaultTest, AnIoctlAsACallerGoesWithItsOwnCapabilitiesAlone) {
  ASSERT_THAT(HoldsRootsCapabilities(), IsOk());
  absl::StatusOr<std::string> flags =
      IoctlFd(Credentials{.uid = kNonRootCaller,
                          .gid = kNonRootCaller,
                          .groups = {},
                          .capabilities = {}},
              file_fd_, FS_IOC_GETFLAGS, "", sizeof(int));
  EXPECT_TRUE(flags.ok() || StatusToErrno(flags.status()) == ENOTTY)
      << flags.status();
  const std::vector<CapabilitySet> &sets = GetFaultState().capset_effective;
  ASSERT_EQ(sets.size(), 2u);
  CapabilitySet want;
  want.Add(CAP_SETFCAP);
  EXPECT_EQ(sets[0].ToKernel(), want.ToKernel());
  EXPECT_THAT(HoldsRootsCapabilities(), IsOk());
}

// The stop's question of a written file asks for no lease whose break would
// send SIGIO, which ends the daemon: without the signal in its place it
// fails.
TEST_F(BackingFaultTest, NoLeaseWithoutItsSignal) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor path,
                       BackingOpenat(DirFd::Cwd(), ProcPath(), O_PATH));
  ASSERT_THAT(file_fd_.Close(), IsOk());
  EXPECT_THAT(NoOpenFileLeft(path), IsOkAndHolds(true));
  EXPECT_EQ(GetFaultState().setlease_calls, 1);
  GetFaultState().setsig_errno = ENOMEM;
  EXPECT_EQ(StatusToErrno(NoOpenFileLeft(path).status()), ENOMEM);
  EXPECT_EQ(GetFaultState().setlease_calls, 1);
}

// The refusal of a lease that says EAGAIN is of a file that is open; any other
// says nothing of it (ENOMEM: fs/locks.c:lease_alloc, Linux v6.18).
// Read, not pinned: ENOMEM takes a kernel that has no memory left, and no test
// can make that for this one allocation.
TEST_F(BackingFaultTest, ALeaseThatFailsIsNoAnswer) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor path,
                       BackingOpenat(DirFd::Cwd(), ProcPath(), O_PATH));
  ASSERT_THAT(file_fd_.Close(), IsOk());
  GetFaultState().setlease_errno = ENOMEM;
  EXPECT_EQ(StatusToErrno(NoOpenFileLeft(path).status()), ENOMEM);
  GetFaultState().setlease_errno = EAGAIN;
  EXPECT_THAT(NoOpenFileLeft(path), IsOkAndHolds(false));
}

// Root keeps every capability, as natively, and its call reads and sets no
// capability: a setxattr (AsCaller) makes no capset(2), even where
// capget(2) would fail.
TEST_F(BackingFaultTest, ARootCallerKeepsItsCapabilities) {
  if (absl::Status set = SetXattr("user.probe", "v"); !set.ok()) {
    GTEST_SKIP() << "user xattrs unsupported here: " << set;
  }
  ASSERT_THAT(HoldsRootsCapabilities(), IsOk());
  GetFaultState().capget_errno = EACCES;
  absl::Status set = SetXattrFd(
      Credentials{.uid = 0, .gid = 0, .groups = {}, .capabilities = {}},
      file_fd_, "user.k", "v", 0);
  GetFaultState().capget_errno = 0;
  EXPECT_THAT(set, IsOk());
  EXPECT_THAT(GetFaultState().capset_effective, ::testing::IsEmpty());
}

// The one capability a backing call keeps for a caller that lacks it:
// CAP_SETFCAP. The kernel removes security.capability on a write or chown by
// anyone (setattr_prepare's security_inode_killpriv, fs/attr.c (Linux
// v7.3-rc7)); natively it does so itself, with no check, but through FUSE it
// sends the removal as a REMOVEXATTR of the request's caller, and the backing
// removexattr asks for CAP_SETFCAP (security/commoncap.c:cap_inode_removexattr
// (Linux v7.3-rc7)). Without it a non-root caller's write of a file with a
// file capability would fail. A caller's own removexattr of it never reaches
// dcfs without CAP_SETFCAP: the kernel checks the caller's on the FUSE side.
TEST_F(BackingFaultTest,
       ACallerWithoutCapSetfcapCanHaveAFileCapabilityRemoved) {
  ASSERT_THAT(HoldsRootsCapabilities(), IsOk());
  vfs_cap_data capability{};
  capability.magic_etc = VFS_CAP_REVISION_2;
  capability.data[0].permitted = 1U << CAP_NET_RAW;
  ASSERT_THAT(
      BackingFsetxattr(file_fd_, "security.capability",
                       SpanOf(reinterpret_cast<const uint8_t *>(&capability),
                              sizeof(capability)),
                       0),
      IsOk());
  EXPECT_THAT(RemoveXattrFd(Credentials{.uid = kNonRootCaller,
                                        .gid = kNonRootCaller,
                                        .groups = {},
                                        .capabilities = {}},
                            file_fd_, "security.capability"),
              IsOk());
  EXPECT_FALSE(GetFaultState().capset_effective.empty());
  EXPECT_TRUE(GetFaultState().capset_effective.front().Has(CAP_SETFCAP));
  char buf[sizeof(capability)];
  EXPECT_EQ(StatusToErrno(BackingGetxattr(ProcPath(), "security.capability",
                                          buf, sizeof(buf))
                              .status()),
            ENODATA);
}

// Where the capabilities taken out cannot be put back after the call (the
// restoring capset(2) fails), the thread would go on without them (no
// CAP_SYS_RESOURCE for root's later calls, no CAP_SETUID for the switch back
// to fsuid 0): the process exits at once.
TEST_F(BackingFaultTest, CapabilitiesThatCannotBePutBackExit) {
  ASSERT_THAT(HoldsRootsCapabilities(), IsOk());
  ExpectsAnExitAtOnce(tmpdir_fd_, [&] {
    FaultState &st = GetFaultState();
    st.capset_errno = EPERM;
    // The lowering.
    st.capset_calls_before_errno = 1;
    SetAttrFd(Credentials{.uid = kNonRootCaller,
                          .gid = kNonRootCaller,
                          .groups = {},
                          .capabilities = {}},
              file_fd_, /*update=*/{}, NoNamespace)
        .IgnoreError();
  });
}

// --- The birth time a statx reports (the btime design note's fault tests) ---

// The backing stack on a real directory (as backing_test.cc's BackingTest):
// a source tree of one file, the cache database, and FaultState's statx
// fault, beside the descriptor fixtures the base class SetUp opens. A test
// arms the fault it needs and clears it; TearDown resets both.
class BackingBtimeFaultTest : public BackingFaultTest {
 protected:
  void SetUp() override {
    ASSERT_NO_FATAL_FAILURE(BackingFaultTest::SetUp());
    ASSERT_OK_AND_ASSIGN(
        source_, syscalls::mkdtemp(absl::StrCat(TmpDir(), "/btime_XXXXXX")));
    WriteFile("file", "hello");

    ASSERT_OK_AND_ASSIGN(db_,
                         sqlite3::ConnectionFactory{.path = ":memory:"}.Open());
    // A real (non-O_PATH) fd, as backing_test.cc's fixture: InitRoot
    // registers it as the source filesystem's mount fd, which
    // FileHandle::Open opens handles through (dcfs/file_handle.cc).
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor owned,
        BackingOpenat(DirFd::Cwd(), source_, O_RDONLY | O_DIRECTORY));
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor no_atime,
        BackingOpenat(DirFd::Cwd(), source_, O_RDONLY | O_DIRECTORY));
    mounts_.SetNoAtime(std::move(no_atime), /*source_is_idmapped=*/false);
    ASSERT_OK_AND_ASSIGN(RootIdentity root, ProbeRoot(ctx_, owned));
    ASSERT_THAT(Migrate(db_, root), IsOk());
    ASSERT_THAT(InitRoot(ctx_, std::move(owned)), IsOk());
  }

  void TearDown() override {
    ctx_.events = &NoProtocolEvents();
    BackingFaultTest::TearDown();
    if (!source_.empty()) RemoveAll(source_);
  }

  // TEST_TMPDIR, from the base fixture's descriptor: no getenv here (the
  // checks' findings for it are the base SetUp's, already counted).
  std::string TmpDir() const { return ProcFdPath(tmpdir_fd_); }

  std::string Path(std::string_view rel) const {
    return absl::StrCat(source_, "/", rel);
  }

  void WriteFile(std::string_view rel, std::string_view contents) {
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                         BackingOpenat(DirFd::Cwd(), Path(rel),
                                       O_WRONLY | O_CREAT | O_TRUNC, 0644));
    ASSERT_THAT(BackingWrite(fd, contents.data(), contents.size()),
                IsOkAndHolds(contents.size()));
  }

  // The inode of `name` in the root, populating the root if it is unknown.
  absl::StatusOr<InodeId> Id(std::string_view name) {
    ASSIGN_OR_RETURN(LookupResult result,
                     LookupOrPopulate(ctx_, kRootInode, name));
    if (result.kind != LookupResult::Kind::kFound) {
      return absl::NotFoundError(absl::StrCat(name, " not found"));
    }
    return result.id;
  }

  // The btime columns of the root row (id 1), through SQL: nullopt when
  // they are NULL.
  using BtimeValue = std::optional<std::pair<int64_t, int64_t>>;
  absl::StatusOr<BtimeValue> RootBtime() {
    ASSIGN_OR_RETURN(
        sqlite3::Statement * stmt,
        db_.Prepared("SELECT btime_s, btime_ns FROM inodes WHERE id = 1"));
    ASSIGN_OR_RETURN(bool has_row, stmt->Step());
    if (!has_row) {
      return absl::NotFoundError("the root row is missing");
    }
    std::optional<std::pair<int64_t, int64_t>> btime;
    if (!stmt->ColumnIsNull(0)) {
      btime = {stmt->Column<int64_t>(0), stmt->Column<int64_t>(1)};
    }
    RETURN_IF_ERROR(stmt->Reset());
    return btime;
  }

  // The identity lines of nodeid `id` written so far.
  std::vector<std::string> IdentLines(InodeId id) {
    std::vector<std::string> lines;
    absl::StatusOr<std::string> contents = ReadFileToString(path_);
    EXPECT_THAT(contents, IsOk());
    for (std::string_view line :
         absl::StrSplit(contents.value_or(""), '\n', absl::SkipEmpty())) {
      if (absl::StartsWith(line, absl::StrCat("DCFS-IDENT test ", id, " "))) {
        lines.emplace_back(line);
      }
    }
    return lines;
  }

  std::string source_;
  sqlite3::Connection db_;
  MountFds mounts_;
  // Fixed seed: generations are random, but tests should be reproducible.
  absl::BitGen bitgen_{std::seed_seq{4, 10}};
  Context ctx_{.db = db_, .mounts = mounts_, .rng = bitgen_};
  // The identity trace of IdentityResolvedTellsAnEpochZeroRowFromAnother,
  // declared before recorder_, which writes to it.
  std::string path_;
  FileDescriptor fd_;
  std::unique_ptr<TraceRecorder> recorder_;
};

// Birth-time design note T2 (C1b): a lookup whose probe statx is poisoned
// stores no birth time, so the object's row survives its next reopen. Today
// the dummy is stored over the row's birth time and the reopen answers
// ESTALE.
TEST_F(BackingBtimeFaultTest, PoisonedProbeDoesNotStaleALiveObject) {
  ASSERT_OK_AND_ASSIGN(InodeId file, Id("file"));
  ASSERT_THAT(MarkUnknown(ctx_, kRootInode, std::vector<std::string>{"file"}),
              IsOk());
  GetFaultState().btime_fault = BtimeFault::kPoison;
  ASSERT_OK_AND_ASSIGN(LookupResult looked,
                       LookupOrPopulate(ctx_, kRootInode, "file"));
  GetFaultState().btime_fault = BtimeFault::kNone;
  ASSERT_EQ(looked.kind, LookupResult::Kind::kFound);
  EXPECT_THAT(OpenNode(ctx_, file, O_PATH), IsOk());
}

// Birth-time design note T4 (C1c): a listing whose child statx is poisoned
// stores no birth time, so the child survives its reopen. Today the
// listing's upsert stores the dummy and the reopen answers ESTALE.
TEST_F(BackingBtimeFaultTest, PoisonedListingDoesNotStaleALiveObject) {
  GetFaultState().btime_fault = BtimeFault::kPoison;
  ASSERT_OK_AND_ASSIGN(LookupResult looked,
                       LookupOrPopulate(ctx_, kRootInode, "file"));
  GetFaultState().btime_fault = BtimeFault::kNone;
  ASSERT_EQ(looked.kind, LookupResult::Kind::kFound);
  EXPECT_THAT(OpenNode(ctx_, looked.id, O_PATH), IsOk());
}

// Birth-time design note T9 (C3): a probe reporting a known 0,0 (the epoch,
// R1) stores a known birth time, so the reopen of an object whose identity
// statx reports another known birth time is ESTALE. Today the stored 0
// reads as unknown and the object is served.
TEST_F(BackingBtimeFaultTest, VerifyTellsAnEpochZeroBirthTimeFromAnother) {
  // The errno by name: include-cleaner cannot tell which header the
  // kernel's ESTALE comes from, and the checks' list does not grow.
  ASSERT_OK_AND_ASSIGN(int stale, ErrorNameToErrno("ESTALE"));
  GetFaultState().btime_fault = BtimeFault::kKnownZero;
  ASSERT_OK_AND_ASSIGN(InodeId file, Id("file"));
  GetFaultState().btime_fault = BtimeFault::kNone;
  absl::StatusOr<FileDescriptor> reopened = OpenNode(ctx_, file, O_PATH);
  EXPECT_EQ(StatusToErrno(reopened.status()), stale) << reopened.status();
}

// Birth-time design note T10 (C4): a GETATTR whose attribute statx is
// poisoned stores no birth time, so the object survives its reopen. Today
// the dummy is stored and the reopen answers ESTALE.
TEST_F(BackingBtimeFaultTest, PoisonedRefreshDoesNotStaleALiveObject) {
  ASSERT_OK_AND_ASSIGN(InodeId file, Id("file"));
  GetFaultState().btime_fault = BtimeFault::kPoison;
  ASSERT_THAT(RefreshAttrs(ctx_, file, nullptr), IsOk());
  GetFaultState().btime_fault = BtimeFault::kNone;
  EXPECT_THAT(OpenNode(ctx_, file, O_PATH), IsOk());
}

// A symlink whose target cannot be read fails its lookup, as its readlink
// would; nothing of it is cached, and the next lookup reads it.
TEST_F(BackingBtimeFaultTest, ASymlinkWhoseTargetCannotBeReadFailsItsLookup) {
  ASSERT_THAT(BackingSymlinkat("file", DirFd::Cwd(), Path("link")), IsOk());
  GetFaultState().readlink_errno = EIO;
  EXPECT_EQ(StatusToErrno(Id("link").status()), EIO);
  GetFaultState().readlink_errno = 0;
  ASSERT_OK_AND_ASSIGN(InodeId link, Id("link"));
  EXPECT_THAT(CachedReadlink(ctx_, link), IsOkAndHolds("file"));
}

// The seam that observes a resolve's probe: ProtocolEvents::ResolveProbed,
// which ResolveName calls with ProbeOf's result, the NameProbe
// of the statx the probe read.
class ProbeCapture final : public ProtocolEvents {
 public:
  // The probe of the last ResolveProbed (nullopt before it).
  std::optional<NameProbe> probe;

  void ResolveProbed(Context & /*ctx*/, Ino /*parent*/,
                     std::string_view /*name*/,
                     const NameProbe &probed) override {
    probe = probed;
  }
};

// Birth-time design note T21 (C8): the probe a resolve reports carries no
// birth time the backing did not report: on a poisoned statx its btime is
// 0,0 and btime_known is false: ProbeOf must not copy the dummy.
TEST_F(BackingBtimeFaultTest, ProbeCarriesNoUnreportedBirthTime) {
  ASSERT_THAT(Id("file"), IsOk());
  ASSERT_THAT(MarkUnknown(ctx_, kRootInode, std::vector<std::string>{"file"}),
              IsOk());
  ProbeCapture capture;
  ctx_.events = &capture;
  GetFaultState().btime_fault = BtimeFault::kPoison;
  ASSERT_THAT(LookupOrPopulate(ctx_, kRootInode, "file"), IsOk());
  GetFaultState().btime_fault = BtimeFault::kNone;
  EXPECT_THAT(capture.probe,
              Optional(AllOf(Field(&NameProbe::btime_known, false),
                             Field(&NameProbe::btime_sec, 0),
                             Field(&NameProbe::btime_nsec, 0u))));
}

// Birth-time design note T27 (C9d, C9e): a refresh of the root row records
// only a reported birth time: a poisoned one is not stored, and one the
// reply omits keeps the reported value. Today the dummy, then NULL, is
// stored in the root row.
TEST_F(BackingBtimeFaultTest, RootRefreshKeepsOnlyAReportedBirthTime) {
  using BtimeValue = std::optional<std::pair<int64_t, int64_t>>;
  ASSERT_THAT(RefreshAttrs(ctx_, kRootInode, nullptr), IsOk());
  ASSERT_OK_AND_ASSIGN(BtimeValue reported, RootBtime());
  ASSERT_TRUE(reported.has_value()) << "the backing reports no birth time";
  GetFaultState().btime_fault = BtimeFault::kPoison;
  ASSERT_THAT(RefreshAttrs(ctx_, kRootInode, nullptr), IsOk());
  GetFaultState().btime_fault = BtimeFault::kNone;
  ASSERT_OK_AND_ASSIGN(BtimeValue poisoned, RootBtime());
  EXPECT_EQ(poisoned, reported);
  GetFaultState().btime_fault = BtimeFault::kOmit;
  ASSERT_THAT(RefreshAttrs(ctx_, kRootInode, nullptr), IsOk());
  GetFaultState().btime_fault = BtimeFault::kNone;
  ASSERT_OK_AND_ASSIGN(poisoned, RootBtime());
  EXPECT_EQ(poisoned, reported);
}

// Birth-time design note T28 (C8): a reopen of a row whose birth time is a
// known 0,0 (set through SQL, distinct from NULL) whose identity statx
// reports another known birth time records a resolve line whose "bt" is
// "other". Today IdentityResolved reads the 0,0 row as unknown.
TEST_F(BackingBtimeFaultTest, IdentityResolvedTellsAnEpochZeroRowFromAnother) {
  ASSERT_OK_AND_ASSIGN(InodeId file, Id("file"));
  path_ = absl::StrCat(TmpDir(), "/ident_trace");
  ASSERT_OK_AND_ASSIGN(fd_, BackingOpenat(DirFd::Cwd(), path_,
                                          O_WRONLY | O_CREAT | O_TRUNC, 0600));
  recorder_ = std::make_unique<TraceRecorder>(
      fd_, "test", /*files=*/false, /*lifetimes=*/false, /*identities=*/true);
  ctx_.events = recorder_.get();
  recorder_->BeginAll(ctx_);
  // An identity trace begins at the entry reply dcfs counts first; the
  // backing layer runs no FUSE requests, so the test steps it.
  recorder_->LifetimeChanged(ctx_, file, LifetimeStep::kLookup, 0,
                             [] { return Lifetime{.lookups = 1}; });
  // The row's birth time, a known epoch: 0,0, distinct from NULL (S4).
  ASSERT_THAT(
      db_.ExecScript(absl::StrCat(
          "UPDATE inodes SET btime_s = 0, btime_ns = 0 WHERE id = ", file)),
      IsOk());
  // The reopen is the fault-free one: the identity statx reports the
  // object's own birth time, another known value than 0,0.
  OpenNode(ctx_, file, O_PATH).IgnoreError();
  std::vector<std::string> lines = IdentLines(file);
  ASSERT_THAT(lines, Contains(HasSubstr("\"ev\":\"resolve\"")));
  EXPECT_THAT(lines, Contains(HasSubstr("\"bt\":\"other\"")));
}

// The seam that observes a reopen's identity check: ProtocolEvents::
// IdentityResolved, which OpenNode reports with its decision.
class IdentityCapture final : public ProtocolEvents {
 public:
  // The last IdentityResolved (nullopt before one).
  std::optional<IdentityCheck> check;

  void IdentityResolved(Context & /*ctx*/, Ino /*id*/,
                        const IdentityCheck &resolved) override {
    check = resolved;
  }
};

// The found side of an identity check carries its birth time only when it
// is known: an unreported one zeroes the fields, as NameProbe does, so
// a poisoned statx's dummy is never read as a value.
TEST_F(BackingBtimeFaultTest, IdentityCheckZeroesAnUnreportedBirthTime) {
  ASSERT_OK_AND_ASSIGN(InodeId file, Id("file"));
  IdentityCapture capture;
  ctx_.events = &capture;
  GetFaultState().btime_fault = BtimeFault::kPoison;
  ASSERT_THAT(OpenNode(ctx_, file, O_PATH), IsOk());
  GetFaultState().btime_fault = BtimeFault::kNone;
  EXPECT_THAT(capture.check,
              Optional(AllOf(Field(&IdentityCheck::outcome,
                                   IdentityCheck::Outcome::kServed),
                             Field(&IdentityCheck::found_btime_known, false),
                             Field(&IdentityCheck::found_btime_sec, 0),
                             Field(&IdentityCheck::found_btime_nsec, 0))));
}

// A mismatch found while the backing reports no birth time still forgets
// the object (ESTALE), and the check it reports has no found birth time.
TEST_F(BackingBtimeFaultTest, MismatchWithAnUnreportedBirthTimeIsEstale) {
  ASSERT_OK_AND_ASSIGN(int stale, ErrorNameToErrno("ESTALE"));
  ASSERT_OK_AND_ASSIGN(InodeId file, Id("file"));
  ASSERT_THAT(
      db_.ExecScript(absl::StrCat(
          "UPDATE inodes SET backing_ino = backing_ino + 1 WHERE id = ", file)),
      IsOk());
  IdentityCapture capture;
  ctx_.events = &capture;
  GetFaultState().btime_fault = BtimeFault::kOmit;
  absl::StatusOr<FileDescriptor> reopened = OpenNode(ctx_, file, O_PATH);
  GetFaultState().btime_fault = BtimeFault::kNone;
  EXPECT_EQ(StatusToErrno(reopened.status()), stale) << reopened.status();
  EXPECT_THAT(capture.check,
              Optional(AllOf(Field(&IdentityCheck::outcome,
                                   IdentityCheck::Outcome::kMismatch),
                             Field(&IdentityCheck::found_btime_known, false),
                             Field(&IdentityCheck::found_btime_nsec, 0))));
}

// SOURCE's unique mount id tells the start whether it serves the instance of
// the backing the last run served. Every kernel dcfs runs on gives one, so a
// statx that gives none, or fails, fails the start: an absent id is no id,
// which another absent one could equal.
TEST_F(BackingFaultTest, ASourceWithNoUniqueMountIdIsAnError) {
  auto source_id = [&]() -> absl::StatusOr<uint64_t> {
    ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::dup(tmpdir_fd_));
    return SourceMountId(HeldSourceMount(std::move(fd)));
  };
  ASSERT_THAT(source_id(), IsOkAndHolds(testing::Gt(0u)));
  GetFaultState().statx_no_unique_mount_id = true;
  EXPECT_THAT(source_id(), StatusIs(absl::StatusCode::kFailedPrecondition,
                                    HasSubstr("STATX_MNT_ID_UNIQUE")));
  GetFaultState().statx_no_unique_mount_id = false;
  GetFaultState().statx_unique_mount_id_errno = EIO;
  EXPECT_EQ(StatusToErrno(source_id().status()), EIO);
}

// Counts the SQLite calls of a recovering start's re-read apart from those
// before it (FaultState::sqlite_seen).
class RereadBegins final : public ProtocolEvents {
 public:
  void RecoveryDone(Context & /*ctx*/) override {
    GetFaultState().sqlite_seen.clear();
    GetFaultState().sqlite_repeats = 2;
  }
};

// The start and the stop with one of their SQLite calls failing, for each
// distinct call in turn (FaultState::sqlite_seen): what the
// failure costs is a start or a stop that fails, or something left unknown,
// never a cache that is wrong, a lost dirty row or a stop recorded clean
// that is not. Each run begins from a copy of the cache database SetUp
// makes, on the guest's tmpfs.
class StartFaultTest : public BackingFaultTest {
 protected:
  void SetUp() override {
    BackingFaultTest::SetUp();
    ASSERT_OK_AND_ASSIGN(
        source_, syscalls::mkdtemp(
                     absl::StrCat(ProcFdPath(tmpdir_fd_), "/start_XXXXXX")));
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("dir"), kBefore), IsOk());
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("dir/inner"), kBefore),
                IsOk());
    ASSERT_THAT(BackingSymlinkat("inner", DirFd::Cwd(), Path("dir/link")),
                IsOk());
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("clean"), kBefore), IsOk());
    // A symlink: its probe asks the cache for the target first, so that the
    // first SQLite calls of that question fail too (sqlite_repeats).
    ASSERT_THAT(BackingSymlinkat("read", DirFd::Cwd(), Path("clean/changed")),
                IsOk());
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("clean/read"), kBefore),
                IsOk());
    // The run before: a chmod of "dir" and a mkdir of "lost", recorded, and
    // dirty; and in "clean", which is listed and not dirty, a dirty row of
    // each kind.
    ASSERT_OK_AND_ASSIGN(sqlite3::Connection db, Open());
    MountFds mounts;
    Context ctx{.db = db, .mounts = mounts, .rng = bitgen_};
    ASSERT_OK_AND_ASSIGN(FileDescriptor source, OpenSource());
    ASSERT_OK_AND_ASSIGN(RootIdentity root, ProbeRoot(ctx, source));
    ASSERT_THAT(Migrate(db, root), IsOk());
    ASSERT_OK_AND_ASSIGN(FileDescriptor no_atime, OpenSource());
    ctx.mounts.SetNoAtime(std::move(no_atime), /*source_is_idmapped=*/false);
    ASSERT_THAT(Startup(ctx, std::move(source), kBoot, kMount), IsOk());
    ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("dir"), kAfter, 0), IsOk());
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("lost"), kBefore), IsOk());
    ASSERT_OK_AND_ASSIGN(LookupResult dir,
                         LookupOrPopulate(ctx, kRootInode, "dir"));
    ASSERT_OK_AND_ASSIGN(LookupResult lost,
                         LookupOrPopulate(ctx, kRootInode, "lost"));
    ASSERT_THAT(LookupOrPopulate(ctx, dir.id, "inner"), IsOk());
    dir_ = dir.id;
    lost_ = lost.id;
    ASSERT_OK_AND_ASSIGN(LookupResult clean,
                         LookupOrPopulate(ctx, kRootInode, "clean"));
    ASSERT_OK_AND_ASSIGN(LookupResult changed,
                         LookupOrPopulate(ctx, clean.id, "changed"));
    ASSERT_OK_AND_ASSIGN(LookupResult read,
                         LookupOrPopulate(ctx, clean.id, "read"));
    InodeId dirty[] = {kRootInode, dir.id, lost.id, changed.id};
    ASSERT_THAT(MarkDirty(ctx, dirty), IsOk());
    ASSERT_THAT(MarkAtimeDirty(ctx, read.id), IsOk());
    ASSERT_THAT(db.Checkpoint(), IsOk());
    ASSERT_THAT(db.Close(), IsOk());
    ASSERT_OK_AND_ASSIGN(cache_, ReadFileToString(kDb));
  }

  void TearDown() override {
    BackingFaultTest::TearDown();
    if (!source_.empty()) RemoveAll(source_);
    RemoveDb();
  }

  // The power loss: the backing never got what the run before changed.
  void LoseTheChanges() {
    ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("dir"), kBefore, 0), IsOk());
    ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("lost"), AT_REMOVEDIR),
                IsOk());
  }

  // What `body` returned over a fresh copy of the cache (clean_shutdown set
  // to `clean`), its n-th SQLite call failing, and whether it made that many.
  struct SqliteRun {
    absl::Status status;
    bool failed = false;
    // The SQLite calls the run made (all there are, if `failed` is false).
    int calls = 0;
  };
  absl::StatusOr<SqliteRun> FailingCall(
      int n, bool clean, absl::FunctionRef<absl::Status(Context &)> body) {
    RemoveDb();
    RETURN_IF_ERROR(WriteStringToFile(kDb, cache_));
    ASSIGN_OR_RETURN(sqlite3::Connection db, Open());
    RETURN_IF_ERROR(SetCleanShutdown(db, clean));
    MountFds mounts;
    Context ctx{.db = db, .mounts = mounts, .rng = bitgen_};
    FaultState &st = GetFaultState();
    st.sqlite_fail_at = n;
    st.sqlite_calls = 0;
    st.sqlite_seen.clear();
    st.sqlite_repeats = 1;
    RereadBegins reread_begins;
    ctx.events = &reread_begins;
    st.sqlite_counting = true;
    absl::Status status = body(ctx);
    st.sqlite_counting = false;
    return SqliteRun{.status = status,
                     .failed = st.sqlite_calls >= n,
                     .calls = st.sqlite_calls};
  }

  // The calls a sweep covers: n = first, first + stride, ... A sweep of one
  // part is the whole (1, 1); the parts (1, k) .. (k, k) of k are the whole
  // between them, each in a test of its own (StartFaultSweepTest).
  struct Part {
    int first;
    int stride;
  };

  // FailingCall for the n of `part` until `body` makes fewer than n; after
  // each, `after` on a new connection, with what `body` returned. The run
  // that ends the sweep made every call there is, `calls` of them: the calls
  // of the part failed one each, none is left out, and both numbers are
  // logged for the report (the parts of a sweep add up to `calls`).
  void ForEachSqliteCall(
      bool clean, absl::FunctionRef<absl::Status(Context &)> body,
      absl::FunctionRef<void(sqlite3::Connection &, const absl::Status &)>
          after,
      Part part = {.first = 1, .stride = 1}) {
    bool failed = true;
    int injected = 0;
    int calls = 0;
    for (int n = part.first; failed; n += part.stride) {
      SCOPED_TRACE(absl::StrCat("SQLite call ", n));
      ASSERT_OK_AND_ASSIGN(SqliteRun run, FailingCall(n, clean, body));
      failed = run.failed;
      calls = run.calls;
      if (failed) {
        ++injected;
      } else {
        EXPECT_THAT(run.status, IsOk());
      }
      ASSERT_OK_AND_ASSIGN(sqlite3::Connection db, Open());
      after(db, run.status);
      if (HasFailure()) return;
    }
    EXPECT_EQ(injected, calls >= part.first
                            ? ((calls - part.first) / part.stride) + 1
                            : 0)
        << "of " << calls << " calls";
    GTEST_LOG_(INFO) << "sweep " << sweeps_++ << ": " << injected
                     << " faults of the " << calls << " SQLite calls";
  }

  absl::Status StartOn(Context &ctx, std::string_view boot) {
    ASSIGN_OR_RETURN(FileDescriptor no_atime, OpenSource());
    ctx.mounts.SetNoAtime(std::move(no_atime), /*source_is_idmapped=*/false);
    ASSIGN_OR_RETURN(FileDescriptor source, OpenSource());
    return Startup(ctx, std::move(source), boot, kMount);
  }

  // What the cache in `db` says and the backing contradicts, read by a run
  // of its own, whose start (on `boot`) must succeed.
  void ExpectTheNextStartServesTheTruth(sqlite3::Connection &db,
                                        std::string_view boot) {
    MountFds mounts;
    Context ctx{.db = db, .mounts = mounts, .rng = bitgen_};
    ASSERT_THAT(StartOn(ctx, boot), IsOk());
    EXPECT_THAT(CacheDisagreements(ctx), IsOkAndHolds(testing::IsEmpty()));
  }

  // The number that `sql`, an aggregate, reads.
  static absl::StatusOr<int64_t> ReadNumber(sqlite3::Connection &db,
                                            std::string_view sql) {
    ASSIGN_OR_RETURN(sqlite3::Statement * stmt, db.Prepared(sql));
    absl::Cleanup reset = [stmt] { stmt->Reset().IgnoreError(); };
    RETURN_IF_ERROR(stmt->Step().status());
    return stmt->Column<int64_t>(0);
  }

  static absl::StatusOr<sqlite3::Connection> Open() {
    return sqlite3::ConnectionFactory{.path = std::string(kDb)}.Open();
  }

  absl::StatusOr<FileDescriptor> OpenSource() const {
    return BackingOpenat(DirFd::Cwd(), source_, O_RDONLY | O_DIRECTORY);
  }

  static void RemoveDb() {
    for (std::string_view suffix : {"", "-wal", "-shm"}) {
      // Not there yet, or closed clean.
      BackingUnlinkat(DirFd::Cwd(), absl::StrCat(kDb, suffix), 0).IgnoreError();
    }
  }

  std::string Path(std::string_view rel) const {
    return absl::StrCat(source_, "/", rel);
  }

  static constexpr std::string_view kDb = "/tmp/start_fault.db";
  static constexpr std::string_view kBoot = "boot";
  static constexpr std::string_view kNextBoot = "boot2";
  static constexpr uint64_t kMount = 7;
  static constexpr mode_t kBefore = 0755;
  static constexpr mode_t kAfter = 0700;
  std::string source_;
  std::string cache_;
  // Starts that succeeded though one of their SQLite calls failed.
  int started_over_a_fault_ = 0;
  // The sweeps this test has made (ForEachSqliteCall).
  int sweeps_ = 0;
  InodeId dir_ = 0;
  InodeId lost_ = 0;
  absl::BitGen bitgen_{std::seed_seq{4, 10}};
};

// The two sweeps that take most of the time (a start with each of its some
// 300 calls failing in turn, from a prefix that grows with the call), in
// kSweepParts tests each, side by side in the shards of their target
// (backing_fault_sweep_test): test i of a sweep fails the calls that are i
// past a multiple of kSweepParts, so the tests together fail every call, once.
// Five, not four: the calls of a start repeat with period four, and of four
// parts one took 1.7 times the others (measured 2026-12-25); five spread
// them, and there is a shard of backing_fault_sweep_test for each part.
constexpr int kSweepParts = 5;
// The part i is the calls that are i past a multiple of kSweepParts (from 1).
constexpr int kPart1 = 1;
constexpr int kPart2 = 2;
constexpr int kPart3 = 3;
constexpr int kPart4 = 4;
constexpr int kPart5 = 5;
static_assert(kPart5 == kSweepParts);

class StartFaultSweepTest : public StartFaultTest {
 protected:
  void ARecoveringStartSweep(Part part);
  void AStartThatForgetsSweep(Part part);
};

// A start after a power loss. One that succeeds, whatever failed, serves
// nothing the backing contradicts (what it could not re-read stays unknown);
// one that fails leaves the next all it needs to recover.
void StartFaultSweepTest::ARecoveringStartSweep(Part part) {
  LoseTheChanges();
  ForEachSqliteCall(
      /*clean=*/false,
      [&](Context &ctx) -> absl::Status {
        RETURN_IF_ERROR(StartOn(ctx, kNextBoot));
        FaultState &st = GetFaultState();
        st.sqlite_counting = false;
        if (st.sqlite_calls >= st.sqlite_fail_at) ++started_over_a_fault_;
        EXPECT_THAT(CacheDisagreements(ctx), IsOkAndHolds(testing::IsEmpty()));
        return absl::OkStatus();
      },
      [&](sqlite3::Connection &db, const absl::Status &) {
        ExpectTheNextStartServesTheTruth(db, kNextBoot);
      },
      part);
  GTEST_LOG_(INFO) << started_over_a_fault_ << " starts over a fault";
  EXPECT_GT(started_over_a_fault_, 0) << "the re-read is best effort";
}

// Fails no SQLite call of a start before its decision about the rows that say
// ESTALE, which the start says it begins: the calls before it are
// ARecoveringStartThatCannotReadItsCacheServesNoLie's.
class DecisionBegins final : public absl::LogSink {
 public:
  DecisionBegins() {
    GetFaultState().sqlite_counting = false;
    absl::AddLogSink(this);
  }
  DecisionBegins(const DecisionBegins &) = delete;
  DecisionBegins &operator=(const DecisionBegins &) = delete;
  DecisionBegins(DecisionBegins &&) = delete;
  DecisionBegins &operator=(DecisionBegins &&) = delete;
  ~DecisionBegins() override { absl::RemoveLogSink(this); }
  void Send(const absl::LogEntry &entry) override {
    if (absl::StrContains(entry.text_message(), "to see which are gone")) {
      GetFaultState().sqlite_seen.clear();
      GetFaultState().sqlite_counting = true;
    }
  }
};

// A start that finds rows of objects that are gone (row F3078): the removal of
// "lost" cut by the crash, and a file's row that no name holds. With the
// listing of "clean" forgotten it lists it; then, or with every directory
// listed before, it knows the whole tree; with "clean" a closed mountpoint, the
// whole tree but that. Whatever call fails from there on, no live object's row
// goes, and the next start forgets lost's.
void StartFaultSweepTest::AStartThatForgetsSweep(Part part) {
  constexpr std::string_view kNameless =
      "SELECT COUNT(*) FROM inodes WHERE backing_ino = 1000000";
  constexpr std::string_view kRows = "SELECT COUNT(*) FROM inodes WHERE id <= ";
  LoseTheChanges();
  std::string listed = cache_;
  enum class Clean { kForgotten, kListed, kMountpoint };
  for (Clean clean : {Clean::kForgotten, Clean::kListed, Clean::kMountpoint}) {
    SCOPED_TRACE(static_cast<int>(clean));
    InodeId last = 0;
    {
      RemoveDb();
      ASSERT_THAT(WriteStringToFile(kDb, listed), IsOk());
      ASSERT_OK_AND_ASSIGN(sqlite3::Connection db, Open());
      MountFds mounts;
      Context ctx{.db = db, .mounts = mounts, .rng = bitgen_};
      ASSERT_OK_AND_ASSIGN(last, ReadNumber(db, "SELECT MAX(id) FROM inodes"));
      ASSERT_OK_AND_ASSIGN(Mutation phase1,
                           BeginRemove(ctx, kRootInode, "lost", lost_));
      phase1.End();
      ASSERT_THAT(db.Exec("UPDATE directories SET children_complete = 1"),
                  IsOk());
      if (clean != Clean::kListed) {
        ASSERT_THAT(
            db.Exec("UPDATE directories SET children_complete = 0, epoch = 1 "
                    "WHERE inode = (SELECT inode FROM dentries "
                    "WHERE name = CAST('clean' AS BLOB))"),
            IsOk());
      }
      if (clean == Clean::kMountpoint) {
        ASSERT_THAT(db.Exec("UPDATE cache_state SET closed_mountpoints = "
                            "(SELECT inode FROM dentries "
                            "WHERE name = CAST('clean' AS BLOB))"),
                    IsOk());
      }
      ASSERT_THAT(db.Exec("INSERT INTO inodes (backing_ino, backing_gen, "
                          "fuse_gen, mode, nlink) "
                          "VALUES (1000000, 1, 1, 33188, 2)"),
                  IsOk());
      ASSERT_THAT(db.Checkpoint(), IsOk());
      ASSERT_THAT(db.Close(), IsOk());
      ASSERT_OK_AND_ASSIGN(cache_, ReadFileToString(kDb));
    }
    std::vector<int64_t> nameless_left;
    std::string live_rows = absl::StrCat(kRows, last, " AND id != ", lost_);
    ForEachSqliteCall(
        /*clean=*/false,
        [&](Context &ctx) {
          if (clean == Clean::kMountpoint) {
            ctx.mountpoints.names.insert("clean");
          }
          DecisionBegins decision_begins;
          return StartOn(ctx, kNextBoot);
        },
        [&](sqlite3::Connection &db, const absl::Status &) {
          // Every row the run before had but lost's.
          EXPECT_THAT(ReadNumber(db, live_rows), IsOkAndHolds(last - 1));
          ExpectTheNextStartServesTheTruth(db, kNextBoot);
          EXPECT_THAT(ReadNumber(db, live_rows), IsOkAndHolds(last - 1));
          EXPECT_THAT(ReadNumber(db, absl::StrCat("SELECT COUNT(*) FROM inodes "
                                                  "WHERE id = ",
                                                  lost_)),
                      IsOkAndHolds(0));
          // (A start that could not list a directory again leaves the tree not
          // known whole, for the next too.)
          ASSERT_OK_AND_ASSIGN(int64_t nameless, ReadNumber(db, kNameless));
          nameless_left.push_back(nameless);
        },
        part);
    // The last run, of which no call failed, and only with the tree whole.
    EXPECT_EQ(nameless_left.back(), clean == Clean::kMountpoint ? 1 : 0);
  }
}

// The parts of the two sweeps, each a test (part i of kSweepParts: the calls
// that are i past a multiple of it). Written out, one to a part, in this order:
// gtest deals the tests to the shards by index, so each shard gets one part of
// each sweep.
TEST_F(StartFaultSweepTest,
       ARecoveringStartThatCannotReadItsCacheServesNoLiePart1) {
  ARecoveringStartSweep({.first = kPart1, .stride = kSweepParts});
}
TEST_F(StartFaultSweepTest,
       ARecoveringStartThatCannotReadItsCacheServesNoLiePart2) {
  ARecoveringStartSweep({.first = kPart2, .stride = kSweepParts});
}
TEST_F(StartFaultSweepTest,
       ARecoveringStartThatCannotReadItsCacheServesNoLiePart3) {
  ARecoveringStartSweep({.first = kPart3, .stride = kSweepParts});
}
TEST_F(StartFaultSweepTest,
       ARecoveringStartThatCannotReadItsCacheServesNoLiePart4) {
  ARecoveringStartSweep({.first = kPart4, .stride = kSweepParts});
}
TEST_F(StartFaultSweepTest,
       ARecoveringStartThatCannotReadItsCacheServesNoLiePart5) {
  ARecoveringStartSweep({.first = kPart5, .stride = kSweepParts});
}

TEST_F(StartFaultSweepTest, AStartThatCannotReadItsCacheForgetsNoLiveRowPart1) {
  AStartThatForgetsSweep({.first = kPart1, .stride = kSweepParts});
}
TEST_F(StartFaultSweepTest, AStartThatCannotReadItsCacheForgetsNoLiveRowPart2) {
  AStartThatForgetsSweep({.first = kPart2, .stride = kSweepParts});
}
TEST_F(StartFaultSweepTest, AStartThatCannotReadItsCacheForgetsNoLiveRowPart3) {
  AStartThatForgetsSweep({.first = kPart3, .stride = kSweepParts});
}
TEST_F(StartFaultSweepTest, AStartThatCannotReadItsCacheForgetsNoLiveRowPart4) {
  AStartThatForgetsSweep({.first = kPart4, .stride = kSweepParts});
}
TEST_F(StartFaultSweepTest, AStartThatCannotReadItsCacheForgetsNoLiveRowPart5) {
  AStartThatForgetsSweep({.first = kPart5, .stride = kSweepParts});
}

// A start that trusts: it succeeds with every row it carries, or fails and
// leaves them for the next (which recovers them if this one had begun its
// run).
TEST_F(StartFaultTest, ATrustingStartThatCannotReadItsCacheLosesNoRow) {
  ForEachSqliteCall(
      /*clean=*/true, [&](Context &ctx) { return StartOn(ctx, kBoot); },
      [&](sqlite3::Connection &db, const absl::Status &) {
        MountFds mounts;
        Context ctx{.db = db, .mounts = mounts, .rng = bitgen_};
        EXPECT_THAT(ListDirty(ctx),
                    IsOkAndHolds(testing::IsSupersetOf({kRootInode, dir_})));
        ExpectTheNextStartServesTheTruth(db, kBoot);
      });
}

// A stop with a file still held for a writer is never recorded clean,
// though it cannot read what says so (formal/dcfs.tla, CleanMeansNoWriterRow).
TEST_F(StartFaultTest, AStopThatCannotReadItsWritersIsNotClean) {
  auto stop = [&](Context &ctx) -> absl::Status {
    FaultState &st = GetFaultState();
    st.sqlite_counting = false;
    RETURN_IF_ERROR(MarkHeld(ctx, dir_));
    st.sqlite_counting = true;
    absl::Status stopped = FinishRun(ctx);
    EXPECT_THAT(stopped, testing::Not(IsOk()));
    return st.sqlite_calls >= st.sqlite_fail_at ? stopped : absl::OkStatus();
  };
  ForEachSqliteCall(/*clean=*/false, stop,
                    [](sqlite3::Connection &db, const absl::Status &) {
                      EXPECT_THAT(GetCleanShutdown(db), IsOkAndHolds(false));
                    });
}

}  // namespace
}  // namespace dcfs
