// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/types/optional_ref.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/files.h"
#include "dcfs/testonly/process.h"
#include "test/qemu/cost_attribution.h"
#include "test/qemu/cost_cpu_stat.h"

namespace {

absl::StatusOr<uint64_t> Number(std::string_view text) {
  uint64_t value = 0;
  if (!absl::SimpleAtoi(text, &value)) {
    return dcfs::InvalidArgumentErrorBuilder() << "invalid counter: " << text;
  }
  return value;
}

using dcfs::DiskCounts;

// The DiskCounts slots, as Documentation/admin-guide/iostats.rst sums them
// (dcfs/cost_attribution.h): completed plus merged requests, sectors and
// flushes.
enum DiskSlot : size_t {
  kReadRequests,
  kWriteRequests,
  kReadSectors,
  kWriteSectors,
  kFlushes,
};

// The zero-based indices of the iostats.rst fields Counts reads (field N of
// iostats.rst is index N - 1): completed reads and writes, merged reads and
// writes, sectors read and written, and flushes (field 16).
enum IostatsField : size_t {
  kReadsCompleted = 0,
  kReadsMerged = 1,
  kSectorsRead = 2,
  kWritesCompleted = 4,
  kWritesMerged = 5,
  kSectorsWritten = 6,
  kFlushesCompleted = 15,
};

// The argv positions: the program, the mode, the cgroup, the two disks left
// out of the counts, and for report the baseline.
constexpr size_t kFirstExcludedArg = 3;
constexpr size_t kSecondExcludedArg = 4;
constexpr size_t kBaselineArg = 5;
constexpr size_t kMinArgs = kSecondExcludedArg + 1;
constexpr size_t kReportArgs = kBaselineArg + 1;

// The disks /sys/block lists that are a test's, and what the counts sum.
struct DiskSet {
  std::vector<std::string> disks;
  std::vector<std::string> names;
  dcfs::ScsiLuns scsi_luns;
  std::string devices;
};

absl::StatusOr<DiskCounts> Counts(const std::vector<std::string> &disks) {
  DiskCounts result{};
  // Each field and the slot its value is summed into.
  constexpr std::pair<IostatsField, DiskSlot> fields[] = {
      {kReadsCompleted, kReadRequests},   {kReadsMerged, kReadRequests},
      {kWritesCompleted, kWriteRequests}, {kWritesMerged, kWriteRequests},
      {kSectorsRead, kReadSectors},       {kSectorsWritten, kWriteSectors},
      {kFlushesCompleted, kFlushes},
  };
  for (const auto &disk : disks) {
    ASSIGN_OR_RETURN(auto text, dcfs::ReadFileToString(disk + "/stat"));
    std::vector<std::string_view> words =
        absl::StrSplit(text, absl::ByAsciiWhitespace(), absl::SkipEmpty());
    // The last required field, flushes, is field 16 in iostats.rst.
    if (words.size() <= kFlushesCompleted) {
      return dcfs::InvalidArgumentErrorBuilder() << "short disk stat";
    }
    for (auto [field, slot] : fields) {
      ASSIGN_OR_RETURN(auto value, Number(words[field]));
      result[slot] += value;
    }
  }
  return result;
}

absl::StatusOr<absl::flat_hash_map<std::string, uint64_t>> Counters(
    std::string_view cgroup, std::string_view devices) {
  ASSIGN_OR_RETURN(auto text,
                   dcfs::ReadFileToString(absl::StrCat(cgroup, "/io.stat")));
  absl::flat_hash_set<std::string_view> wanted =
      absl::StrSplit(devices, ' ', absl::SkipEmpty());
  absl::flat_hash_map<std::string, uint64_t> result;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    std::vector<std::string_view> words =
        absl::StrSplit(line, ' ', absl::SkipEmpty());
    if (words.empty() || !wanted.contains(words[0])) continue;
    for (size_t i = 1; i < words.size(); ++i) {
      std::vector<std::string_view> kv = absl::StrSplit(words[i], '=');
      if (kv.size() != 2) {
        return dcfs::InvalidArgumentErrorBuilder() << "invalid io.stat field";
      }
      ASSIGN_OR_RETURN(auto value, Number(kv[1]));
      result[std::string(kv[0])] += value;
    }
  }
  return result;
}

// The counters files of the checked daemons the test started, one each
// (each daemon makes its own in the $DCFS_COUNTERS_DIR guest/init exports,
// dcfs/testonly/checking_observers.cc), summed and printed as the daemon's own
// counts, a report, with the shard word of the COST line. A guest with none (no
// checked daemon) prints nothing.
constexpr char kCountersDirectory[] = "/tmp/cost-counters";

absl::Status PrintDaemonCounts(std::string_view cmdline) {
  auto files = dcfs::ReadDaemonCountersFiles(kCountersDirectory);
  if (!files.ok() && !absl::IsNotFound(files.status())) return files.status();
  size_t count = files.ok() ? files->size() : 0;
  if (count > 0) {
    std::string report =
        dcfs::DaemonCountsReport(*files, dcfs::CostShardWordFromEnvironment());
    if (!report.empty()) absl::PrintF("%s\n", report);
  }
  // A guest that asked for the counters and has none fails (init's
  // `cost_report || rc=1`), after the rest of the report is printed.
  std::string verdict = dcfs::MissingCountersVerdict(cmdline, count);
  if (verdict.empty()) return absl::OkStatus();
  absl::PrintF("%s\n", verdict);
  return dcfs::FailedPreconditionErrorBuilder() << "no counters file";
}

// qemu_cc_test's declared cost_attribution attribute alone installs this
// program. Absence is the ordinary raw io.stat path, with no tracefs access.
constexpr char kHelper[] = "/bin/cost_attribution";

// The test disks other than the two the arguments leave out: a disk named
// by /sys/block, its /dev node and its SCSI LUN.
absl::StatusOr<DiskSet> FindTestDisks(std::span<const std::string_view> args) {
  ASSIGN_OR_RETURN(auto names, dcfs::ListDirectory("/sys/block"));
  DiskSet found;
  for (const auto &name : names) {
    if (!dcfs::IsTestDisk(name) ||
        absl::StrCat("/dev/", name) == args[kFirstExcludedArg] ||
        absl::StrCat("/dev/", name) == args[kSecondExcludedArg]) {
      continue;
    }
    std::string disk = absl::StrCat("/sys/block/", name);
    ASSIGN_OR_RETURN(auto dev, dcfs::ReadFileToString(disk + "/dev"));
    absl::StrAppend(&found.devices, absl::StripAsciiWhitespace(dev), " ");
    // guest/init names a SCSI disk by the LUN its sysfs device link ends in.
    if (name.starts_with("sd")) {
      auto link = dcfs::syscalls::readlink(disk + "/device");
      if (link.ok()) {
        if (auto lun = dcfs::ScsiLunOf(*link)) {
          found.scsi_luns[name] = *lun;
        }
      }
    }
    found.disks.push_back(std::move(disk));
    found.names.push_back(name);
  }
  return found;
}

// A unit test with a disk has /test/disk0 (<device>:<fstype>); the guest
// names the disk its own way (vd on QEMU, ubd on UML), and when none was
// found the disk counters are unknown, which prints ?, not 0.
absl::StatusOr<bool> DisksKnown(const DiskSet &disks) {
  auto named_disk = dcfs::ReadFileToString("/test/disk0");
  if (!named_disk.ok() && !absl::IsNotFound(named_disk.status())) {
    return named_disk.status();
  }
  return dcfs::DiskCountersKnown(named_disk.ok() ? *named_disk : "",
                                 disks.names, disks.scsi_luns);
}

// Whether the attribution program is installed and there is a disk to meter.
absl::StatusOr<bool> AttributionInstalled(const DiskSet &disks) {
  auto helper = dcfs::BackingFstatat(dcfs::DirFd::Cwd(), kHelper);
  if (!helper.ok() && !absl::IsNotFound(helper.status())) {
    return helper.status();
  }
  return helper.ok() && !disks.devices.empty();
}

absl::Status RunCounts(std::span<const std::string_view> args,
                       const DiskSet &disks, bool attribute) {
  if (attribute) {
    ASSIGN_OR_RETURN(auto st,
                     dcfs::BackingFstatat(dcfs::DirFd::Cwd(), args[2]));
    RETURN_IF_ERROR(dcfs::RunCommand(
        {kHelper, "start", disks.devices, absl::StrCat(st.st_ino)}));
  }
  ASSIGN_OR_RETURN(auto counts, Counts(disks.disks));
  absl::PrintF("%u %u %u %u %u\n", counts[kReadRequests],
               counts[kWriteRequests], counts[kReadSectors],
               counts[kWriteSectors], counts[kFlushes]);
  return absl::OkStatus();
}

// What the attribution meter counted over the window.
struct Attribution {
  uint64_t excluded = 0;
  std::optional<dcfs::VfsCounts> vfs;
};

// Ends the meter and prints what it counted. Its keys print ? when it is not
// installed, which is why the caller passes no vfs then.
absl::StatusOr<Attribution> ReportAttribution(
    absl::flat_hash_map<std::string, uint64_t> &io, bool reads_only) {
  Attribution attribution;
  RETURN_IF_ERROR(dcfs::RunCommand({kHelper, "finish"}));
  ASSIGN_OR_RETURN(auto ledger,
                   dcfs::ReadFileToString("/tmp/cost-file-writes"));
  ASSIGN_OR_RETURN(auto result, dcfs::ReadCostLedger(ledger));
  RETURN_IF_ERROR(dcfs::ReconcileWrites(result, io["wbytes"]));
  if (!reads_only) {
    attribution.excluded = result.excluded_bytes;
  }
  absl::FPrintF(
      stderr, "COST-ATTRIBUTION raw_write_bytes=%u sqlite_wal_index_bytes=%u\n",
      result.raw_bytes, attribution.excluded);
  ASSIGN_OR_RETURN(auto reads, dcfs::ReadFileToString("/tmp/cost-file-reads"));
  absl::FPrintF(stderr, "%s", reads);
  ASSIGN_OR_RETURN(auto writes,
                   dcfs::ReadFileToString("/tmp/cost-file-details"));
  absl::FPrintF(stderr, "%s", writes);
  ASSIGN_OR_RETURN(auto vfs_file, dcfs::ReadFileToString("/tmp/cost-file-vfs"));
  ASSIGN_OR_RETURN(attribution.vfs, dcfs::ReadVfsCounts(vfs_file));
  absl::FPrintF(stderr, "%s", vfs_file);
  if (auto vfs_files = dcfs::SumVfsFiles(vfs_file); vfs_files.ok()) {
    absl::PrintF("%s%s\n", dcfs::FormatDaemonCounts(*vfs_files),
                 dcfs::CostShardWordFromEnvironment());
  } else {
    absl::PrintF("COST-DAEMON-UNREADABLE file=/tmp/cost-file-vfs\n");
  }
  absl::FPrintF(stderr, "COST-READ-CGROUP bytes=%u count=%u\n", io["rbytes"],
                io["rios"]);
  return attribution;
}

absl::Status RunReport(std::span<const std::string_view> args,
                       const DiskSet &disks, bool disks_known, bool attribute,
                       bool reads_only, std::string_view cmdline) {
  dcfs::syscalls::sync();
  absl::Status counters = PrintDaemonCounts(cmdline);
  ASSIGN_OR_RETURN(auto io, Counters(args[2], disks.devices));
  Attribution attribution;
  if (attribute) {
    ASSIGN_OR_RETURN(attribution, ReportAttribution(io, reads_only));
  }
  ASSIGN_OR_RETURN(auto counts, Counts(disks.disks));
  std::vector<std::string_view> before =
      absl::StrSplit(args[kBaselineArg], ' ', absl::SkipEmpty());
  if (before.size() != counts.size()) {
    return dcfs::InvalidArgumentErrorBuilder() << "invalid disk baseline";
  }
  for (size_t i = 0; i < counts.size(); ++i) {
    ASSIGN_OR_RETURN(auto value, Number(before[i]));
    counts[i] -= value;
  }
  std::optional<DiskCounts> disk_counts;
  if (disks_known) disk_counts = counts;
  ASSIGN_OR_RETURN(auto cpu,
                   dcfs::ReadFileToString(absl::StrCat(args[2], "/cpu.stat")));
  ASSIGN_OR_RETURN(auto cpu_stat, dcfs::ParseCpuStat(cpu));
  uint64_t usage = cpu_stat.usage_usec;
  std::string split = dcfs::CostCpuLine(cpu_stat);
  if (!split.empty()) absl::FPrintF(stderr, "%s\n", split);
  absl::PrintF("%s%s\n",
               dcfs::FormatCostLine(
                   usage, absl::optional_ref<const DiskCounts>(disk_counts), io,
                   attribution.excluded,
                   absl::optional_ref<const dcfs::VfsCounts>(attribution.vfs)),
               dcfs::CostShardWordFromEnvironment());
  return counters;
}

absl::Status Run(std::span<const std::string_view> args) {
  if (args.size() < kMinArgs || (args[1] != "counts" && args[1] != "report")) {
    return dcfs::InvalidArgumentErrorBuilder() << "expected counts or report";
  }
  ASSIGN_OR_RETURN(DiskSet disks, FindTestDisks(args));
  ASSIGN_OR_RETURN(bool disks_known, DisksKnown(disks));
  ASSIGN_OR_RETURN(bool attribute, AttributionInstalled(disks));
  ASSIGN_OR_RETURN(auto cmdline, dcfs::ReadFileToString("/proc/cmdline"));
  bool reads_only = absl::StrContains(cmdline, "dcfs_read_attribution=1");
  if (args[1] == "counts") {
    return RunCounts(args, disks, attribute);
  }
  if (args.size() != kReportArgs) {
    return dcfs::InvalidArgumentErrorBuilder() << "report needs baseline";
  }
  return RunReport(args, disks, disks_known, attribute, reads_only, cmdline);
}

}  // namespace

// NOLINTNEXTLINE(bugprone-exception-escape): only allocation failure can
// escape.
int main(int argc, char **argv) {
  std::vector<std::string_view> args(argv, argv + argc);
  absl::Status status = Run(args);
  if (status.ok()) return 0;
  absl::FPrintF(stderr, "cost report: %s\n", status.ToString());
  return 1;
}
