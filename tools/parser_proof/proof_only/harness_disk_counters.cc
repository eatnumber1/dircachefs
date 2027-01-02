// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Which disks are under a filesystem, and their counters together
// (dcfs/disk_counters.cc, as it is), for crux-llvm, over the sysfs of
// sysfs_ghost.h.
//
// Proved, for a filesystem on each kind of device (a whole disk, a partition,
// one made of others, which are partitions of one disk twice, and a btrfs of
// two disks), whatever the disks have completed:
// - Of finds the whole disks below, each once, and no other;
// - Read gives the sum of what they have completed at that time, and whether
//   one of them does I/O; it has no part in it that a partition, or a device
//   made of others, has counters too;
// - whichever system call fails, with whatever errno (but an ENOENT where that
//   says that a device is no partition or is made of none, or that there is no
//   such btrfs), Of or Read is that
//   error; and counters that are not the kernel's text are InvalidArgument;
// - a filesystem on no device that sysfs has is an error: NotFound for one
//   without a device number whose uuid is no btrfs's;
// - every descriptor is closed.
//
// Not covered: other layouts than this one, of which any would be another run.
// disk_counters_test.cc proves what is read of the text.

#include <sys/sysmacros.h>
#include <sys/types.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "dcfs/disk_counters.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/part.h"
#include "tools/parser_proof/sysfs_ghost.h"

namespace dcfs {
namespace {

constexpr int kDiskMajor = 8;      // as in sysfs_ghost.h
constexpr int kMappedMajor = 253;  // as in sysfs_ghost.h

struct Case {
  int major = 0;
  int minor = 0;
  // The whole disks under it.
  size_t disks = 0;
  std::array<Block, 2> whole = {};
};
constexpr std::array<Case, 4> kCases = {{
    {.major = kDiskMajor, .disks = 1, .whole = {Block::kSda}},
    {.major = kDiskMajor, .minor = 1, .disks = 1, .whole = {Block::kSda}},
    {.major = kMappedMajor, .disks = 2, .whole = {Block::kSda, Block::kSdb}},
    {.disks = 2, .whole = {Block::kSdb, Block::kSda}},
}};

void AnyCounts() {
  constexpr uint32_t kMostReads = 9;  // one digit
  for (size_t i = 0; i < kBlocks; ++i) {
    g_sysfs.reads[i] = static_cast<uint8_t>(Any32UpTo("reads", kMostReads));
    g_sysfs.in_flight[i] = Either("in flight");
  }
}

absl::StatusOr<DiskCounters> OfCase(const Case &of) {
  return DiskCounters::Of(makedev(of.major, of.minor), kBtrfs);
}

void CheckSum(const DiskIos &ios, const Case &of) {
  uint64_t completed = 0;
  bool in_flight = false;
  for (size_t i = 0; i < of.disks; ++i) {
    completed += g_sysfs.reads[static_cast<size_t>(of.whole[i])];
    in_flight |= g_sysfs.in_flight[static_cast<size_t>(of.whole[i])];
  }
  Check(ios.completed == completed, "completed");
  Check(ios.in_flight == in_flight, "in-flight");
#ifdef VACUITY_ACCEPT
  Check(!in_flight, "vacuity-accept");
#endif
}

void CheckRead(const DiskCounters &counters, const Case &of) {
  AnyCounts();
  absl::StatusOr<DiskIos> ios = counters.Read();
  Check(ios.ok(), "read");
  if (ios.ok()) CheckSum(*ios, of);
}

// Any errno but ENOENT, which is a run of its own: after it dcfs may go on.
int AnotherErrno() {
  constexpr uint32_t kMaxErrno = 4095;  // include/linux/err.h
  int error = static_cast<int>(Any32UpTo("errno", kMaxErrno));
  Assume(error != 0 && error != ENOENT);
  return error;
}

// The read of the counters of disk `at` fails with `error`.
void CheckReadFails(const DiskCounters &counters, size_t at, int error) {
  g_sysfs.calls = 0;
  g_sysfs.fails_at = static_cast<int>(at + 1);
  g_sysfs.error = error;
  absl::Status status = counters.Read().status();
  Check(!status.ok(), "a-failed-read-unsaid");
  if (!status.ok()) Check(StatusToErrno(status) == error, "read-errno");
  g_sysfs.fails_at = 0;
}

void CheckReads(const DiskCounters &counters, const Case &of) {
  Check(counters.disks() == of.disks, "disks");
  CheckRead(counters, of);
  CheckRead(counters, of);
  for (size_t i = 0; i < of.disks; ++i) {
    g_sysfs.garbled = static_cast<size_t>(of.whole[i]);
    Check(absl::IsInvalidArgument(counters.Read().status()), "garbled");
    g_sysfs.garbled = kBlocks;
    CheckReadFails(counters, i, AnotherErrno());
    CheckReadFails(counters, i, ENOENT);
  }
}

// No call fails.
int Finds(const Case &of) {
  g_sysfs = {};
  int calls = 0;
  {
    absl::StatusOr<DiskCounters> counters = OfCase(of);
    calls = g_sysfs.calls;
    Check(counters.ok(), "found");
    if (counters.ok()) CheckReads(*counters, of);
  }
  Check(g_sysfs.open == 0, "left-open");
  return calls;
}

// The call `at` fails with `error`.
void Fails(const Case &of, int at, int error) {
  if (!IsOfPart<PART, PARTS>()) return;
  g_sysfs = {.fails_at = at, .error = error};
  absl::Status status = OfCase(of).status();
  if (error != ENOENT || !g_sysfs.may_be_none) {
    Check(!status.ok(), "a-failure-unsaid");
    if (!status.ok()) Check(StatusToErrno(status) == error, "errno");
  }
  Check(g_sysfs.open == 0, "left-open");
#ifdef VACUITY_REFUSE
  Check(false, "vacuity-refuse");
#endif
}

void Prove() {
  for (const Case &of : kCases) {
    int calls = Finds(of);
    for (int at = 1; at <= calls; ++at) {
      Fails(of, at, AnotherErrno());
      Fails(of, at, ENOENT);
    }
  }
  g_sysfs = {};
  Check(absl::IsNotFound(DiskCounters::Of(makedev(0, 1), "another").status()),
        "no-disk");
  constexpr int kNoMinor = 99;  // chosen: sysfs_ghost.h has none such
  Check(StatusToErrno(
            DiskCounters::Of(makedev(kDiskMajor, kNoMinor), "").status()) ==
            ENOENT,
        "no-device");
  Check(g_sysfs.open == 0, "left-open");
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
