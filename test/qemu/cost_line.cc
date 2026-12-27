// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/cost_line.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "absl/types/optional_ref.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"
#include "test/qemu/environment.h"
#include "test/qemu/environment_of_this_process.h"

namespace dcfs {
namespace {

// Positions of DiskCounts's fields (cost_line.h): reads, writes,
// sectors read, sectors written, flushes.
constexpr size_t kSectorsWrittenIndex = 3;
constexpr size_t kFlushesIndex = 4;

// A SCSI disk's name, sdX for the first 26 disks: "sd" and one letter, as the
// sd driver names it (drivers/scsi/sd.c, sd_format_disk_name).
constexpr size_t kScsiDiskNameBytes = 3;

absl::StatusOr<uint64_t> Number(std::string_view value) {
  uint64_t result = 0;
  if (!absl::SimpleAtoi(value, &result)) {
    return InvalidArgumentErrorBuilder() << "invalid counter: " << value;
  }
  return result;
}

// The key a daemon counter is summed under, or nullopt when it is not counted.
absl::StatusOr<std::optional<std::string>> DaemonCounterKey(
    std::string_view name, uint64_t value, std::string_view line) {
  if (absl::ConsumePrefix(&name, "request.")) {
    if (name.empty()) {
      return InvalidArgumentErrorBuilder() << "invalid counter line: " << line;
    }
    // The file has a line for every opcode: one that never came is no count.
    if (name == "FORGET" || name == "BATCH_FORGET" || value == 0) {
      return std::nullopt;
    }
    return absl::StrCat("daemon_requests_", name);
  }
  // When the daemon is quiet (or a rescan's result came), not what it cost.
  constexpr std::string_view kEnded = "ended.";
  constexpr std::string_view kOk = "ok.";
  if ((absl::StartsWith(name, kEnded) && name.size() > kEnded.size()) ||
      (absl::StartsWith(name, kOk) && name.size() > kOk.size()) ||
      name == "lookup_nodes" || name == "root_lookups" || name == "work_left" ||
      name == "dead_connections_gone") {
    return std::nullopt;
  }
  // The daemon's file I/O (dcfs/testonly/io_counts.h), by the file's kind.
  if (absl::StartsWith(name, "io.")) {
    std::string key = absl::StrCat("daemon_", name);
    absl::c_replace(key, '.', '_');
    return key;
  }
  if (name == "steps" || name == "transactions" ||
      name == "durable_transactions" || name == "backing_calls" ||
      name == "cache_durable_points") {
    return absl::StrCat("daemon_", name);
  }
  return InvalidArgumentErrorBuilder() << "unknown counter: " << name;
}

}  // namespace

absl::StatusOr<DaemonCounts> SumDaemonCounters(
    const std::vector<std::string> &files) {
  DaemonCounts result;
  for (const std::string &file : files) {
    for (std::string_view line :
         absl::StrSplit(file, '\n', absl::SkipEmpty())) {
      std::vector<std::string_view> words = absl::StrSplit(line, ' ');
      if (words.size() != 2) {
        return InvalidArgumentErrorBuilder()
               << "invalid counter line: " << line;
      }
      ASSIGN_OR_RETURN(uint64_t value, Number(words[1]));
      ASSIGN_OR_RETURN(std::optional<std::string> key,
                       DaemonCounterKey(words[0], value, line));
      if (key.has_value()) result[*key] += value;
    }
  }
  return result;
}

absl::StatusOr<std::vector<std::pair<std::string, std::string>>>
ReadDaemonCountersFiles(std::string_view directory) {
  ASSIGN_OR_RETURN(std::vector<std::string> names, ListDirectory(directory));
  std::vector<std::pair<std::string, std::string>> files;
  for (const std::string &name : names) {
    if (absl::EndsWith(name, ".tmp")) continue;
    ASSIGN_OR_RETURN(std::string text,
                     ReadFileToString(absl::StrCat(directory, "/", name)));
    files.emplace_back(name, std::move(text));
  }
  return files;
}

std::string DaemonCountsReport(
    const std::vector<std::pair<std::string, std::string>> &files,
    std::string_view shard_word) {
  if (files.empty()) return "";
  std::vector<std::string_view> unreadable;
  DaemonCounts counts;
  for (const auto &[name, text] : files) {
    absl::StatusOr<DaemonCounts> one = SumDaemonCounters({text});
    if (!one.ok()) {
      unreadable.push_back(name);
      continue;
    }
    for (const auto &[key, value] : *one) counts[key] += value;
  }
  std::string report = absl::StrCat("COST-DAEMON-FILES n=", files.size(), "\n",
                                    FormatDaemonCounts(counts), shard_word);
  for (std::string_view name : unreadable) {
    absl::StrAppend(&report, "\nCOST-DAEMON-UNREADABLE file=", name);
  }
  return report;
}

std::string_view MissingCountersVerdict(std::string_view cmdline,
                                        size_t files) {
  if (files > 0) return "";
  for (std::string_view word :
       absl::StrSplit(cmdline, absl::ByAsciiWhitespace(), absl::SkipEmpty())) {
    if (word == "dcfs_counters=required") {
      return "TEST dcfs-cost-counters FAIL (no daemon wrote a counters file)";
    }
  }
  return "";
}

std::string FormatDaemonCounts(const DaemonCounts &counts) {
  std::string line = "COST-DAEMON";
  for (const auto &[key, value] : counts) {
    absl::StrAppend(&line, " ", key, "=", value);
  }
  return line;
}

bool IsTestDisk(std::string_view block_name) {
  return absl::StartsWith(block_name, "vd") ||
         absl::StartsWith(block_name, "sd") ||
         absl::StartsWith(block_name, "loop") ||
         absl::StartsWith(block_name, "ubd");
}

std::optional<int> ScsiLunOf(std::string_view device_link) {
  std::size_t colon = device_link.rfind(':');
  int lun = 0;
  if (colon == std::string_view::npos ||
      !absl::SimpleAtoi(device_link.substr(colon + 1), &lun) || lun < 0) {
    return std::nullopt;
  }
  return lun;
}

bool DiskCountersKnown(std::string_view named_disk,
                       const std::vector<std::string> &counted,
                       const ScsiLuns &luns) {
  if (named_disk.empty()) return true;
  std::string_view device = named_disk.substr(0, named_disk.find(':'));
  auto is_counted = [&counted](std::string_view name) {
    return absl::c_find(counted, name) != counted.end();
  };
  // A virtio-blk disk, vd<letter>, is ubd<letter> on User-Mode Linux.
  if (absl::StartsWith(device, "vd")) {
    return is_counted(device) ||
           is_counted(absl::StrCat("ubd", device.substr(2)));
  }
  if (absl::StartsWith(device, "sd") && device.size() == kScsiDiskNameBytes) {
    return absl::c_any_of(luns, [&](const auto &entry) {
      return entry.second == device[2] - 'a' && is_counted(entry.first);
    });
  }
  return is_counted(device);
}

std::string CostShardWord(std::string_view total, std::string_view index) {
  int shards = 0;
  int shard = 0;
  if (!absl::SimpleAtoi(total, &shards) || !absl::SimpleAtoi(index, &shard) ||
      shards < 1 || shard < 0 || shard >= shards) {
    return "";
  }
  return absl::StrCat(" shard=", shard + 1, "/", shards);
}

std::string CostShardWordFromEnvironment(const Environment &environment) {
  return CostShardWord(environment.Get("GTEST_TOTAL_SHARDS").value_or(""),
                       environment.Get("GTEST_SHARD_INDEX").value_or(""));
}

std::string CostShardWordFromEnvironment() {
  absl::StatusOr<Environment> environment = EnvironmentOfThisProcess();
  if (!environment.ok()) return "";
  return CostShardWordFromEnvironment(*environment);
}

std::string FormatCostLine(
    uint64_t usage, absl::optional_ref<const DiskCounts> counts,
    const absl::flat_hash_map<std::string, uint64_t> &io) {
  // find, never operator[]: an insertion rehashes and frees the slots of the
  // references the other counters were passed by.
  auto counter = [&io](std::string_view name) -> uint64_t {
    auto it = io.find(name);
    return it == io.end() ? 0 : it->second;
  };
  if (!counts.has_value()) {
    return absl::StrFormat(
        "COST cpu_us=%u reads=? writes=? sectors_read=? sectors_written=? "
        "flushes=? dcfs_reads=? dcfs_writes=? dcfs_read_bytes=? "
        "dcfs_write_bytes=?",
        usage);
  }
  return absl::StrFormat(
      "COST cpu_us=%u reads=%u writes=%u sectors_read=%u sectors_written=%u "
      "flushes=%u dcfs_reads=%u dcfs_writes=%u dcfs_read_bytes=%u "
      "dcfs_write_bytes=%u",
      usage, (*counts)[0], (*counts)[1], (*counts)[2],
      (*counts)[kSectorsWrittenIndex], (*counts)[kFlushesIndex],
      counter("rios"), counter("wios"), counter("rbytes"), counter("wbytes"));
}

}  // namespace dcfs
