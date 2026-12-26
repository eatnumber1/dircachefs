// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a disk's counters say about a known workload: 100 direct reads of
// 64 KiB from the raw disk vdc, counted by /sys/block/<disk>/stat and by the
// io controller's io.stat of the cgroup guest/init starts the test in. The
// disk's kernel name is vdc under virtio-blk and ubdc under UML; the test
// asks /dev/vdc for it. The same check runs in both guests, so a difference
// between them shows as a failure in one (row F1503).
#include <fcntl.h>
#include <sys/sysmacros.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/proc_file.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

constexpr size_t kReadBytes = size_t{64} << 10;
constexpr size_t kReads = 100;
constexpr size_t kAlignment = 4096;
constexpr uint64_t kSectorBytes = 512;
// /sys/block/<disk>/stat: reads completed, reads merged, sectors read.
constexpr size_t kStatReads = 0;
constexpr size_t kStatSectors = 2;
constexpr size_t kDiskstatsName = 2;
constexpr size_t kDiskstatsReads = 3;
constexpr size_t kDiskstatsSectors = 5;
constexpr std::string_view kIoStat = "/sys/fs/cgroup/dcfs/io.stat";

struct Counters {
  uint64_t stat_reads = 0;
  uint64_t stat_sectors = 0;
  uint64_t diskstats_reads = 0;
  uint64_t diskstats_sectors = 0;
  uint64_t cgroup_reads = 0;
  uint64_t cgroup_bytes = 0;
};

struct Free {
  void operator()(void *pointer) const { std::free(pointer); }
};

// The value of `key=` on the io.stat line of `device` ("major:minor"), 0 when
// the device has no line yet.
uint64_t IoStatField(std::string_view io_stat, const std::string &device,
                     std::string_view key) {
  for (std::string_view line :
       absl::StrSplit(io_stat, '\n', absl::SkipEmpty())) {
    std::vector<std::string_view> fields =
        absl::StrSplit(line, ' ', absl::SkipEmpty());
    if (fields.empty() || fields[0] != device) continue;
    for (std::string_view field : fields) {
      uint64_t value = 0;
      if (absl::ConsumePrefix(&field, key) && absl::SimpleAtoi(field, &value)) {
        return value;
      }
    }
  }
  return 0;
}

// /proc/diskstats: major, minor, name, reads completed, reads merged, sectors
// read, and more.
absl::Status ReadDiskstats(const std::string &name, Counters *counters) {
  ASSIGN_OR_RETURN(std::string text, ReadProcFile("/proc/diskstats"));
  for (std::string_view line : absl::StrSplit(text, '\n', absl::SkipEmpty())) {
    std::vector<std::string_view> fields =
        absl::StrSplit(line, ' ', absl::SkipEmpty());
    if (fields.size() <= kDiskstatsSectors || fields[kDiskstatsName] != name) {
      continue;
    }
    if (!absl::SimpleAtoi(fields[kDiskstatsReads],
                          &counters->diskstats_reads) ||
        !absl::SimpleAtoi(fields[kDiskstatsSectors],
                          &counters->diskstats_sectors)) {
      return absl::InternalError(absl::StrCat("unreadable line: ", line));
    }
    return absl::OkStatus();
  }
  return absl::NotFoundError(absl::StrCat(name, " is not in /proc/diskstats"));
}

absl::StatusOr<Counters> Snapshot(const std::string &name,
                                  const std::string &path,
                                  const struct stat &node) {
  Counters counters;
  ASSIGN_OR_RETURN(std::string stat,
                   ReadProcFile(absl::StrCat("/sys/block/", name, "/stat")));
  std::vector<std::string_view> fields =
      absl::StrSplit(stat, ' ', absl::SkipEmpty());
  if (fields.size() <= kStatSectors ||
      !absl::SimpleAtoi(fields[kStatReads], &counters.stat_reads) ||
      !absl::SimpleAtoi(fields[kStatSectors], &counters.stat_sectors)) {
    return absl::InternalError(absl::StrCat("unreadable stat: ", stat));
  }
  ASSIGN_OR_RETURN(std::string io_stat, ReadProcFile(kIoStat));
  std::string device =
      absl::StrCat(major(node.st_rdev), ":", minor(node.st_rdev));
  ASSIGN_OR_RETURN(counters.cgroup_reads, CostCgroupReadRequests(path));
  RETURN_IF_ERROR(ReadDiskstats(name, &counters));
  counters.cgroup_bytes = IoStatField(io_stat, device, "rbytes=");
  return counters;
}

TEST(DiskCountersTest, KnownDirectReadsAreCounted) {
  ASSERT_OK_AND_ASSIGN(std::string path, syscalls::realpath("/dev/vdc"));
  std::string name = path.substr(path.rfind('/') + 1);
  ASSERT_OK_AND_ASSIGN(struct stat node, syscalls::stat(path));
  std::unique_ptr<std::byte, Free> buffer(
      static_cast<std::byte *>(std::aligned_alloc(kAlignment, kReadBytes)));
  ASSERT_NE(buffer, nullptr);
  ASSERT_OK_AND_ASSIGN(FileDescriptor disk,
                       syscalls::open(path, O_RDONLY | O_DIRECT));
  ASSERT_OK_AND_ASSIGN(Counters before, Snapshot(name, path, node));
  for (size_t index = 0; index < kReads; ++index) {
    ASSERT_OK_AND_ASSIGN(size_t got,
                         BackingPread(disk, buffer.get(), kReadBytes,
                                      static_cast<off_t>(index * kReadBytes)));
    ASSERT_EQ(got, kReadBytes);
  }
  ASSERT_OK_AND_ASSIGN(Counters after, Snapshot(name, path, node));
  absl::PrintF(
      "IO-COUNTERS disk=%s stat_reads=%lu stat_sectors=%lu "
      "diskstats_reads=%lu diskstats_sectors=%lu cgroup_rios=%lu "
      "cgroup_rbytes=%lu (workload: %zu reads, %lu sectors, %lu bytes)\n",
      name, after.stat_reads - before.stat_reads,
      after.stat_sectors - before.stat_sectors,
      after.diskstats_reads - before.diskstats_reads,
      after.diskstats_sectors - before.diskstats_sectors,
      after.cgroup_reads - before.cgroup_reads,
      after.cgroup_bytes - before.cgroup_bytes, kReads,
      kReads * kReadBytes / kSectorBytes,
      static_cast<uint64_t>(kReads * kReadBytes));
  EXPECT_EQ(after.stat_reads - before.stat_reads, kReads);
  EXPECT_EQ(after.stat_sectors - before.stat_sectors,
            kReads * kReadBytes / kSectorBytes);
  EXPECT_EQ(after.diskstats_reads - before.diskstats_reads, kReads);
  EXPECT_EQ(after.diskstats_sectors - before.diskstats_sectors,
            kReads * kReadBytes / kSectorBytes);
  EXPECT_EQ(after.cgroup_reads - before.cgroup_reads, kReads);
  EXPECT_EQ(after.cgroup_bytes - before.cgroup_bytes, kReads * kReadBytes);
}

}  // namespace
}  // namespace dcfs
