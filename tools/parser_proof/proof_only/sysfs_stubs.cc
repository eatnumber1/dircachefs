// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The system calls of dcfs/disk_counters.cc, for the proof of it: they read the
// sysfs of sysfs_ghost.h, and the one that the ghost names fails. Trusted: that
// the kernel's sysfs is laid out so (Documentation/ABI/stable/sysfs-block, and
// the tests of `dcfs stats` in guests, which have real disks).
#include <fcntl.h>
#include <sys/types.h>

#include <array>
#include <bit>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/sysfs_ghost.h"

namespace dcfs {

SysfsGhost g_sysfs = {};

namespace {

// What a descriptor is of: a file of a device's directory, or the btrfs's.
enum class File : uint8_t {
  kDirectory,
  kPartition,
  kSlaves,
  kNumber,
  kCounters,
  kMembers,
  kCount
};

struct Opened {
  size_t block = 0;
  File file = File::kDirectory;
  // How far the directory has been listed.
  int listed = 0;
};
constexpr size_t kMostOpen = 64;  // chosen: more than one run opens
// By the descriptors' numbers. Named proof_ so that llvm-extract keeps its
// definition (crux.bzl).
extern std::array<Opened, kMostOpen> g_opened __asm__("proof_opened");
std::array<Opened, kMostOpen> g_opened = {};

Opened &Of(const FileDescriptor &fd) {
  return g_opened[static_cast<size_t>(*reinterpret_cast<const int *>(&fd))];
}

FileDescriptor Open(size_t block, File file) {
  g_opened[static_cast<size_t>(g_sysfs.numbers)] = {.block = block,
                                                    .file = file};
  FileDescriptor fd;
  *reinterpret_cast<int *>(&fd) = g_sysfs.numbers;
  ++g_sysfs.numbers;
  ++g_sysfs.open;
  return fd;
}

bool Fails() { return ++g_sysfs.calls == g_sysfs.fails_at; }

absl::Status Failure() { return ErrnoToStatus(g_sysfs.error, ""); }

// Takes `prefix` from the front of `text`, if it is there.
bool Takes(std::string_view &text, std::string_view prefix) {
  if (!text.starts_with(prefix)) return false;
  text.remove_prefix(prefix.size());
  return true;
}

// The device whose `member` is `text`.
std::optional<size_t> Find(std::string_view text,
                           std::string_view BlockDevice::*member) {
  for (size_t i = 0; i < kBlocks; ++i) {
    std::string_view has = kSysfs[i].*member;
    if (has.ends_with('\n')) has.remove_suffix(1);
    if (text == has) return i;
  }
  return std::nullopt;
}

size_t WholeOf(size_t block) {
  return kSysfs[block].is_partition ? static_cast<size_t>(Block::kSda) : block;
}

// The file `name` of a device's directory.
std::optional<FileDescriptor> OpenIn(size_t block, std::string_view name) {
  const BlockDevice &device = kSysfs[block];
  if (name == "dev") return Open(block, File::kNumber);
  if (name == "stat") return Open(block, File::kCounters);
  if (name == "partition" && device.is_partition) {
    return Open(block, File::kPartition);
  }
  if (name == ".." && device.is_partition) {
    return Open(WholeOf(block), File::kDirectory);
  }
  if (name == "slaves" && device.has_slaves) return Open(block, File::kSlaves);
  if (!Takes(name, "slaves/")) return std::nullopt;
  std::optional<size_t> below = Find(name, &BlockDevice::name);
  if (!below.has_value()) return std::nullopt;
  return Open(*below, File::kDirectory);
}

// A path from the root.
std::optional<FileDescriptor> OpenPath(std::string_view path) {
  std::optional<size_t> found;
  if (Takes(path, "/sys/dev/block/")) {
    found = Find(path, &BlockDevice::number);
  } else if (Takes(path, "/sys/fs/btrfs/") && Takes(path, kBtrfs) &&
             Takes(path, "/devices")) {
    if (path.empty()) return Open(0, File::kMembers);
    if (Takes(path, "/")) found = Find(path, &BlockDevice::name);
  }
  if (!found.has_value()) return std::nullopt;
  return Open(*found, File::kDirectory);
}

// The names of a directory, "." and ".." among them, in two parts.
std::string_view NameOf(const Opened &opened, size_t i) {
  if (opened.file == File::kMembers) {
    return i < kBtrfsMembers.size()
               ? kSysfs[static_cast<size_t>(kBtrfsMembers[i])].name
               : std::string_view();
  }
  const BlockDevice &device = kSysfs[opened.block];
  return i < device.made_of ? kSysfs[static_cast<size_t>(device.slaves[i])].name
                            : std::string_view();
}

// One record of getdents64(2) at `at`, which goes past it.
void Write(std::span<char> buffer, size_t &at, std::string_view name) {
  // include/linux/dirent.h: struct linux_dirent64
  constexpr size_t kReclenAt = 16;
  // include/linux/dirent.h: struct linux_dirent64
  constexpr size_t kNameAt = 19;
  auto length = static_cast<uint16_t>(kNameAt + name.size() + 1);
  std::span<char> record = buffer.subspan(at, length);
  absl::c_fill(record, '\0');
  absl::c_copy(std::bit_cast<std::array<char, sizeof(length)>>(length),
               record.subspan(kReclenAt).begin());
  absl::c_copy(name, record.subspan(kNameAt).begin());
  at += length;
}

}  // namespace

// The linker resolves this name, as the symbol it overrides.
// NOLINTBEGIN(misc-use-internal-linkage)
absl::Status CloseSysfs(int *absl_nonnull fd) __asm__(
    "_ZN7bedrock8syscalls5closeEONS_14FileDescriptorE");
absl::Status CloseSysfs(int *absl_nonnull fd) {
  if (*fd >= 0) --g_sysfs.open;
  *fd = -1;
  return absl::OkStatus();
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs

namespace bedrock {

using dcfs::Check;
using dcfs::File;
using dcfs::g_sysfs;

absl::StatusOr<FileDescriptor> BackingOpenat(DirFd dirfd,
                                             std::string_view pathname,
                                             int flags, mode_t) {
  if (dcfs::Fails()) {
    g_sysfs.may_be_none = pathname == "partition" || pathname == "slaves" ||
                          pathname.ends_with("/devices");
    return dcfs::Failure();
  }
  Check((flags & O_ACCMODE) == O_RDONLY, "opened-to-write");
  std::optional<FileDescriptor> fd;
  if (pathname.starts_with('/')) {
    fd = dcfs::OpenPath(pathname);
  } else {
    const dcfs::Opened &in = dcfs::Of(*dirfd.descriptor());
    Check(in.file == File::kDirectory, "in-no-directory");
    fd = dcfs::OpenIn(in.block, pathname);
  }
  if (!fd.has_value()) return ErrnoToStatus(ENOENT, "");
  return *std::move(fd);
}

absl::StatusOr<ssize_t> BackingGetdents64(const FileDescriptor &fd,
                                          void *absl_nonnull dirp,
                                          size_t count) {
  if (dcfs::Fails()) return dcfs::Failure();
  dcfs::Opened &opened = dcfs::Of(fd);
  Check(opened.file == File::kSlaves || opened.file == File::kMembers,
        "lists-no-directory");
  std::span<char> buffer = SpanOf<char>(static_cast<char *>(dirp), count);
  size_t at = 0;
  // Two names and two, and then the end.
  if (opened.listed == 0) {
    dcfs::Write(buffer, at, ".");
    dcfs::Write(buffer, at, "..");
  }
  constexpr size_t kInOne = 2;
  size_t first = static_cast<size_t>(opened.listed) * kInOne;
  for (size_t i = first; i < first + kInOne; ++i) {
    std::string_view name = dcfs::NameOf(opened, i);
    if (!name.empty()) dcfs::Write(buffer, at, name);
  }
  ++opened.listed;
  return static_cast<ssize_t>(at);
}

absl::StatusOr<size_t> BackingPread(const FileDescriptor &fd,
                                    void *absl_nonnull buf, size_t count,
                                    off_t offset) {
  if (dcfs::Fails()) return dcfs::Failure();
  const dcfs::Opened &opened = dcfs::Of(fd);
  Check(offset == 0, "not-from-the-start");
  std::span<char> out = SpanOf<char>(static_cast<char *>(buf), count);
  if (opened.file == File::kNumber) {
    std::string_view number = dcfs::kSysfs[opened.block].number;
    absl::c_copy(number, out.begin());
    return number.size();
  }
  Check(opened.file == File::kCounters, "reads-another-file");
  if (opened.block == g_sysfs.garbled) return 0;
  constexpr std::string_view kCounters = "0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0\n";
  constexpr size_t kInFlightAt = 16;  // the ninth counter
  absl::c_copy(kCounters, out.begin());
  out[0] = static_cast<char>('0' + g_sysfs.reads[opened.block]);
  out[kInFlightAt] = g_sysfs.in_flight[opened.block] ? '1' : '0';
  return kCounters.size();
}

// The linker resolves this name, as the symbol it overrides.
// NOLINTBEGIN(misc-use-internal-linkage)
absl::StatusOr<FileDescriptor>
OpenSysfs(std::string_view path, int flags, mode_t mode) __asm__(
    "_ZN7bedrock8syscalls4openENSt3__117basic_string_viewIcNS1_11char_"
    "traitsIcEEEEij");
absl::StatusOr<FileDescriptor> OpenSysfs(std::string_view path, int flags,
                                         mode_t mode) {
  return BackingOpenat(DirFd::kCwd, path, flags, mode);
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace bedrock
