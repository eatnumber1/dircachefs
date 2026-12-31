// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a start reads of its source and records of the root, for the proof of
// the sync that a fresh database owes (harness_owed_sync.cc), beside the calls
// that make changes durable (durable_stubs.cc). Each answers with any failure,
// or with a source that has nothing the proof looks at.
#include <linux/fs.h>
#include <linux/stat.h>
#include <sys/statfs.h>
#include <sys/utsname.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/sqlite.h"
#include "dcfs/backing.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/context.h"
#include "dcfs/device_id.h"
#include "dcfs/file_handle.h"
#include "dcfs/ioctl_allowing_o_path.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "tools/parser_proof/durable_ghost.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {

absl::StatusOr<IdentifiedSource> IdentifySource(const FileDescriptor &) {
  if (Either("identify")) return AnyErrno();
  return IdentifiedSource{};
}

}  // namespace dcfs

namespace bedrock {

absl::StatusOr<struct statfs> BackingFstatfs(const FileDescriptor &) {
  if (dcfs::Either("fstatfs")) return dcfs::AnyErrno();
  struct statfs any = {};
  return any;
}

}  // namespace bedrock

namespace dcfs {

// The choices are the ghost's, whatever the type, and of the others those that
// ask the source for the least.
BackingFilesystem BackingFilesystemFor(int64_t, std::string_view) {
  return {.syncfs_fails_when_stopped = g_durable.syncfs_says_stopped,
          .has_casefold_directories = g_durable.has_casefold_directories,
          .has_generations = false,
          .sync_scheme = g_durable.scheme,
          .syncfs_leaves_commits = g_durable.syncfs_leaves_commits,
          .has_own_choices = Either("own-choices")};
}
// None: nothing here reads the list.
absl::StatusOr<std::vector<std::string>> UnsupportedXattrs(
    const BackingFilesystem &, const FileDescriptor &) {
  if (Either("unsupported-xattrs")) return AnyErrno();
  return std::vector<std::string>();
}
void AskHowToSync(int64_t, const FileDescriptor &, BackingFilesystem &) {}
// A line of the log.
// NOLINTNEXTLINE(modernize-use-string-view): the type the program calls it by
std::string GenericWayWarning(int64_t) { return {}; }

absl::StatusOr<FileHandle> FileHandle::FromFd(const FileDescriptor &) {
  if (Either("handle")) return AnyErrno();
  return FileHandle{};
}

template <>
absl::Status IoctlAllowingOPath<FS_IOC_GETFLAGS>(const FileDescriptor &,
                                                 int *absl_nonnull arg) {
  if (Either("flags")) return AnyErrno();
  *arg = g_durable.flags;
  if ((g_durable.flags & FS_CASEFOLD_FL) != 0) {
    g_durable.told_of_unkept_names = true;
  }
  return absl::OkStatus();
}

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`.
absl::StatusOr<struct utsname> AnyUname() __asm__(
    "_ZN7bedrock8syscalls5unameEv");
absl::StatusOr<struct utsname> AnyUname() {
  if (Either("uname")) return AnyErrno();
  struct utsname any = {};
  return any;
}
absl::StatusOr<uint32_t> AnyMountFlags(uint64_t) __asm__(
    "_ZN7bedrock8syscalls18statmount_sb_flagsEm");
absl::StatusOr<uint32_t> AnyMountFlags(uint64_t) {
  if (Either("statmount")) return AnyErrno();
  return Any32("superblock-flags");
}

// BEGIN, `body` and COMMIT; what the body did is undone if it or the COMMIT
// fails. The debt is cleared on the disk only by a commit that is synced.
absl::Status
AnyTransaction(sqlite3::Connection &, absl::FunctionRef<absl::Status()> body, sqlite3::Durability) __asm__(
    "_ZN7bedrock7sqlite310Connection11TransactionEN4absl12lts_2026081711"
    "FunctionRefIFNS3_6StatusEvEEENS0_10DurabilityE");
absl::Status AnyTransaction(sqlite3::Connection &,
                            absl::FunctionRef<absl::Status()> body,
                            sqlite3::Durability durability) {
  DurableGhost &g = g_durable;
  if (Either("begin")) return AnyErrno();
  bool owed = g.owed;
  bool recorded = g.recorded;
  absl::Status status = body();
  if (status.ok() && Either("commit")) status = AnyErrno();
  if (!status.ok()) {
    g.owed = owed;
    g.recorded = recorded;
    return status;
  }
  if (owed && !g.owed) {
    Check(durability == sqlite3::Durability::kSync, "debt-cleared-not-synced");
  }
  return absl::OkStatus();
}
// NOLINTEND(misc-use-internal-linkage)

absl::StatusOr<bool> GetSyncOwed(sqlite3::Connection &) {
  if (Either("get-owed")) return AnyErrno();
  return g_durable.owed;
}

absl::Status SetSyncOwed(sqlite3::Connection &, bool owed) {
  Check(!owed, "debt-made");
  g_durable.debt_cleared_as_durable = g_durable.durable;
  if (Either("set-owed")) return AnyErrno();
  g_durable.owed = owed;
  return absl::OkStatus();
}

// The first things that a start records.
absl::Status UpsertRoot(Context &, CacheFill, const FileHandle &,
                        const struct statx &, uint64_t) {
  Check(!g_durable.owed, "recorded-while-owed");
  if (Either("root")) return AnyErrno();
  g_durable.recorded = true;
  return absl::OkStatus();
}
absl::Status EnsureDirectory(Context &, InodeId) {
  Check(!g_durable.owed, "recorded-while-owed");
  if (Either("directory")) return AnyErrno();
  g_durable.recorded = true;
  return absl::OkStatus();
}

}  // namespace dcfs
