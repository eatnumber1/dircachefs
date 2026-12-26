// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/time_travel_disk.h"

#include <bits/time.h>
#include <fcntl.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/proc_file.h"
#include "bedrock/span_of.h"
#include "bedrock/syscalls.h"

namespace dcfs {
namespace {

constexpr std::int64_t kNsPerSecond = 1'000'000'000;
constexpr std::size_t kAlignment = 4096;

// The number of `name=N` on the kernel command line.
absl::StatusOr<std::uint64_t> CmdlineNumber(std::string_view cmdline,
                                            std::string_view name) {
  std::string prefix = absl::StrCat(name, "=");
  for (std::string_view word :
       absl::StrSplit(cmdline, absl::ByAnyChar(" \n"), absl::SkipEmpty())) {
    if (!absl::ConsumePrefix(&word, prefix)) continue;
    std::uint64_t value = 0;
    if (!absl::SimpleAtoi(word, &value)) {
      return absl::InvalidArgumentError(
          absl::StrCat("the command line's ", name, " is not a number"));
    }
    return value;
  }
  return absl::NotFoundError(
      absl::StrCat("no ", name, " on the kernel command line"));
}

// The guest nanoseconds `request` took.
template <typename Request>
absl::StatusOr<std::int64_t> Timed(Request request) {
  ASSIGN_OR_RETURN(std::int64_t before, GuestNanoseconds());
  RETURN_IF_ERROR(request());
  ASSIGN_OR_RETURN(std::int64_t after, GuestNanoseconds());
  return after - before;
}

absl::Status WholeRequest(absl::StatusOr<std::size_t> done) {
  RETURN_IF_ERROR(done.status());
  if (*done != kRequestBytes) {
    return absl::DataLossError(
        absl::StrCat("a short request: ", *done, " bytes"));
  }
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<DiskLatencies> ReadDiskLatencies() {
  ASSIGN_OR_RETURN(std::string cmdline, ReadProcFile("/proc/cmdline"));
  DiskLatencies latencies;
  ASSIGN_OR_RETURN(latencies.read_ns,
                   CmdlineNumber(cmdline, "dcfs_disk_read_ns"));
  ASSIGN_OR_RETURN(latencies.write_ns,
                   CmdlineNumber(cmdline, "dcfs_disk_write_ns"));
  ASSIGN_OR_RETURN(latencies.flush_ns,
                   CmdlineNumber(cmdline, "dcfs_disk_flush_ns"));
  return latencies;
}

absl::StatusOr<std::int64_t> GuestNanoseconds() {
  ASSIGN_OR_RETURN(struct timespec now,
                   syscalls::clock_gettime(CLOCK_MONOTONIC));
  return (now.tv_sec * kNsPerSecond) + now.tv_nsec;
}

absl::Status SleepNanoseconds(std::int64_t nanoseconds) {
  return syscalls::nanosleep({.tv_sec = nanoseconds / kNsPerSecond,
                              .tv_nsec = nanoseconds % kNsPerSecond});
}

void DirectDisk::Free::operator()(std::byte *pointer) const {
  std::free(pointer);
}

DirectDisk::DirectDisk(FileDescriptor file,
                       std::unique_ptr<std::byte, Free> buffer)
    : file_(std::move(file)), buffer_(std::move(buffer)) {}

absl::StatusOr<std::uint64_t> DiskBytes(std::string_view name) {
  // /sys/block/<disk>/size counts 512-byte sectors, whatever the disk's own.
  constexpr std::uint64_t kSectorBytes = 512;
  ASSIGN_OR_RETURN(std::string text,
                   ReadProcFile(absl::StrCat("/sys/block/", name, "/size")));
  std::uint64_t sectors = 0;
  if (!absl::SimpleAtoi(absl::StripAsciiWhitespace(text), &sectors)) {
    return absl::InvalidArgumentError(
        absl::StrCat("the size of ", name, " is not a number: ", text));
  }
  return sectors * kSectorBytes;
}

absl::StatusOr<std::unique_ptr<DirectDisk>> DirectDisk::Open(
    std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor file,
                   syscalls::open(path, O_RDWR | O_DIRECT));
  std::unique_ptr<std::byte, Free> buffer(
      static_cast<std::byte *>(std::aligned_alloc(kAlignment, kRequestBytes)));
  if (buffer == nullptr) return absl::ResourceExhaustedError("no buffer");
  // A fixed pattern, so that what a write puts on the disk is not the
  // allocator's leftovers.
  std::span<std::byte> bytes = SpanOf(buffer.get(), kRequestBytes);
  for (std::size_t index = 0; index < kRequestBytes; ++index) {
    bytes[index] = static_cast<std::byte>(index);
  }
  return std::unique_ptr<DirectDisk>(
      new DirectDisk(std::move(file), std::move(buffer)));
}

absl::StatusOr<std::int64_t> DirectDisk::Write(std::uint64_t offset) {
  return Timed([&] {
    return WholeRequest(BackingPwrite(file_, buffer_.get(), kRequestBytes,
                                      static_cast<off_t>(offset)));
  });
}

absl::StatusOr<std::int64_t> DirectDisk::Read(std::uint64_t offset) {
  return Timed([&] {
    return WholeRequest(BackingPread(file_, buffer_.get(), kRequestBytes,
                                     static_cast<off_t>(offset)));
  });
}

absl::StatusOr<std::int64_t> DirectDisk::Flush() {
  return Timed([&] { return BackingFsync(file_); });
}

}  // namespace dcfs
