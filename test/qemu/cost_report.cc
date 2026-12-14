// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include <array>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status_macros.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "absl/types/optional_ref.h"
#include "dcfs/backing_syscalls.h"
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

using dcfs::cost::DiskCounts;

absl::StatusOr<DiskCounts> Counts(const std::vector<std::string> &disks) {
  DiskCounts result{};
  for (const auto &disk : disks) {
    ASSIGN_OR_RETURN(auto text,
                     dcfs::testonly::ReadFileToString(disk + "/stat"));
    std::vector<std::string_view> fields =
        absl::StrSplit(text, absl::ByAsciiWhitespace(), absl::SkipEmpty());
    // The last required field, flushes, is field 16 in iostats.rst.
    if (fields.size() < 16) {
      return dcfs::InvalidArgumentErrorBuilder() << "short disk stat";
    }
    for (auto [field, counter] :
         {std::pair{0, 0}, {1, 0}, {4, 1}, {5, 1}, {2, 2}, {6, 3}, {15, 4}}) {
      ASSIGN_OR_RETURN(auto value, Number(fields[field]));
      result[counter] += value;
    }
  }
  return result;
}

absl::StatusOr<absl::flat_hash_map<std::string, uint64_t>> Counters(
    std::string_view cgroup, std::string_view devices) {
  ASSIGN_OR_RETURN(auto text, dcfs::testonly::ReadFileToString(
                                  absl::StrCat(cgroup, "/io.stat")));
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

absl::Status PrintDaemonCounts() {
  auto names = dcfs::testonly::ListDirectory(kCountersDirectory);
  if (!names.ok() && absl::IsNotFound(names.status())) return absl::OkStatus();
  if (!names.ok()) return names.status();
  std::vector<std::pair<std::string, std::string>> files;
  for (const auto &name : dcfs::cost::DaemonCountersFileNames(*names)) {
    ASSIGN_OR_RETURN(auto text, dcfs::testonly::ReadFileToString(absl::StrCat(
                                    kCountersDirectory, "/", name)));
    files.emplace_back(name, std::move(text));
  }
  const std::string report = dcfs::cost::DaemonCountsReport(
      files, dcfs::cost::CostShardWordFromEnvironment());
  if (!report.empty()) absl::PrintF("%s\n", report);
  return absl::OkStatus();
}

absl::Status Run(int argc, char **argv) {
  if (argc < 5 || (std::string_view(argv[1]) != "counts" &&
                   std::string_view(argv[1]) != "report")) {
    return dcfs::InvalidArgumentErrorBuilder() << "expected counts or report";
  }
  ASSIGN_OR_RETURN(auto names, dcfs::testonly::ListDirectory("/sys/block"));
  std::vector<std::string> disks;
  std::vector<std::string> disk_names;
  dcfs::cost::ScsiLuns scsi_luns;
  std::string devices;
  for (const auto &name : names) {
    if (!dcfs::cost::IsTestDisk(name) ||
        absl::StrCat("/dev/", name) == argv[3] ||
        absl::StrCat("/dev/", name) == argv[4])
      continue;
    std::string disk = absl::StrCat("/sys/block/", name);
    ASSIGN_OR_RETURN(auto dev, dcfs::testonly::ReadFileToString(disk + "/dev"));
    absl::StrAppend(&devices, absl::StripAsciiWhitespace(dev), " ");
    // guest/init names a SCSI disk by the LUN its sysfs device link ends in.
    if (name.starts_with("sd")) {
      auto link = dcfs::syscalls::readlink(disk + "/device");
      if (link.ok()) {
        if (auto lun = dcfs::cost::ScsiLunOf(*link)) scsi_luns[name] = *lun;
      }
    }
    disks.push_back(std::move(disk));
    disk_names.push_back(name);
  }
  // A unit test with a disk has /test/disk0 (<device>:<fstype>); the guest
  // names the disk its own way (vd on QEMU, ubd on UML), and when none was
  // found the disk counters are unknown, which prints ?, not 0.
  auto named_disk = dcfs::testonly::ReadFileToString("/test/disk0");
  if (!named_disk.ok() && !absl::IsNotFound(named_disk.status())) {
    return named_disk.status();
  }
  const bool disks_known = dcfs::cost::DiskCountersKnown(
      named_disk.ok() ? *named_disk : "", disk_names, scsi_luns);
  // qemu_cc_test's declared cost_attribution attribute alone installs this
  // program. Absence is the ordinary raw io.stat path, with no tracefs access.
  constexpr char kHelper[] = "/bin/cost_attribution";
  auto helper = dcfs::backing::Fstatat(dcfs::DirFd::Cwd(), kHelper);
  if (!helper.ok() && !absl::IsNotFound(helper.status()))
    return helper.status();
  const bool attribute = helper.ok() && !devices.empty();
  ASSIGN_OR_RETURN(auto cmdline,
                   dcfs::testonly::ReadFileToString("/proc/cmdline"));
  bool reads_only = absl::StrContains(cmdline, "dcfs_read_attribution=1");
  if (std::string_view(argv[1]) == "counts") {
    if (attribute) {
      ASSIGN_OR_RETURN(auto st,
                       dcfs::backing::Fstatat(dcfs::DirFd::Cwd(), argv[2]));
      RETURN_IF_ERROR(dcfs::testonly::RunCommand(
          {kHelper, "start", devices, absl::StrCat(st.st_ino)}));
    }
    ASSIGN_OR_RETURN(auto counts, Counts(disks));
    absl::PrintF("%u %u %u %u %u\n", counts[0], counts[1], counts[2], counts[3],
                 counts[4]);
    return absl::OkStatus();
  }
  if (argc != 6) {
    return dcfs::InvalidArgumentErrorBuilder() << "report needs baseline";
  }
  dcfs::syscalls::sync();
  RETURN_IF_ERROR(PrintDaemonCounts());
  ASSIGN_OR_RETURN(auto io, Counters(argv[2], devices));
  uint64_t excluded = 0;
  // Absent (nullopt) when attribution is off: the meter's keys print ?, not 0.
  std::optional<dcfs::cost::VfsCounts> vfs;
  if (attribute) {
    RETURN_IF_ERROR(dcfs::testonly::RunCommand({kHelper, "finish"}));
    ASSIGN_OR_RETURN(auto ledger,
                     dcfs::testonly::ReadFileToString("/tmp/cost-file-writes"));
    ASSIGN_OR_RETURN(auto result, dcfs::cost::ReadCostLedger(ledger));
    RETURN_IF_ERROR(dcfs::cost::ReconcileWrites(result, io["wbytes"]));
    if (!reads_only) {
      excluded = result.excluded_bytes;
    }
    absl::FPrintF(
        stderr,
        "COST-ATTRIBUTION raw_write_bytes=%u sqlite_wal_index_bytes=%u\n",
        result.raw_bytes, excluded);
    ASSIGN_OR_RETURN(auto reads,
                     dcfs::testonly::ReadFileToString("/tmp/cost-file-reads"));
    absl::FPrintF(stderr, "%s", reads);
    ASSIGN_OR_RETURN(auto writes, dcfs::testonly::ReadFileToString(
                                      "/tmp/cost-file-details"));
    absl::FPrintF(stderr, "%s", writes);
    ASSIGN_OR_RETURN(auto vfs_file,
                     dcfs::testonly::ReadFileToString("/tmp/cost-file-vfs"));
    ASSIGN_OR_RETURN(vfs, dcfs::cost::ReadVfsCounts(vfs_file));
    absl::FPrintF(stderr, "%s", vfs_file);
    if (auto vfs_files = dcfs::cost::SumVfsFiles(vfs_file); vfs_files.ok()) {
      absl::PrintF("%s%s\n", dcfs::cost::FormatDaemonCounts(*vfs_files),
                   dcfs::cost::CostShardWordFromEnvironment());
    } else {
      absl::PrintF("COST-DAEMON-UNREADABLE file=/tmp/cost-file-vfs\n");
    }
    absl::FPrintF(stderr, "COST-READ-CGROUP bytes=%u count=%u\n", io["rbytes"],
                  io["rios"]);
  }
  ASSIGN_OR_RETURN(auto counts, Counts(disks));
  std::vector<std::string_view> before =
      absl::StrSplit(argv[5], ' ', absl::SkipEmpty());
  if (before.size() != counts.size()) {
    return dcfs::InvalidArgumentErrorBuilder() << "invalid disk baseline";
  }
  for (size_t i = 0; i < counts.size(); ++i) {
    ASSIGN_OR_RETURN(auto value, Number(before[i]));
    counts[i] -= value;
  }
  std::optional<DiskCounts> disk_counts;
  if (disks_known) disk_counts = counts;
  ASSIGN_OR_RETURN(auto cpu, dcfs::testonly::ReadFileToString(
                                 absl::StrCat(argv[2], "/cpu.stat")));
  ASSIGN_OR_RETURN(auto cpu_stat, dcfs::cost::ParseCpuStat(cpu));
  uint64_t usage = cpu_stat.usage_usec;
  std::string split = dcfs::cost::CostCpuLine(cpu_stat);
  if (!split.empty()) absl::FPrintF(stderr, "%s\n", split);
  absl::PrintF(
      "%s%s\n",
      dcfs::cost::FormatCostLine(
          usage, absl::optional_ref<const DiskCounts>(disk_counts), io,
          excluded, absl::optional_ref<const dcfs::cost::VfsCounts>(vfs)),
      dcfs::cost::CostShardWordFromEnvironment());
  return absl::OkStatus();
}

}  // namespace

// NOLINTNEXTLINE(bugprone-exception-escape): only allocation failure can
// escape.
int main(int argc, char **argv) {
  const absl::Status status = Run(argc, argv);
  if (status.ok()) return 0;
  absl::FPrintF(stderr, "cost report: %s\n", status.ToString());
  return 1;
}
