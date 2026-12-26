// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What kernel_facts_btrfs_subvol_test.cc and
// kernel_facts_btrfs_subvol_reads_test.cc share: btrfs file handles, the
// subvolumes a test makes, and a SOURCE on vdb read through a clone made as
// dcfs makes it. Kernel citations are path:symbol in Linux v6.18.
#ifndef TEST_QEMU_GUEST_KERNEL_FACTS_BTRFS_SUBVOL_H_
#define TEST_QEMU_GUEST_KERNEL_FACTS_BTRFS_SUBVOL_H_

#include <fcntl.h>
#include <linux/btrfs.h>
#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/ioctl_named_requests.h"  // IWYU pragma: keep
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/source_clone.h"

namespace dcfs {

using SubvolInfo = struct btrfs_ioctl_get_subvol_info_args;

// The handle's size is at most MAX_HANDLE_SZ (name_to_handle_at(2)).
inline constexpr size_t kMaxHandleBytes = 128;
// include/linux/exportfs.h:fid_type, which is not UAPI: a btrfs handle of
// objectid, root objectid and generation, 20 bytes
// (fs/btrfs/export.c:BTRFS_FID_SIZE_NON_CONNECTABLE, in 32-bit words).
inline constexpr int kFileidBtrfsWithoutParent = 0x4d;
inline constexpr uint32_t kBtrfsFidBytes = 20;
// Where fs/btrfs/export.h:struct btrfs_fid (packed) keeps its fields.
inline constexpr size_t kFidObjectid = 0;
inline constexpr size_t kFidRootObjectid = 8;
inline constexpr size_t kFidGeneration = 16;

// A file handle of at most kMaxHandleBytes bytes.
class Handle {
 public:
  Handle() { get().handle_bytes = kMaxHandleBytes; }

  // A btrfs handle with no parent, built from its fields: what dcfs will
  // build from a subvolume nodeid (objectid 256, generation 0).
  static Handle Btrfs(uint64_t objectid, uint64_t root, uint32_t generation) {
    Handle handle;
    handle.get().handle_bytes = kBtrfsFidBytes;
    handle.get().handle_type = kFileidBtrfsWithoutParent;
    handle.Put(kFidObjectid, objectid);
    handle.Put(kFidRootObjectid, root);
    handle.Put(kFidGeneration, generation);
    return handle;
  }

  file_handle &get() {
    return *reinterpret_cast<file_handle *>(&buffer_.front());
  }
  const file_handle &get() const {
    return *reinterpret_cast<const file_handle *>(&buffer_.front());
  }
  uint64_t objectid() const { return At<uint64_t>(kFidObjectid); }
  uint64_t root() const { return At<uint64_t>(kFidRootObjectid); }
  uint32_t generation() const { return At<uint32_t>(kFidGeneration); }

 private:
  static constexpr size_t kBytesAt = offsetof(file_handle, f_handle);

  template <typename T>
  T At(size_t offset) const {
    std::array<unsigned char, sizeof(T)> bytes = {};
    std::ranges::copy(std::span(buffer_).subspan(kBytesAt + offset, sizeof(T)),
                      bytes.begin());
    return std::bit_cast<T>(bytes);
  }
  template <typename T>
  void Put(size_t offset, T value) {
    auto bytes = std::bit_cast<std::array<unsigned char, sizeof(T)>>(value);
    absl::c_copy(bytes, std::span(buffer_).subspan(kBytesAt + offset).begin());
  }

  alignas(file_handle)
      std::array<unsigned char, sizeof(file_handle) + kMaxHandleBytes> buffer_ =
          {};
};

// The handle of `path` under `dir` (name_to_handle_at(2), flags 0).
inline absl::StatusOr<Handle> HandleOf(DirFd dir, std::string_view path) {
  Handle handle;
  int mount_id = 0;
  RETURN_IF_ERROR(BackingNameToHandleAt(dir, path, handle.get(), mount_id));
  return handle;
}

// The errno of open_by_handle_at(2) of `handle` on `mount`, 0 when it opens.
inline int OpenErrno(const FileDescriptor &mount, const Handle &handle) {
  return StatusToErrno(
      BackingOpenByHandleAt(mount, handle.get(), O_RDONLY).status());
}

inline absl::StatusOr<struct stat> StatAt(DirFd dir, std::string_view path) {
  return BackingFstatat(dir, path, AT_SYMLINK_NOFOLLOW);
}

// BTRFS_IOC_GET_SUBVOL_INFO on `fd`: the subvolume the inode is in
// (fs/btrfs/ioctl.c:btrfs_ioctl_get_subvol_info).
inline absl::StatusOr<SubvolInfo> InfoOf(const FileDescriptor &fd) {
  SubvolInfo info = {};
  RETURN_IF_ERROR(BackingIoctl<BTRFS_IOC_GET_SUBVOL_INFO>(fd, &info).status());
  return info;
}

// Copies `name` into an ioctl's fixed name field, keeping its last byte the
// NUL that ends it (the names here are a few bytes long).
template <typename Args>
void SetName(Args &args, std::string_view name) {
  name.copy(args.name, sizeof(args.name) - 1);
}

inline absl::StatusOr<FileDescriptor> OpenDirectory(std::string_view path) {
  return BackingOpenat(DirFd::kCwd, path, O_RDONLY | O_DIRECTORY);
}

// The subvolumes a test made in the host, which it deletes again in TearDown,
// the last made first, so that a nested one goes before its parent.
class MadeSubvolumes {
 public:
  // An empty subvolume `name` in the directory `dir`
  // (fs/btrfs/ioctl.c:btrfs_ioctl_snap_create, create_subvol).
  absl::Status Create(std::string_view dir, std::string_view name) {
    struct btrfs_ioctl_vol_args args = {};
    SetName(args, name);
    ASSIGN_OR_RETURN(FileDescriptor at, OpenDirectory(dir));
    RETURN_IF_ERROR(BackingIoctl<BTRFS_IOC_SUBVOL_CREATE>(at, &args).status());
    made_.emplace_back(dir, name);
    return absl::OkStatus();
  }

  // A writable snapshot `name` in `dir` of the subvolume at `source`
  // (fs/btrfs/ioctl.c:btrfs_ioctl_snap_create_v2).
  absl::Status Snapshot(std::string_view source, std::string_view dir,
                        std::string_view name) {
    struct btrfs_ioctl_vol_args_v2 args = {};
    SetName(args, name);
    ASSIGN_OR_RETURN(FileDescriptor from, OpenDirectory(source));
    ASSIGN_OR_RETURN(FileDescriptor at, OpenDirectory(dir));
    RETURN_IF_ERROR(BackingIoctl<BTRFS_IOC_SNAP_CREATE_V2>(
                        at, {.args = args, .named = from})
                        .status());
    made_.emplace_back(dir, name);
    return absl::OkStatus();
  }

  // Deletes the subvolume `name` in `dir` (BTRFS_IOC_SNAP_DESTROY,
  // fs/btrfs/ioctl.c:btrfs_ioctl_snap_destroy), and forgets it.
  absl::Status Delete(std::string_view dir, std::string_view name) {
    RETURN_IF_ERROR(Destroy(dir, name));
    Forget(dir, name);
    return absl::OkStatus();
  }

  // Forgets `name` in `dir`, which the test deleted some other way.
  void Forget(std::string_view dir, std::string_view name) {
    std::erase(made_, std::pair<std::string, std::string>(dir, name));
  }

  void DeleteAll() {
    while (!made_.empty()) {
      auto [dir, name] = std::move(made_.back());
      made_.pop_back();
      EXPECT_THAT(Destroy(dir, name), ::absl_testing::IsOk())
          << dir << "/" << name;
    }
  }

 private:
  static absl::Status Destroy(std::string_view dir, std::string_view name) {
    struct btrfs_ioctl_vol_args args = {};
    SetName(args, name);
    ASSIGN_OR_RETURN(FileDescriptor at, OpenDirectory(dir));
    return BackingIoctl<BTRFS_IOC_SNAP_DESTROY>(at, &args).status();
  }

  std::vector<std::pair<std::string, std::string>> made_;
};

class SubvolFactsTest : public ::testing::Test {
 protected:
  // The test's directory on vdb holds src/, SOURCE, read through `root_`.
  void SetUp() override;

  // No mount is made below base_, so RemoveAll removes only directories.
  void TearDown() override;

  std::string Src() const { return absl::StrCat(base_, "/src"); }
  std::string InSrc(std::string_view path) const {
    return absl::StrCat(Src(), "/", path);
  }

  // In SOURCE: the subvolume `a` holding a file and the subvolume `b`, and
  // `snap`, a snapshot of `a`.
  absl::Status MakeSnapshotOfANest() {
    RETURN_IF_ERROR(subvolumes_.Create(Src(), "a"));
    RETURN_IF_ERROR(subvolumes_.Create(InSrc("a"), "b"));
    RETURN_IF_ERROR(WriteFile(InSrc("a/file")));
    return subvolumes_.Snapshot(InSrc("a"), Src(), "snap");
  }

  std::string base_;
  FileDescriptor clone_;
  FileDescriptor root_;
  MadeSubvolumes subvolumes_;
};

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_KERNEL_FACTS_BTRFS_SUBVOL_H_
