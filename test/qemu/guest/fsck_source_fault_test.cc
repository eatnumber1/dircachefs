// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// fsck.dcfs --with-source (row F3220) while a read of the source or of the
// cache fails: what it could not read it says, and takes for no difference.
#include <asm-generic/errno.h>
#include <fcntl.h>
#include <linux/btrfs.h>
#include <linux/btrfs_tree.h>
#include <linux/capability.h>
#include <linux/fs.h>
#include <linux/stat.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/types.h>

#include <array>
#include <bit>
#include <cerrno>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep (BTRFS_IOC_*, FS_IOC_*)
#include "bedrock/span_of.h"
#include "bedrock/sqlite.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/wrapper_calls.h"
#include "dcfs/fsck.h"
#include "dcfs/fsck_source.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "sqlite3.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

// While `counting`, each call of a wrapper below is counted, and the one that
// makes `calls` reach `fail_at` (1 is the first) fails without being made.
struct FaultState {
  bool counting = false;
  int calls = 0;
  int fail_at = 0;
  // The name of the call that failed, or its SQL text.
  std::string failed = {};
  // statx gives a modification time that is none.
  bool mtime_is_no_time = false;
  // Every subvolume inside SOURCE has an id past dcfs's range.
  bool tree_ids_too_large = false;
  // In place of the failure the program dies, as by a SIGKILL.
  bool dies = false;
  // An open of this name in its directory fails, each time. Empty: of none.
  std::string unreadable = {};
  // Each handle that is asked whether its object is there says ESTALE, as that
  // of one that is gone and that of one that the disk cannot read.
  bool handles_are_stale = false;
  // So many more fsyncs of the cache succeed, and then its disk takes no more
  // writes. None: all do.
  std::optional<int> cache_syncs_left = std::nullopt;
  // The disk that SOURCE is on takes none either.
  bool source_syncs_fail = false;
  // A listing gives each name the same inode number, as that of a filesystem
  // without any does.
  bool listings_have_no_numbers = false;
  // One step of the first statement that contains this finds the database
  // damaged. Empty: of none.
  std::string finds_damage = {};
};

FaultState &GetFaultState() {
  static absl::NoDestructor<FaultState> state;
  return *state;
}

// The first id of a subvolume that DeriveSubvolumeIdentity refuses.
constexpr uint64_t kTreeIdTooLarge = uint64_t{1} << 62;
// More nanoseconds than a time has.
constexpr uint32_t kNoNanoseconds = 1'000'000'000;
// syscall(2) passes at most this many on.
constexpr size_t kMostArguments = 6;

// What a fake answers for a call that fails with `error`.
int FailWith(int error) {
  errno = error;
  return -1;
}

// As a disk that cannot be read.
bool FailsNow(std::string_view what) {
  FaultState &state = GetFaultState();
  if (!state.counting || ++state.calls != state.fail_at) return false;
  if (state.dies) syscalls::_exit(0);
  state.failed = std::string(what);
  FailWith(EIO);
  return true;
}

}  // namespace
}  // namespace dcfs

extern "C" {
int __real_openat64(int dirfd, const void *absl_nonnull path, int flags, ...);
decltype(__real_openat64) __wrap_openat64;
int __wrap_openat64(int dirfd, const void *absl_nonnull path, int flags, ...) {
  const dcfs::FaultState &state = dcfs::GetFaultState();
  if (state.counting && !state.unreadable.empty() &&
      state.unreadable == static_cast<const char *>(path)) {
    return dcfs::FailWith(EIO);
  }
  if (dcfs::FailsNow("openat64")) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "openat64"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    return -1;
  }
  va_list args;
  va_start(args, flags);
  mode_t mode = va_arg(args, mode_t);
  va_end(args);
  return __real_openat64(dirfd, path, flags, mode);
}

int __real_open64(const void *absl_nonnull path, int flags, ...);
decltype(__real_open64) __wrap_open64;
int __wrap_open64(const void *absl_nonnull path, int flags, ...) {
  // SQLite's own opens of its files are open64 too, and it goes on without
  // some.
  std::string_view name = static_cast<const char *>(path);
  if (name.starts_with("/proc/") && dcfs::FailsNow(name)) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "open64"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    return -1;
  }
  va_list args;
  va_start(args, flags);
  mode_t mode = va_arg(args, mode_t);
  va_end(args);
  return __real_open64(path, flags, mode);
}

int __real_statx(int dirfd, const void *absl_nonnull path, int flags,
                 unsigned int mask, struct statx *absl_nonnull stx);
decltype(__real_statx) __wrap_statx;
int __wrap_statx(int dirfd, const void *absl_nonnull path, int flags,
                 unsigned int mask, struct statx *absl_nonnull stx) {
  if (dcfs::FailsNow("statx")) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "statx"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    return -1;
  }
  int result = __real_statx(dirfd, path, flags, mask, stx);
  if (result == 0 && dcfs::GetFaultState().mtime_is_no_time) {
    stx->stx_mtime.tv_nsec = dcfs::kNoNanoseconds;
  }
  return result;
}

int __real_open_by_handle_at(int mount_fd,
                             struct file_handle *absl_nonnull handle,
                             int flags);
decltype(__real_open_by_handle_at) __wrap_open_by_handle_at;
int __wrap_open_by_handle_at(int mount_fd,
                             struct file_handle *absl_nonnull handle,
                             int flags) {
  if (dcfs::FailsNow("open_by_handle_at")) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "open_by_handle_at"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    return -1;
  }
  const dcfs::FaultState &state = dcfs::GetFaultState();
  // The walk opens the directories it reads otherwise.
  if (state.counting && state.handles_are_stale && (flags & O_PATH) != 0) {
    return dcfs::FailWith(ESTALE);
  }
  return __real_open_by_handle_at(mount_fd, handle, flags);
}

int __real_name_to_handle_at(int dirfd, const void *absl_nonnull path,
                             struct file_handle *absl_nonnull handle,
                             int *absl_nonnull mount_id, int flags);
decltype(__real_name_to_handle_at) __wrap_name_to_handle_at;
int __wrap_name_to_handle_at(int dirfd, const void *absl_nonnull path,
                             struct file_handle *absl_nonnull handle,
                             int *absl_nonnull mount_id, int flags) {
  if (dcfs::FailsNow("name_to_handle_at")) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "name_to_handle_at"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    return -1;
  }
  return __real_name_to_handle_at(dirfd, path, handle, mount_id, flags);
}

ssize_t __real_readlinkat(int dirfd, const void *absl_nonnull path,
                          void *absl_nonnull buffer, size_t size);
decltype(__real_readlinkat) __wrap_readlinkat;
ssize_t __wrap_readlinkat(int dirfd, const void *absl_nonnull path,
                          void *absl_nonnull buffer, size_t size) {
  if (dcfs::FailsNow("readlinkat")) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "readlinkat"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    return -1;
  }
  return __real_readlinkat(dirfd, path, buffer, size);
}

ssize_t __real_listxattr(const void *absl_nonnull path,
                         void *absl_nullable list, size_t size);
decltype(__real_listxattr) __wrap_listxattr;
ssize_t __wrap_listxattr(const void *absl_nonnull path,
                         void *absl_nullable list, size_t size) {
  if (dcfs::FailsNow("listxattr")) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "listxattr"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    return -1;
  }
  return __real_listxattr(path, list, size);
}

ssize_t __real_getxattr(const void *absl_nonnull path,
                        const void *absl_nonnull name,
                        void *absl_nullable value, size_t size);
decltype(__real_getxattr) __wrap_getxattr;
ssize_t __wrap_getxattr(const void *absl_nonnull path,
                        const void *absl_nonnull name,
                        void *absl_nullable value, size_t size) {
  if (dcfs::FailsNow("getxattr")) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "getxattr"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    return -1;
  }
  return __real_getxattr(path, name, value, size);
}

int __real_open_tree(int dirfd, const void *absl_nonnull path,
                     unsigned int flags);
decltype(__real_open_tree) __wrap_open_tree;
int __wrap_open_tree(int dirfd, const void *absl_nonnull path,
                     unsigned int flags) {
  if (dcfs::FailsNow("open_tree")) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "open_tree"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    return -1;
  }
  return __real_open_tree(dirfd, path, flags);
}

int __real_fsopen(const void *absl_nonnull name, unsigned int flags);
decltype(__real_fsopen) __wrap_fsopen;
int __wrap_fsopen(const void *absl_nonnull name, unsigned int flags) {
  if (dcfs::FailsNow("fsopen")) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "fsopen"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    return -1;
  }
  return __real_fsopen(name, flags);
}

int __real_ioctl(int fd, uint64_t request, ...);
decltype(__real_ioctl) __wrap_ioctl;
int __wrap_ioctl(int fd, uint64_t request, ...) {
  if (dcfs::FailsNow("ioctl")) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "ioctl"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    return -1;
  }
  va_list args;
  va_start(args, request);
  void *absl_nullable arg = va_arg(args, void *);
  va_end(args);
  int result = __real_ioctl(fd, request, arg);
  // Its success is not always 0: of a subvolume inside another it was above.
  if (result >= 0 && request == BTRFS_IOC_GET_SUBVOL_INFO &&
      dcfs::GetFaultState().tree_ids_too_large) {
    auto &info = *static_cast<btrfs_ioctl_get_subvol_info_args *>(arg);
    // The file system's top one has no parent, and SOURCE that one.
    if (info.parent_id > BTRFS_FS_TREE_OBJECTID) {
      info.treeid = dcfs::kTreeIdTooLarge;
    }
  }
  return result;
}

int __real_fstatvfs64(int fd, struct statvfs64 *absl_nonnull vfs);
decltype(__real_fstatvfs64) __wrap_fstatvfs64;
int __wrap_fstatvfs64(int fd, struct statvfs64 *absl_nonnull vfs) {
  if (dcfs::FailsNow("fstatvfs64")) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "fstatvfs64"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    return -1;
  }
  return __real_fstatvfs64(fd, vfs);
}

int __real_syncfs(int fd);
decltype(__real_syncfs) __wrap_syncfs;
int __wrap_syncfs(int fd) {
  if (dcfs::FailsNow("syncfs")) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "syncfs"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    return -1;
  }
  const dcfs::FaultState &state = dcfs::GetFaultState();
  if (state.counting && state.source_syncs_fail) {
    return dcfs::FailWith(EIO);
  }
  return __real_syncfs(fd);
}

// SQLite's sync of its files. A source on btrfs is synced by other calls.
int __real_fsync(int fd);
decltype(__real_fsync) __wrap_fsync;
int __wrap_fsync(int fd) {
  if (dcfs::FailsNow("fsync")) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "fsync"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    return -1;
  }
  dcfs::FaultState &state = dcfs::GetFaultState();
  if (state.counting && state.cache_syncs_left.has_value()) {
    if (*state.cache_syncs_left == 0) return dcfs::FailWith(EIO);
    --*state.cache_syncs_left;
  }
  return __real_fsync(fd);
}

int64_t __real_syscall(int64_t number, ...);
decltype(__real_syscall) __wrap_syscall;
// bedrock's one use of it is getdents64(2), of three arguments. The C++ runtime
// calls it too, for a gettid(2) of none, and this passes on more than it was
// given: MemorySanitizer is not to call those uninitialized.
[[clang::no_sanitize("memory")]] int64_t __wrap_syscall(int64_t number, ...) {
  if (number == SYS_getdents64 && dcfs::FailsNow("syscall")) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "syscall"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    return -1;
  }
  std::array<int64_t, dcfs::kMostArguments> passed = {};
  va_list args;
  va_start(args, number);
  for (int64_t &arg : passed) arg = va_arg(args, int64_t);
  va_end(args);
  int64_t result = std::apply(
      [&](auto... each) { return __real_syscall(number, each...); }, passed);
  if (number == SYS_getdents64 &&
      dcfs::GetFaultState().listings_have_no_numbers) {
    auto *records = std::bit_cast<uint8_t *>(passed[1]);
    for (int64_t at = 0; at < result;) {
      auto *record = reinterpret_cast<dcfs::syscalls::linux_dirent64 *>(
          std::next(records, at));
      record->d_ino = UINT32_MAX;
      at += record->d_reclen;
    }
  }
  return result;
}

// (The text pointers as void: only their address is passed on.)
int __real_sqlite3_prepare_v3(sqlite3 *absl_nonnull db,
                              const void *absl_nonnull sql, int size,
                              unsigned int flags,
                              sqlite3_stmt *absl_nullable *absl_nonnull stmt,
                              const void *absl_nullable *absl_nullable tail);
decltype(__real_sqlite3_prepare_v3) __wrap_sqlite3_prepare_v3;
int __wrap_sqlite3_prepare_v3(sqlite3 *absl_nonnull db,
                              const void *absl_nonnull sql, int size,
                              unsigned int flags,
                              sqlite3_stmt *absl_nullable *absl_nonnull stmt,
                              const void *absl_nullable *absl_nullable tail) {
  if (dcfs::FailsNow(std::string_view(static_cast<const char *>(sql),
                                      static_cast<size_t>(size)))) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "sqlite3_prepare_v3"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    *stmt = nullptr;
    sqlite3_set_errmsg(db, SQLITE_IOERR_READ, "injected");
    return SQLITE_IOERR_READ;
  }
  return __real_sqlite3_prepare_v3(db, sql, size, flags, stmt, tail);
}

int __real_sqlite3_step(sqlite3_stmt *absl_nonnull stmt);
decltype(__real_sqlite3_step) __wrap_sqlite3_step;
int __wrap_sqlite3_step(sqlite3_stmt *absl_nonnull stmt) {
  std::string_view sql = absl::NullSafeStringView(sqlite3_sql(stmt));
  // One with no text is SQLite's own, stepped inside another call, which takes
  // its error from elsewhere (sqlite3.c, sqlite3_exec).
  if (!sql.empty() && dcfs::FailsNow(sql)) {
    [[gnu::section("dcfs_wrappers"),
      gnu::used]] static constinit dcfs::WrapperCalls
        calls asm(
            "__dcfs_wrapper_calls_"
            "sqlite3_step"){dcfs::WrapperScope::kScenario, ""};
    calls.Fired();
    sqlite3_set_errmsg(sqlite3_db_handle(stmt), SQLITE_IOERR_READ, "injected");
    return SQLITE_IOERR_READ;
  }
  dcfs::FaultState &state = dcfs::GetFaultState();
  if (state.counting && !sql.empty() && !state.finds_damage.empty() &&
      absl::StrContains(sql, state.finds_damage)) {
    state.finds_damage.clear();
    sqlite3_set_errmsg(sqlite3_db_handle(stmt), SQLITE_CORRUPT, "injected");
    return SQLITE_CORRUPT;
  }
  return __real_sqlite3_step(stmt);
}
}  // extern "C"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AnyOf;
using ::testing::Each;
using ::testing::ElementsAre;
using ::testing::Eq;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::IsSupersetOf;
using ::testing::Not;

absl::Status MakeSubvolume(std::string_view dir, std::string_view name) {
  btrfs_ioctl_vol_args args = {};
  name.copy(args.name, sizeof(args.name) - 1);
  ASSIGN_OR_RETURN(FileDescriptor at,
                   BackingOpenat(DirFd::kCwd, dir, O_RDONLY | O_DIRECTORY));
  return BackingIoctl<BTRFS_IOC_SUBVOL_CREATE>(at, &args).status();
}

// Lets a program that `path` holds open raw sockets.
absl::Status SetCapability(std::string_view path) {
  vfs_cap_data capability = {};
  capability.magic_etc = VFS_CAP_REVISION_2;
  capability.data[0].permitted = 1U << CAP_NET_RAW;
  return BackingSetxattr(
      path, "security.capability",
      std::bit_cast<std::array<uint8_t, sizeof(capability)>>(capability), 0);
}

// A comparison, and the lines it said.
struct Compared {
  absl::StatusOr<SourceComparison> found;
  std::vector<std::string> lines;
};

class FsckSourceFaultTest : public ::testing::Test {
 protected:
  void SetUp() override {
    for (const std::string &dir : {root_, mnt_}) {
      ASSERT_THAT(Mkdir(dir), IsOk());
    }
    // Whole, so that no link can be outside and rows may be deleted.
    ASSERT_THAT(MakeSubvolume(root_, "src"), IsOk());
    ASSERT_THAT(Mkdir(src_ + "/d"), IsOk());
    ASSERT_THAT(Mkdir(src_ + "/becomes-subvolume"), IsOk());
    for (std::string_view name :
         {"/changed", "/gone", "/again", "/marked", "/capable", "/d/f"}) {
      ASSERT_THAT(WriteFile(absl::StrCat(src_, name), name), IsOk());
    }
    ASSERT_THAT(syscalls::symlink("changed", src_ + "/link"), IsOk());
    ASSERT_THAT(BackingSetxattr(src_ + "/changed", "user.x", BlobOf("x"), 0),
                IsOk());
    ASSERT_THAT(SetCapability(src_ + "/capable"), IsOk());
    ASSERT_THAT(MakeSubvolume(src_, "subvolume"), IsOk());
  }
  void TearDown() override { GetFaultState() = {}; }

  absl::Status Mount() {
    ASSIGN_OR_RETURN(
        dcfs_, StartDcfsMount(
                   {.source = src_, .mountpoint = mnt_, .cache_db = cache_}));
    return absl::OkStatus();
  }

  // Has the cache hold all of the source. A listing records what it names.
  absl::Status CacheAll() {
    RETURN_IF_ERROR(Mount());
    RETURN_IF_ERROR(ListDirectory(mnt_).status());
    RETURN_IF_ERROR(ListDirectory(mnt_ + "/d").status());
    return dcfs_->Unmount();
  }

  // Changes one object through dcfs, which then crashes, and others behind it.
  absl::Status CrashAndChange() {
    RETURN_IF_ERROR(Mount());
    RETURN_IF_ERROR(ReadFileToString(mnt_ + "/capable").status());
    RETURN_IF_ERROR(syscalls::chmod(mnt_ + "/marked", S_IRUSR));
    RETURN_IF_ERROR(dcfs_->Crash());
    for (std::string_view name : {"/gone", "/again", "/marked"}) {
      RETURN_IF_ERROR(syscalls::unlink(absl::StrCat(src_, name)));
    }
    for (std::string_view name : {"/again", "/marked", "/added"}) {
      RETURN_IF_ERROR(WriteFile(absl::StrCat(src_, name), "another"));
    }
    RETURN_IF_ERROR(
        BackingRemovexattr(src_ + "/capable", "security.capability"));
    RETURN_IF_ERROR(
        BackingSetxattr(src_ + "/changed", "user.x", BlobOf("y"), 0));
    RETURN_IF_ERROR(syscalls::rmdir(src_ + "/becomes-subvolume"));
    return MakeSubvolume(src_, "becomes-subvolume");
  }

  Compared Compare(int fail_at = 0, bool repair = false) const {
    AssertMayWaitForDisk();  // The test holds no lock.
    Compared compared;
    GetFaultState().calls = 0;
    GetFaultState().fail_at = fail_at;
    GetFaultState().counting = true;
    compared.found = CompareWithSource(
        {.source = src_,
         .cache_db = cache_,
         .mountpoints = {"d"},
         .repair = repair},
        [&](std::string_view line) { compared.lines.emplace_back(line); });
    GetFaultState().counting = false;
    return compared;
  }

  // As the command, with -y. The exit status.
  int Fsck() const {
    std::vector<std::string> words = {"--with-source", "-y", "-o",
                                      absl::StrCat("cache_db=", cache_), src_};
    GetFaultState().counting = true;
    int status = FsckMain(words);
    GetFaultState().counting = false;
    return status;
  }

  // The files of the cache, by what their names have after its own.
  using CacheFiles = std::vector<std::pair<std::string, std::string>>;
  absl::StatusOr<CacheFiles> ReadCache() const {
    CacheFiles files;
    for (std::string_view suffix : {"", "-wal"}) {
      ASSIGN_OR_RETURN(std::string held,
                       ReadFileToString(absl::StrCat(cache_, suffix)));
      files.emplace_back(suffix, std::move(held));
    }
    return files;
  }
  absl::Status WriteCache(const CacheFiles &files) const {
    // Of the -wal that was there, which SQLite makes anew.
    absl::Status gone = syscalls::unlink(cache_ + "-shm");
    if (!gone.ok() && !absl::IsNotFound(gone)) return gone;
    for (const auto &[suffix, held] : files) {
      RETURN_IF_ERROR(WriteFile(cache_ + suffix, held));
    }
    return absl::OkStatus();
  }

  // The ids of the cache's rows.
  absl::StatusOr<std::vector<int64_t>> Rows() const {
    sqlite3::ConnectionFactory factory = {
        .path = cache_, .flags = SQLITE_OPEN_READONLY, .vfs_name = ""};
    ASSIGN_OR_RETURN(sqlite3::Connection db, factory.Open());
    ASSIGN_OR_RETURN(sqlite3::Statement * stmt,
                     db.Prepared("SELECT id FROM inodes ORDER BY id"));
    std::vector<int64_t> ids;
    RETURN_IF_ERROR(stmt->ForEachRow([&](sqlite3::Statement &row) {
      ids.push_back(row.Column<int64_t>(0));
      return absl::OkStatus();
    }));
    return ids;
  }

  std::string root_ = absl::StrCat(
      TestTmp(), "/",
      ::testing::UnitTest::GetInstance()->current_test_info()->name());
  std::string src_ = root_ + "/src";
  std::string mnt_ = root_ + "/mnt";
  std::string cache_ = root_ + "/cache.db";
  absl_nullable std::unique_ptr<DaemonMount> dcfs_;
};

// Each call fails once. The comparison then fails, or says of something that it
// could not be read; and it says no difference that is not there.
TEST_F(FsckSourceFaultTest, WhatCannotBeReadIsNoDifference) {
  ASSERT_THAT(CacheAll(), IsOk());
  ASSERT_THAT(CrashAndChange(), IsOk());
  Compared whole = Compare();
  ASSERT_THAT(whole.found, IsOk());
  ASSERT_THAT(whole.lines, Not(IsEmpty()));
  ASSERT_THAT(whole.lines, Each(Not(HasSubstr("security.capability"))));
  int calls = GetFaultState().calls;
  int failed = 0;
  int unread = 0;
  for (int call = 1; call <= calls; ++call) {
    SCOPED_TRACE(absl::StrCat("call ", call, " of ", calls));
    Compared compared = Compare(call);
    if (!compared.found.ok()) {
      ++failed;
      continue;
    }
    // Which boot the cache is of is asked twice, and the first time a failure
    // is taken for this one (HeldMountsOfThisBoot).
    if (absl::StrContains(GetFaultState().failed, "boot_id") &&
        !GetFaultState().failed.starts_with("/proc/")) {
      EXPECT_EQ(compared.lines, whole.lines);
      continue;
    }
    EXPECT_GT(compared.found->unread, 0) << GetFaultState().failed;
    ++unread;
    std::erase_if(compared.lines, [](std::string_view line) {
      return absl::StrContains(line, ": could not be read: ");
    });
    EXPECT_THAT(whole.lines, IsSupersetOf(compared.lines));
  }
  EXPECT_GT(failed, 0);
  EXPECT_GT(unread, 0);
}

// What CrashAndChange leaves the rows of: three files and a directory.
constexpr int kGone = 4;

// Each call of the walk fails once, and the repair goes on with what it has:
// the row of each object that is there stays, for the file handles of NFS
// clients.
TEST_F(FsckSourceFaultTest, WhatIsThereKeepsItsRowWhateverFails) {
  ASSERT_THAT(CacheAll(), IsOk());
  ASSERT_THAT(CrashAndChange(), IsOk());
  ASSERT_OK_AND_ASSIGN(CacheFiles before, ReadCache());
  ASSERT_OK_AND_ASSIGN(std::vector<int64_t> rows, Rows());
  ASSERT_THAT(Compare().found, IsOk());
  int calls = GetFaultState().calls;
  Compared repaired = Compare(0, /*repair=*/true);
  ASSERT_THAT(repaired.found, IsOk());
  ASSERT_EQ(repaired.found->deleted_rows, kGone);
  ASSERT_OK_AND_ASSIGN(std::vector<int64_t> there, Rows());
  ASSERT_EQ(there.size() + kGone, rows.size());
  int some_deleted = 0;
  for (int call = 1; call <= calls; ++call) {
    SCOPED_TRACE(absl::StrCat("call ", call, " of ", calls));
    ASSERT_THAT(WriteCache(before), IsOk());
    Compared compared = Compare(call, /*repair=*/true);
    ASSERT_OK_AND_ASSIGN(std::vector<int64_t> left, Rows());
    EXPECT_THAT(left, IsSupersetOf(there)) << GetFaultState().failed;
    if (!compared.found.ok() || !compared.found->rows_stay.empty()) {
      EXPECT_EQ(left, rows) << GetFaultState().failed;
    } else {
      ++some_deleted;
    }
  }
  // Where the handle of one that is gone could not be asked, the others go.
  EXPECT_GE(some_deleted, kGone);
}

// A handle says ESTALE of what the disk cannot read as of what is gone. Only
// that the walk met no error tells them apart.
TEST_F(FsckSourceFaultTest, WhatTheDiskCannotReadKeepsItsRow) {
  ASSERT_THAT(CacheAll(), IsOk());
  ASSERT_THAT(CrashAndChange(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<int64_t> rows, Rows());
  GetFaultState().handles_are_stale = true;
  GetFaultState().unreadable = "capable";
  Compared unread = Compare(0, /*repair=*/true);
  ASSERT_THAT(unread.found, IsOk());
  EXPECT_EQ(unread.found->unread, 1);
  EXPECT_EQ(unread.found->rows_stay, "a part of the source could not be read");
  EXPECT_EQ(unread.found->deleted_rows, 0);
  EXPECT_THAT(Rows(), IsOkAndHolds(rows));
  // What was read is repaired all the same.
  EXPECT_THAT(unread.found->repair, IsOk());
  EXPECT_GT(unread.found->repaired, 0);
  GetFaultState().unreadable = {};
  Compared read = Compare(0, /*repair=*/true);
  ASSERT_THAT(read.found, IsOk());
  EXPECT_EQ(read.found->deleted_rows, kGone);
}

// Each call of the repair fails once, and then the program dies at each: the
// cache is as it was, or all that differed is unknown and the rows of what is
// gone are deleted. Without a sync of the source no row is, and the rest is
// repaired.
TEST_F(FsckSourceFaultTest, ARepairIsWholeOrNone) {
  ASSERT_THAT(CacheAll(), IsOk());
  ASSERT_THAT(CrashAndChange(), IsOk());
  ASSERT_OK_AND_ASSIGN(CacheFiles before, ReadCache());
  ASSERT_OK_AND_ASSIGN(std::vector<int64_t> rows, Rows());
  Compared whole = Compare();
  ASSERT_THAT(whole.found, IsOk());
  int walk = GetFaultState().calls;
  Compared repaired = Compare(0, /*repair=*/true);
  ASSERT_THAT(repaired.found, IsOk());
  ASSERT_THAT(repaired.found->repair, IsOk());
  ASSERT_EQ(repaired.found->repaired, repaired.found->differences);
  int calls = GetFaultState().calls;
  ASSERT_GT(calls, walk);
  EXPECT_THAT(Compare().lines, IsEmpty());
  ASSERT_OK_AND_ASSIGN(std::vector<int64_t> there, Rows());
  ASSERT_EQ(there.size() + kGone, rows.size());
  int failed = 0;
  int unsynced = 0;
  int storage_failed = 0;
  int undone = 0;
  for (int call = walk + 1; call <= calls; ++call) {
    SCOPED_TRACE(absl::StrCat("call ", call, " of ", calls));
    ASSERT_THAT(WriteCache(before), IsOk());
    Compared compared = Compare(call, /*repair=*/true);
    ASSERT_THAT(compared.found, IsOk()) << GetFaultState().failed;
    EXPECT_EQ(compared.lines, whole.lines);
    if (!compared.found->cache_storage.ok()) {
      // The caller deletes it.
      ++storage_failed;
      EXPECT_THAT(compared.found->repair, Not(IsOk()));
      EXPECT_EQ(compared.found->repaired, 0);
      EXPECT_EQ(compared.found->deleted_rows, 0);
    } else if (!compared.found->deletion.ok()) {
      ++unsynced;
      EXPECT_THAT(compared.found->repair, IsOk());
      EXPECT_EQ(compared.found->deleted_rows, 0);
      EXPECT_THAT(Compare().lines, IsEmpty());
      EXPECT_THAT(Rows(), IsOkAndHolds(rows));
    } else if (compared.found->repair.ok()) {
      EXPECT_THAT(Compare().lines, IsEmpty());
      EXPECT_THAT(Rows(), IsOkAndHolds(there));
    } else {
      ++failed;
      EXPECT_EQ(compared.found->repaired, 0);
      EXPECT_EQ(compared.found->deleted_rows, 0);
      EXPECT_EQ(Compare().lines, whole.lines);
      EXPECT_THAT(Rows(), IsOkAndHolds(rows));
    }

    ASSERT_THAT(WriteCache(before), IsOk());
    GetFaultState().dies = true;
    ASSERT_OK_AND_ASSIGN(pid_t child, syscalls::fork());
    if (child == 0) {
      // To come here is not to have come to the call.
      syscalls::_exit(Compare(call, /*repair=*/true).found.ok() ? 1 : 2);
    }
    GetFaultState().dies = false;
    int status = 0;
    ASSERT_THAT(syscalls::waitpid(child, &status, 0), IsOk());
    ASSERT_EQ(status, 0);
    std::vector<std::string> left = Compare().lines;
    EXPECT_THAT(left, AnyOf(IsEmpty(), Eq(whole.lines)));
    if (!left.empty()) ++undone;
    EXPECT_THAT(Rows(), IsOkAndHolds(left.empty() ? there : rows));
  }
  EXPECT_GT(failed, 0);
  // syncfs, and btrfs's start of a commit.
  EXPECT_EQ(unsynced, 2);
  EXPECT_GT(storage_failed, 0);
  EXPECT_GT(undone, 0);
}

// What was not made durable may come back after a power loss in part, and no
// later sync can tell. dcfs goes on with no such cache, and nor may the next.
// The same of rows that cannot be decoded: one that is emptied, and one that is
// deleted.
TEST_F(FsckSourceFaultTest, ARepairOfDamagedRowsIsWholeOrNone) {
  ASSERT_THAT(CacheAll(), IsOk());
  {
    sqlite3::ConnectionFactory factory = {.path = cache_, .vfs_name = ""};
    ASSERT_OK_AND_ASSIGN(sqlite3::Connection db, factory.Open());
    ASSERT_THAT(
        db.ExecScript("UPDATE inodes SET uid = -1 WHERE id = (SELECT inode "
                      "FROM dentries WHERE name = CAST('changed' AS BLOB));"
                      "UPDATE inodes SET fuse_gen = -1 WHERE id = (SELECT "
                      "inode FROM dentries WHERE name = CAST('gone' AS BLOB))"),
        IsOk());
  }
  // The last connection's end took the write-ahead log along.
  ASSERT_OK_AND_ASSIGN(std::string before, ReadFileToString(cache_));
  ASSERT_OK_AND_ASSIGN(std::vector<int64_t> rows, Rows());
  Compared whole = Compare();
  ASSERT_THAT(whole.found, IsOk());
  int walk = GetFaultState().calls;
  Compared repaired = Compare(0, /*repair=*/true);
  ASSERT_THAT(repaired.found, IsOk());
  ASSERT_THAT(repaired.found->repair, IsOk());
  ASSERT_EQ(repaired.found->repaired, repaired.found->differences);
  int calls = GetFaultState().calls;
  EXPECT_THAT(Compare().lines, IsEmpty());
  ASSERT_OK_AND_ASSIGN(std::vector<int64_t> there, Rows());
  ASSERT_EQ(there.size() + 1, rows.size());
  int failed = 0;
  for (int call = walk + 1; call <= calls; ++call) {
    SCOPED_TRACE(absl::StrCat("call ", call, " of ", calls));
    ASSERT_THAT(WriteCache({{"", before}, {"-wal", ""}}), IsOk());
    Compared compared = Compare(call, /*repair=*/true);
    ASSERT_THAT(compared.found, IsOk()) << GetFaultState().failed;
    // The caller deletes it.
    if (!compared.found->cache_storage.ok()) continue;
    if (compared.found->repair.ok()) {
      EXPECT_THAT(Rows(), IsOkAndHolds(there));
      EXPECT_THAT(Compare().lines, IsEmpty());
    } else {
      ++failed;
      EXPECT_EQ(compared.found->repaired, 0);
      EXPECT_THAT(Rows(), IsOkAndHolds(rows));
      EXPECT_EQ(Compare().lines, whole.lines);
    }
  }
  EXPECT_GT(failed, 0);
}

// Damage that no row shows is no difference that a repair cures.
TEST_F(FsckSourceFaultTest, DamageThatIsInNoRowIsNotRepaired) {
  ASSERT_THAT(CacheAll(), IsOk());
  GetFaultState().finds_damage = "SELECT name FROM xattrs";
  Compared compared = Compare(0, /*repair=*/true);
  ASSERT_THAT(compared.found, IsOk());
  EXPECT_THAT(GetFaultState().finds_damage, IsEmpty());
  EXPECT_EQ(compared.found->differences, 1);
  EXPECT_EQ(compared.found->repairable, 0);
  EXPECT_EQ(compared.found->repaired, 0);
}

// What the repair syncs before its own transaction: the log, written over.
constexpr int kSyncsOfTheLog = 1;

// The log cannot be put on the disk, so the repair takes nothing from it, and
// changes nothing. It may be tried again.
// No proof: it is which file is left, by fsck.dcfs as it runs.
TEST_F(FsckSourceFaultTest, ACacheWhoseLogCannotBeSyncedIsKept) {
  ASSERT_THAT(CacheAll(), IsOk());
  ASSERT_THAT(CrashAndChange(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<int64_t> rows, Rows());
  GetFaultState().cache_syncs_left = 0;
  EXPECT_EQ(Fsck(), kFsckUncorrected | kFsckOperational);
  GetFaultState().cache_syncs_left = std::nullopt;
  EXPECT_THAT(Rows(), IsOkAndHolds(rows));
  EXPECT_EQ(Fsck(), kFsckCorrected);
}

TEST_F(FsckSourceFaultTest, ACacheWhoseDiskFailsIsDeleted) {
  ASSERT_THAT(CacheAll(), IsOk());
  ASSERT_THAT(CrashAndChange(), IsOk());
  GetFaultState().cache_syncs_left = kSyncsOfTheLog;
  EXPECT_EQ(Fsck(), kFsckCorrected | kFsckOperational);
  for (std::string_view suffix : {"", "-wal", "-shm"}) {
    EXPECT_THAT(BackingFstatat(DirFd::kCwd, absl::StrCat(cache_, suffix), 0),
                StatusIs(absl::StatusCode::kNotFound))
        << suffix;
  }
}

// Such a time is said as the source has it. dcfs never records one.
// Then the check says so, and that is left to the administrator.
TEST_F(FsckSourceFaultTest, ACacheWhoseDiskFailsMayNotBeDeletable) {
  ASSERT_THAT(CacheAll(), IsOk());
  ASSERT_THAT(CrashAndChange(), IsOk());
  // A directory that names can be added to alone (chattr +a).
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor dir,
      BackingOpenat(DirFd::kCwd, root_, O_RDONLY | O_DIRECTORY));
  int only_grows = FS_APPEND_FL;
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(dir, &only_grows), IsOk());
  GetFaultState().cache_syncs_left = kSyncsOfTheLog;
  EXPECT_EQ(Fsck(), kFsckUncorrected | kFsckOperational);
  int as_before = 0;
  ASSERT_THAT(BackingIoctl<FS_IOC_SETFLAGS>(dir, &as_before), IsOk());
  EXPECT_THAT(BackingFstatat(DirFd::kCwd, cache_, 0), IsOk());
}

// A power loss could bring back what is gone: its rows stay, and the rest is
// repaired.
TEST_F(FsckSourceFaultTest, ASourceThatCannotBeSyncedKeepsItsRows) {
  ASSERT_THAT(CacheAll(), IsOk());
  ASSERT_THAT(CrashAndChange(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<int64_t> rows, Rows());
  GetFaultState().source_syncs_fail = true;
  EXPECT_EQ(Fsck(), kFsckCorrected | kFsckOperational);
  EXPECT_THAT(Rows(), IsOkAndHolds(rows));
  GetFaultState().source_syncs_fail = false;
  // Only the rows are left to do, which are no difference.
  EXPECT_EQ(Fsck(), kFsckOk);
  ASSERT_OK_AND_ASSIGN(std::vector<int64_t> left, Rows());
  EXPECT_EQ(left.size() + kGone, rows.size());
}

// Then "." and ".." are alike in any directory, and no sign of a whole
// filesystem, below which no link is.
TEST_F(FsckSourceFaultTest, ListingsWithoutNumbersKeepTheRows) {
  src_ += "/d";
  ASSERT_THAT(Mkdir(src_ + "/d"), IsOk());
  ASSERT_THAT(CacheAll(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<int64_t> rows, Rows());
  ASSERT_THAT(syscalls::unlink(src_ + "/f"), IsOk());
  GetFaultState().listings_have_no_numbers = true;
  Compared compared = Compare(0, /*repair=*/true);
  ASSERT_THAT(compared.found, IsOk());
  EXPECT_EQ(compared.found->nameless_rows, 1);
  EXPECT_THAT(compared.found->rows_stay, HasSubstr("only a directory"));
  EXPECT_THAT(Rows(), IsOkAndHolds(rows));
}

TEST_F(FsckSourceFaultTest, ATimeThatIsNoneIsADifference) {
  ASSERT_THAT(CacheAll(), IsOk());
  GetFaultState().mtime_is_no_time = true;
  Compared compared = Compare();
  ASSERT_THAT(compared.found, IsOk());
  EXPECT_THAT(compared.lines, Not(IsEmpty()));
  EXPECT_THAT(compared.lines, Each(HasSubstr(", not a time (")));
}

// A directory that may be a case-insensitive one, of which the cache would have
// a stub: only its flags say. On a tmpfs, as btrfs has none and is not asked.
TEST_F(FsckSourceFaultTest, ADirectoryWhoseFlagsCannotBeReadIsNoDifference) {
  src_ = root_ + "/tmpfs";
  ASSERT_THAT(Mkdir(src_), IsOk());
  ASSERT_THAT(BackingMount("tmpfs", src_, "tmpfs", 0, nullptr), IsOk());
  ASSERT_THAT(Mkdir(src_ + "/d"), IsOk());
  ASSERT_THAT(CacheAll(), IsOk());
  Compared whole = Compare();
  ASSERT_THAT(whole.found, IsOk());
  EXPECT_THAT(whole.lines, IsEmpty());

  int calls = GetFaultState().calls;
  int unread = 0;
  for (int call = 1; call <= calls; ++call) {
    Compared compared = Compare(call);
    if (!compared.found.ok() || compared.found->unread == 0 ||
        !absl::StrContains(compared.lines.front(), "FS_IOC_GETFLAGS")) {
      continue;
    }
    EXPECT_THAT(compared.lines,
                ElementsAre(HasSubstr("d: could not be read: ")));
    ++unread;
  }
  EXPECT_GT(unread, 0);
  dcfs_ = nullptr;
  EXPECT_THAT(BackingUmount2(src_, 0), IsOk());
}

// dcfs has no inode number for the stub of such a subvolume.
TEST_F(FsckSourceFaultTest, ASubvolumeWhoseIdIsTooLargeCannotBeRead) {
  ASSERT_THAT(CacheAll(), IsOk());
  GetFaultState().tree_ids_too_large = true;
  Compared compared = Compare();
  ASSERT_THAT(compared.found, IsOk());
  EXPECT_EQ(compared.found->unread, 1);
  EXPECT_THAT(compared.lines,
              ElementsAre(HasSubstr("subvolume: could not be read: ")));
}

}  // namespace
}  // namespace dcfs
