// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/disk_counters.h"

#include <fcntl.h>
#include <sys/sysmacros.h>
#include <sys/types.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/fixed_array.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/dirents.h"
#include "bedrock/escape.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"

namespace dcfs {
namespace {

// The fields of a stat file, from 0 (Documentation/block/stat.rst).
// Read, not pinned: with another order `dcfs stats` would miss I/O
constexpr size_t kReads = 0;
constexpr size_t kWrites = 4;
constexpr size_t kInFlight = 8;
constexpr size_t kDiscards = 11;
constexpr size_t kFlushes = 15;

// More than seventeen numbers of twenty digits.
constexpr size_t kStatBytes = 512;

absl::StatusOr<std::string> ReadStart(const FileDescriptor &file) {
  std::array<char, kStatBytes> text = {};
  ASSIGN_OR_RETURN(size_t length,
                   BackingPread(file, text.data(), text.size(), 0));
  return std::string(text.data(), length);
}

// The names in directory `name` of `parent`; none if it is not there.
absl::StatusOr<std::vector<std::string>> NamesIn(DirFd parent,
                                                 std::string_view name) {
  std::vector<std::string> names;
  absl::StatusOr<FileDescriptor> directory =
      BackingOpenat(parent, name, O_RDONLY | O_DIRECTORY);
  if (StatusToErrno(directory.status()) == ENOENT) return names;
  RETURN_IF_ERROR(directory.status());
  constexpr size_t kBufferBytes = 4096;
  absl::FixedArray<char> buffer(kBufferBytes);
  while (true) {
    absl::StatusOr<ssize_t> length =
        BackingGetdents64(*directory, buffer.data(), buffer.size());
    RETURN_IF_ERROR(length.status());
    if (*length == 0) return names;
    RETURN_IF_ERROR(ForEachDirentName(
        std::span<const char>(buffer).first(static_cast<size_t>(*length)),
        [&names](std::string_view found) { names.emplace_back(found); }));
  }
}

// The digits of the next number of `text`, which begins after them then; none
// if a number is not next. By hand, as each request that has used the source
// has the counters read (dcfs/instruction_counts.txt, `look`).
std::string_view TakeNumber(std::string_view &text) {
  while (text.starts_with(' ')) text.remove_prefix(1);
  size_t digits = 0;
  while (digits < text.size() &&
         absl::ascii_isdigit(static_cast<unsigned char>(text[digits]))) {
    ++digits;
  }
  std::string_view number = text.substr(0, digits);
  text.remove_prefix(digits);
  bool ends = text.empty() || text.front() == ' ';
  return ends ? number : std::string_view();
}

}  // namespace

absl::StatusOr<DiskIos> ParseDiskStat(std::string_view text) {
  DiskIos ios;
  std::string_view rest = text;
  size_t field = 0;
  for (; field <= kFlushes; ++field) {
    std::string_view number = TakeNumber(rest);
    if (number.empty()) break;
    bool completed = field == kReads || field == kWrites ||
                     field == kDiscards || field == kFlushes;
    if (!completed && field != kInFlight) continue;
    uint64_t value = 0;
    if (!absl::SimpleAtoi(number, &value)) break;
    if (completed) ios.completed += value;
    if (field == kInFlight) ios.in_flight = value != 0;
  }
  if (field > kFlushes) return ios;
  return InvalidArgumentErrorBuilder()
         << "not a disk's counters: " << EscapeBytes(text);
}

absl::Status DiskCounters::Add(FileDescriptor device,
                               std::vector<Disk> &disks) {
  std::vector<FileDescriptor> pending;
  pending.push_back(std::move(device));
  while (!pending.empty()) {
    FileDescriptor at = std::move(pending.back());
    pending.pop_back();
    absl::StatusOr<FileDescriptor> partition =
        BackingOpenat(at, "partition", O_RDONLY);
    if (partition.ok()) {
      // Its directory is in the whole disk's.
      ASSIGN_OR_RETURN(FileDescriptor whole,
                       BackingOpenat(at, "..", O_RDONLY | O_DIRECTORY));
      pending.push_back(std::move(whole));
      continue;
    }
    if (StatusToErrno(partition.status()) != ENOENT) return partition.status();
    ASSIGN_OR_RETURN(std::vector<std::string> below, NamesIn(at, "slaves"));
    for (const std::string &name : below) {
      ASSIGN_OR_RETURN(FileDescriptor one,
                       BackingOpenat(at, absl::StrCat("slaves/", name),
                                     O_RDONLY | O_DIRECTORY));
      pending.push_back(std::move(one));
    }
    if (!below.empty()) continue;
    ASSIGN_OR_RETURN(FileDescriptor dev, BackingOpenat(at, "dev", O_RDONLY));
    ASSIGN_OR_RETURN(std::string number, ReadStart(dev));
    absl::StripAsciiWhitespace(&number);
    if (absl::c_any_of(
            disks, [&](const Disk &disk) { return disk.number == number; })) {
      continue;
    }
    ASSIGN_OR_RETURN(FileDescriptor stat, BackingOpenat(at, "stat", O_RDONLY));
    disks.push_back({.number = std::move(number), .stat = std::move(stat)});
  }
  return absl::OkStatus();
}

absl::StatusOr<DiskCounters> DiskCounters::Of(dev_t device,
                                              std::string_view uuid,
                                              std::string_view sysfs) {
  std::vector<std::string> devices;
  if (major(device) != 0) {
    devices.push_back(
        absl::StrCat(sysfs, "/dev/block/", major(device), ":", minor(device)));
  } else {
    std::string members = absl::StrCat(sysfs, "/fs/btrfs/", uuid, "/devices");
    ASSIGN_OR_RETURN(std::vector<std::string> names,
                     NamesIn(DirFd::kCwd, members));
    for (const std::string &name : names) {
      devices.push_back(absl::StrCat(members, "/", name));
    }
  }
  std::vector<Disk> disks;
  for (const std::string &path : devices) {
    ASSIGN_OR_RETURN(FileDescriptor directory,
                     syscalls::open(path, O_RDONLY | O_DIRECTORY));
    RETURN_IF_ERROR(Add(std::move(directory), disks));
  }
  if (disks.empty()) {
    return NotFoundErrorBuilder() << "no disk is under the filesystem";
  }
  return DiskCounters(std::move(disks));
}

absl::StatusOr<DiskIos> DiskCounters::Read() const {
  DiskIos all;
  for (const Disk &disk : disks_) {
    ASSIGN_OR_RETURN(std::string text, ReadStart(disk.stat));
    ASSIGN_OR_RETURN(DiskIos ios, ParseDiskStat(text));
    all.completed += ios.completed;
    all.in_flight |= ios.in_flight;
  }
  return all;
}

}  // namespace dcfs
