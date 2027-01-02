// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The cache database's share of io_counts.h: a shim over each VFS of SQLite
// that the daemon opens a database by (Install), which counts what SQLite asks
// of its files (xRead, xWrite, xSync, xTruncate) and mutes the libc counting of
// the calls the real VFS makes to do it, so that the backing's counts are not
// SQLite's. They are registered before main, only in the testonly checking
// daemon (this file is linked with the --wrap list, dcfs/BUILD.bazel).
#include <sqlite3.h>

#include <cstddef>
#include <span>

#include "absl/base/nullability.h"
#include "bedrock/span_of.h"
#include "dcfs/testonly/io_counts.h"
#include "dcfs/testonly/io_counts_internal.h"

namespace dcfs {
namespace {

// A file of the shim: the real VFS's file follows it in memory.
struct CountedFile {
  sqlite3_file base;
  sqlite3_file *real;
};

// The VFS that `shim` counts for.
sqlite3_vfs *absl_nonnull RealVfs(const sqlite3_vfs *absl_nonnull shim) {
  return static_cast<sqlite3_vfs *>(shim->pAppData);
}

sqlite3_file *Real(sqlite3_file *file) {
  return reinterpret_cast<CountedFile *>(file)->real;
}

int Close(sqlite3_file *file) {
  IoCountsMute mute;
  CountedFile *counted = reinterpret_cast<CountedFile *>(file);
  int rc = counted->real->pMethods->xClose(counted->real);
  if (rc == SQLITE_OK) {
    counted->base.pMethods = nullptr;
  }
  return rc;
}

int Read(sqlite3_file *file, void *buffer, int amount, sqlite3_int64 offset) {
  IoCountsMute mute;
  IoCountCacheRead(amount);
  return Real(file)->pMethods->xRead(Real(file), buffer, amount, offset);
}

int Write(sqlite3_file *file, const void *buffer, int amount,
          sqlite3_int64 offset) {
  IoCountsMute mute;
  IoCountCacheWrite(amount);
  return Real(file)->pMethods->xWrite(Real(file), buffer, amount, offset);
}

int Truncate(sqlite3_file *file, sqlite3_int64 size) {
  IoCountsMute mute;
  IoCountCacheResize();
  return Real(file)->pMethods->xTruncate(Real(file), size);
}

int Sync(sqlite3_file *file, int flags) {
  IoCountsMute mute;
  IoCountCacheSync();
  return Real(file)->pMethods->xSync(Real(file), flags);
}

int FileSize(sqlite3_file *file, sqlite3_int64 *size) {
  IoCountsMute mute;
  return Real(file)->pMethods->xFileSize(Real(file), size);
}

int Lock(sqlite3_file *file, int level) {
  IoCountsMute mute;
  return Real(file)->pMethods->xLock(Real(file), level);
}

int Unlock(sqlite3_file *file, int level) {
  IoCountsMute mute;
  return Real(file)->pMethods->xUnlock(Real(file), level);
}

int CheckReservedLock(sqlite3_file *file, int *result) {
  IoCountsMute mute;
  return Real(file)->pMethods->xCheckReservedLock(Real(file), result);
}

int FileControl(sqlite3_file *file, int op, void *argument) {
  IoCountsMute mute;
  return Real(file)->pMethods->xFileControl(Real(file), op, argument);
}

int SectorSize(sqlite3_file *file) {
  return Real(file)->pMethods->xSectorSize(Real(file));
}

int DeviceCharacteristics(sqlite3_file *file) {
  return Real(file)->pMethods->xDeviceCharacteristics(Real(file));
}

int ShmMap(sqlite3_file *file, int page, int size, int extend,
           void volatile **mapped) {
  IoCountsMute mute;
  return Real(file)->pMethods->xShmMap(Real(file), page, size, extend, mapped);
}

int ShmLock(sqlite3_file *file, int offset, int count, int flags) {
  IoCountsMute mute;
  return Real(file)->pMethods->xShmLock(Real(file), offset, count, flags);
}

void ShmBarrier(sqlite3_file *file) {
  Real(file)->pMethods->xShmBarrier(Real(file));
}

int ShmUnmap(sqlite3_file *file, int remove) {
  IoCountsMute mute;
  return Real(file)->pMethods->xShmUnmap(Real(file), remove);
}

int Fetch(sqlite3_file *file, sqlite3_int64 offset, int amount, void **page) {
  IoCountsMute mute;
  return Real(file)->pMethods->xFetch(Real(file), offset, amount, page);
}

int Unfetch(sqlite3_file *file, sqlite3_int64 offset, void *page) {
  IoCountsMute mute;
  return Real(file)->pMethods->xUnfetch(Real(file), offset, page);
}

const sqlite3_io_methods kMethods = {
    .iVersion = 3,
    .xClose = Close,
    .xRead = Read,
    .xWrite = Write,
    .xTruncate = Truncate,
    .xSync = Sync,
    .xFileSize = FileSize,
    .xLock = Lock,
    .xUnlock = Unlock,
    .xCheckReservedLock = CheckReservedLock,
    .xFileControl = FileControl,
    .xSectorSize = SectorSize,
    .xDeviceCharacteristics = DeviceCharacteristics,
    .xShmMap = ShmMap,
    .xShmLock = ShmLock,
    .xShmBarrier = ShmBarrier,
    .xShmUnmap = ShmUnmap,
    .xFetch = Fetch,
    .xUnfetch = Unfetch,
};

// A template over SQLite's file name type, which the xOpen signature fixes as
// `const char *` and this code only passes on.
template <typename FileName>
int Open(sqlite3_vfs *vfs, FileName name, sqlite3_file *file, int flags,
         int *out_flags) {
  IoCountsMute mute;
  sqlite3_vfs *real = RealVfs(vfs);
  CountedFile *counted = reinterpret_cast<CountedFile *>(file);
  // SQLite hands over the shim's szOsFile bytes (Install).
  std::span<char> room =
      SpanOf(reinterpret_cast<char *>(file),
             sizeof(CountedFile) + static_cast<size_t>(real->szOsFile));
  void *after_counted = room.subspan(sizeof(CountedFile)).data();
  counted->real = static_cast<sqlite3_file *>(after_counted);
  counted->base.pMethods = nullptr;
  int rc = real->xOpen(real, name, counted->real, flags, out_flags);
  if (rc == SQLITE_OK) {
    counted->base.pMethods = &kMethods;
  }
  return rc;
}

// Deleting a file may sync its directory (synchronous=EXTRA): SQLite's, not the
// backing's.
template <typename FileName>
int Delete(sqlite3_vfs *vfs, FileName name, int sync_directory) {
  IoCountsMute mute;
  return RealVfs(vfs)->xDelete(RealVfs(vfs), name, sync_directory);
}

// Registers `shim` under the name of `real`, which it counts for, in front of
// it.
void Count(sqlite3_vfs *absl_nullable real, bool is_default,
           sqlite3_vfs &shim) {
  if (real == nullptr) {
    return;
  }
  shim = *real;
  shim.pNext = nullptr;
  shim.pAppData = real;
  shim.szOsFile = static_cast<int>(sizeof(CountedFile)) + real->szOsFile;
  shim.xOpen = Open<sqlite3_filename>;
  shim.xDelete = Delete<sqlite3_filename>;
  sqlite3_vfs_register(&shim, is_default ? 1 : 0);
}

// Installs the shims before main: for the default VFS, and for the one that
// bedrock's Database names. This runs sqlite3_initialize (sqlite3_vfs_find)
// before main, so a sqlite3_config of dcfs would fail in this daemon only. A
// constructor, since the daemon's main is the shipped one, which knows no shim.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wglobal-constructors"
[[gnu::constructor]] void Install();
#pragma clang diagnostic pop
void Install() {
  static sqlite3_vfs default_shim;
  static sqlite3_vfs exclusive_shim;
  Count(sqlite3_vfs_find(nullptr), /*is_default=*/true, default_shim);
  Count(sqlite3_vfs_find("unix-excl"), /*is_default=*/false, exclusive_shim);
}

}  // namespace
}  // namespace dcfs
