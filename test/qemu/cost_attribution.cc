// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/cost_attribution.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "absl/types/optional_ref.h"
#include "dcfs/status.h"
#include "dcfs/testonly/files.h"

namespace dcfs::cost {
namespace {

uint32_t Word(std::string_view data, size_t offset) {
  uint32_t value = 0;
  // BTF u32 encoding, https://docs.kernel.org/bpf/btf.html#type-encoding.
  for (size_t i = 0; i < sizeof(value); ++i) {
    value |= static_cast<uint32_t>(static_cast<unsigned char>(data[offset + i]))
             << (i * 8);
  }
  return value;
}

absl::StatusOr<std::string_view> Name(std::string_view strings,
                                      uint32_t offset) {
  if (offset >= strings.size()) {
    return InvalidArgumentErrorBuilder() << "BTF name offset out of bounds";
  }
  size_t end = strings.find('\0', offset);
  if (end == std::string_view::npos) {
    return InvalidArgumentErrorBuilder() << "unterminated BTF name";
  }
  return strings.substr(offset, end - offset);
}

absl::StatusOr<uint64_t> Number(std::string_view value) {
  uint64_t result = 0;
  if (!absl::SimpleAtoi(value, &result)) {
    return InvalidArgumentErrorBuilder() << "invalid trace number: " << value;
  }
  return result;
}

struct BtfSections {
  std::string_view types;
  std::string_view strings;
};

absl::StatusOr<BtfSections> Sections(std::string_view btf) {
  // BTF v1 header, kind IDs and record lengths:
  // https://www.kernel.org/doc/html/v6.18/bpf/btf.html#btf-type-and-string-encoding
  constexpr size_t kHeaderBytes = 24;
  constexpr uint32_t kMagicVersion = 0x0001eb9f;
  if (btf.size() < kHeaderBytes || Word(btf, 0) != kMagicVersion) {
    return InvalidArgumentErrorBuilder() << "expected little-endian BTF v1";
  }
  uint64_t header = Word(btf, 4);
  uint64_t type_start = header + Word(btf, 8);
  uint64_t type_end = type_start + Word(btf, 12);
  uint64_t strings_start = header + Word(btf, 16);
  uint64_t strings_end = strings_start + Word(btf, 20);
  if (header < kHeaderBytes || type_end > btf.size() ||
      strings_end > btf.size() || type_end > strings_start) {
    return InvalidArgumentErrorBuilder() << "BTF section out of bounds";
  }
  return BtfSections{btf.substr(type_start, type_end - type_start),
                     btf.substr(strings_start, strings_end - strings_start)};
}

void AppendWord(std::string &out, uint32_t value) {
  for (size_t byte = 0; byte < sizeof(value); ++byte)
    out.push_back(static_cast<char>(value >> (byte * 8)));
}

}  // namespace

absl::StatusOr<Layout> ReadLayout(std::string_view btf, std::string_view base) {
  ASSIGN_OR_RETURN(auto sections, Sections(btf));
  if (!base.empty()) {
    ASSIGN_OR_RETURN(auto base_sections, Sections(base));
    // Documentation/bpf/btf.rst, ".BTF.base section": split types follow
    // the base IDs and share its string-offset namespace. Concatenate both
    // tables without relocating IDs or names. sysfs supplies the module BTF
    // already resolved against this running kernel, not a different build.
    const size_t type_size = base_sections.types.size() + sections.types.size();
    const size_t string_size =
        base_sections.strings.size() + sections.strings.size();
    if (type_size > std::numeric_limits<uint32_t>::max() ||
        string_size > std::numeric_limits<uint32_t>::max())
      return InvalidArgumentErrorBuilder()
             << "combined BTF section exceeds u32";
    std::string merged;
    // BTF v1's six u32 header words: magic/version/flags, header length,
    // type offset/length, string offset/length (btf.rst section 2.1).
    for (uint32_t word :
         {0x0001eb9fU, 24U, 0U, static_cast<uint32_t>(type_size),
          static_cast<uint32_t>(type_size), static_cast<uint32_t>(string_size)})
      AppendWord(merged, word);
    absl::StrAppend(&merged, base_sections.types, sections.types,
                    base_sections.strings, sections.strings);
    return ReadLayout(merged);
  }
  const std::string_view strings = sections.strings;
  btf = sections.types;
  const size_t type_end = btf.size();
  absl::flat_hash_set<std::string_view> structures = {
      "file",     "inode",       "super_block",
      "bio",      "bvec_iter",   "block_device",
      "blkcg_gq", "blkcg",       "cgroup_subsys_state",
      "cgroup",   "kernfs_node", "path",
      "dentry",   "qstr",        "ext4_io_end",
      "bio_vec",  "page",        "address_space"};
  absl::flat_hash_set<std::string_view> enums = {
      "BIO_CGROUP_ACCT", "REQ_OP_DISCARD", "__REQ_META"};
  Layout result;
  struct Member {
    std::string name;
    uint32_t type;
    uint32_t offset;
  };
  absl::flat_hash_map<uint32_t, std::vector<Member>> aggregates;
  absl::flat_hash_map<std::string, uint32_t> roots;
  uint32_t id = 0;
  size_t pos = 0;
  while (pos < type_end) {
    ++id;
    // Every BTF type starts with three u32 words.
    constexpr size_t kTypeBytes = 12;
    if (type_end - pos < kTypeBytes) {
      return InvalidArgumentErrorBuilder() << "truncated BTF type";
    }
    ASSIGN_OR_RETURN(std::string_view type, Name(strings, Word(btf, pos)));
    uint32_t info = Word(btf, pos + 4);
    uint32_t kind = (info >> 24) & 31;
    size_t count = info & 65535;
    size_t words = 0;
    switch (kind) {
      case 1:
      case 14:
      case 17:
        words = 1;
        break;
      case 3:
        words = 3;
        break;
      case 4:
      case 5:
      case 15:
      case 19:
        words = 3 * count;
        break;
      case 6:
      case 13:
        words = 2 * count;
        break;
      case 2:
      case 7:
      case 8:
      case 9:
      case 10:
      case 11:
      case 12:
      case 16:
      case 18:
        break;
      default:
        return InvalidArgumentErrorBuilder() << "unknown BTF kind: " << kind;
    }
    pos += kTypeBytes;
    if (words * sizeof(uint32_t) > type_end - pos) {
      return InvalidArgumentErrorBuilder() << "truncated BTF record";
    }
    if (kind == 4 || kind == 5) {
      if (structures.contains(type)) roots[std::string(type)] = id;
      for (size_t i = 0; i < count; ++i) {
        size_t member = pos + i * kTypeBytes;
        ASSIGN_OR_RETURN(std::string_view name,
                         Name(strings, Word(btf, member)));
        uint32_t bits = Word(btf, member + 8);
        // Byte-offset probe reads cannot represent C bitfields.
        if (bits % 8 == 0 && (!(info >> 31) || !(bits >> 24))) {
          aggregates[id].push_back(
              {std::string(name), Word(btf, member + 4), bits / 8});
        }
      }
    } else if (kind == 6) {
      for (size_t i = 0; i < count; ++i) {
        ASSIGN_OR_RETURN(std::string_view name,
                         Name(strings, Word(btf, pos + i * 8)));
        if (enums.contains(name)) {
          result[absl::StrCat("enum.", name)] = Word(btf, pos + i * 8 + 4);
        }
      }
    }
    pos += words * sizeof(uint32_t);
  }
  // BTF kind-4/5 anonymous aggregates promote their members into the enclosing
  // C struct (e.g. Linux 6.18 file.f_path). Follow only anonymous members;
  // named pointer fields are fetch steps, never embedded layout to flatten.
  auto flatten = [&](auto &self, uint32_t current, const std::string &prefix,
                     uint32_t base, size_t depth) -> absl::Status {
    if (depth > aggregates.size())
      return InvalidArgumentErrorBuilder() << "cyclic anonymous BTF aggregate";
    auto found = aggregates.find(current);
    if (found == aggregates.end()) return absl::OkStatus();
    for (const auto &member : found->second) {
      if (member.name.empty()) {
        RETURN_IF_ERROR(
            self(self, member.type, prefix, base + member.offset, depth + 1));
      } else {
        result[absl::StrCat(prefix, ".", member.name)] = base + member.offset;
      }
    }
    return absl::OkStatus();
  };
  for (const auto &[name, root] : roots)
    RETURN_IF_ERROR(flatten(flatten, root, name, 0, 0));
  return result;
}

absl::Status CheckProbeProfile(std::string_view profile) {
  // Documentation/trace/kprobetrace.rst: name, hits, missed hits.
  absl::flat_hash_set<std::string_view> required = {
      "file_open",        "bio_queue",        "vfs_read_entry",
      "vfs_write_entry",  "vfs_readv_entry",  "vfs_writev_entry",
      "vfs_read_return",  "vfs_write_return", "vfs_readv_return",
      "vfs_writev_return"};
  for (std::string_view line : absl::StrSplit(profile, '\n')) {
    std::vector<std::string_view> fields =
        absl::StrSplit(line, absl::ByAsciiWhitespace(), absl::SkipEmpty());
    if (fields.empty() || !required.erase(fields[0])) continue;
    if (fields.size() != 3) {
      return InvalidArgumentErrorBuilder() << "invalid kprobe profile";
    }
    ASSIGN_OR_RETURN(auto missed, Number(fields[2]));
    if (missed != 0) {
      return absl::StatusBuilder(absl::StatusCode::kDataLoss)
             << "cost attribution missed a kernel probe";
    }
  }
  if (!required.empty()) {
    return InvalidArgumentErrorBuilder() << "missing cost probes: " << profile;
  }
  return absl::OkStatus();
}

absl::Status ReconcileWrites(const Attribution &result, uint64_t counted) {
  if (result.raw_bytes != counted || result.excluded_bytes > counted) {
    return absl::StatusBuilder(absl::StatusCode::kDataLoss)
           << "cost attribution mismatch: traced " << result.raw_bytes
           << ", cgroup " << counted;
  }
  return absl::OkStatus();
}

absl::Status CheckAggregationErrors(uint64_t errors) {
  if (errors != 0)
    return absl::StatusBuilder(absl::StatusCode::kDataLoss)
           << "cost aggregation kernel errors: " << errors;
  return absl::OkStatus();
}

void AddReadBio(Attribution &result, std::string_view file, uint64_t bytes,
                uint64_t count) {
  auto &sum = result.reads[std::string(file.empty() ? "unattributed" : file)];
  sum.bytes += bytes;
  sum.count += count;
}

absl::StatusOr<Attribution> ReadCostLedger(std::string_view ledger) {
  Attribution result;
  std::vector<std::string_view> lines = absl::StrSplit(ledger, '\n');
  if (lines.size() < 2 || !absl::ConsumePrefix(&lines[0], "raw_bytes=") ||
      !absl::ConsumePrefix(&lines[1], "excluded_bytes="))
    return InvalidArgumentErrorBuilder() << "invalid cost ledger";
  ASSIGN_OR_RETURN(result.raw_bytes, Number(lines[0]));
  ASSIGN_OR_RETURN(result.excluded_bytes, Number(lines[1]));
  return result;
}

absl::StatusOr<DaemonCounts> SumDaemonCounters(
    const std::vector<std::string> &files) {
  DaemonCounts result;
  for (const std::string &file : files) {
    for (std::string_view line :
         absl::StrSplit(file, '\n', absl::SkipEmpty())) {
      std::vector<std::string_view> words = absl::StrSplit(line, ' ');
      if (words.size() != 2)
        return InvalidArgumentErrorBuilder()
               << "invalid counter line: " << line;
      ASSIGN_OR_RETURN(uint64_t value, Number(words[1]));
      std::string_view name = words[0];
      std::string key;
      if (absl::ConsumePrefix(&name, "request.")) {
        if (name.empty())
          return InvalidArgumentErrorBuilder()
                 << "invalid counter line: " << line;
        // The file has a line for every opcode: one that never came is no
        // count.
        if (name == "FORGET" || name == "BATCH_FORGET" || value == 0) continue;
        key = absl::StrCat("daemon_requests_", name);
      } else if (absl::StartsWith(name, "ended.") && name.size() > 6) {
        // When the daemon is quiet, not what it cost.
        continue;
      } else if (name == "lookup_nodes") {
        continue;
      } else if (name == "steps" || name == "transactions" ||
                 name == "durable_transactions" || name == "backing_calls" ||
                 name == "cache_durable_points") {
        key = absl::StrCat("daemon_", name);
      } else {
        return InvalidArgumentErrorBuilder() << "unknown counter: " << name;
      }
      result[key] += value;
    }
  }
  return result;
}

absl::StatusOr<DaemonCounts> SumVfsFiles(std::string_view vfs_file) {
  DaemonCounts result;
  std::vector<std::string_view> lines =
      absl::StrSplit(vfs_file, '\n', absl::SkipEmpty());
  // The first line is the meter's totals (ReadVfsCounts).
  for (size_t i = 1; i < lines.size(); ++i) {
    std::string_view line = lines[i];
    bool read = absl::ConsumePrefix(&line, "COST-FILE-VFS-READ file=");
    if (!read && !absl::ConsumePrefix(&line, "COST-FILE-VFS-WRITE file=")) {
      return InvalidArgumentErrorBuilder() << "invalid VFS row: " << line;
    }
    std::vector<std::string_view> fields = absl::StrSplit(line, ' ');
    if (fields.size() != 3 || !absl::ConsumePrefix(&fields[1], "bytes=") ||
        !absl::ConsumePrefix(&fields[2], "count="))
      return InvalidArgumentErrorBuilder() << "invalid VFS row: " << line;
    // <major>:<minor>/<inode>/<generation>/<name>
    std::vector<std::string_view> label =
        absl::StrSplit(fields[0], absl::MaxSplits('/', 3));
    if (label.size() != 4)
      return InvalidArgumentErrorBuilder() << "invalid VFS row: " << line;
    ASSIGN_OR_RETURN(uint64_t bytes, Number(fields[1]));
    ASSIGN_OR_RETURN(uint64_t count, Number(fields[2]));
    if (absl::StartsWith(label[0], "0:")) continue;
    std::string name(label[3]);
    for (char &c : name) {
      if (!absl::ascii_isalnum(c) && c != '.' && c != '-' && c != '+') c = '_';
    }
    const char *kind = read ? "read" : "write";
    result[absl::StrCat("daemon_vfs_", kind, "_calls.", name)] += count;
    result[absl::StrCat("daemon_vfs_", kind, "_bytes.", name)] += bytes;
  }
  return result;
}

absl::StatusOr<std::vector<std::pair<std::string, std::string>>>
ReadDaemonCountersFiles(std::string_view directory) {
  ASSIGN_OR_RETURN(std::vector<std::string> names,
                   dcfs::testonly::ListDirectory(directory));
  std::vector<std::pair<std::string, std::string>> files;
  for (const std::string &name : names) {
    if (absl::EndsWith(name, ".tmp")) continue;
    ASSIGN_OR_RETURN(std::string text, dcfs::testonly::ReadFileToString(
                                           absl::StrCat(directory, "/", name)));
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

std::string FormatDaemonCounts(const DaemonCounts &counts) {
  std::string line = "COST-DAEMON";
  for (const auto &[key, value] : counts)
    absl::StrAppend(&line, " ", key, "=", value);
  return line;
}

absl::StatusOr<VfsCounts> ReadVfsCounts(std::string_view vfs) {
  VfsCounts result;
  std::vector<std::string_view> lines = absl::StrSplit(vfs, '\n');
  std::vector<std::string_view> fields = absl::StrSplit(lines[0], ' ');
  if (fields.size() != 4 || !absl::ConsumePrefix(&fields[0], "vfs_reads=") ||
      !absl::ConsumePrefix(&fields[1], "vfs_read_bytes=") ||
      !absl::ConsumePrefix(&fields[2], "vfs_writes=") ||
      !absl::ConsumePrefix(&fields[3], "vfs_write_bytes="))
    return InvalidArgumentErrorBuilder() << "invalid vfs meter";
  ASSIGN_OR_RETURN(result.reads, Number(fields[0]));
  ASSIGN_OR_RETURN(result.read_bytes, Number(fields[1]));
  ASSIGN_OR_RETURN(result.writes, Number(fields[2]));
  ASSIGN_OR_RETURN(result.write_bytes, Number(fields[3]));
  return result;
}

bool IsTestDisk(std::string_view block_name) {
  return absl::StartsWith(block_name, "vd") ||
         absl::StartsWith(block_name, "sd") ||
         absl::StartsWith(block_name, "loop") ||
         absl::StartsWith(block_name, "ubd");
}

std::optional<int> ScsiLunOf(std::string_view device_link) {
  const std::size_t colon = device_link.rfind(':');
  int lun;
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
  const std::string_view device = named_disk.substr(0, named_disk.find(':'));
  auto is_counted = [&counted](std::string_view name) {
    return absl::c_find(counted, name) != counted.end();
  };
  // A virtio-blk disk, vd<letter>, is ubd<letter> on User-Mode Linux.
  if (absl::StartsWith(device, "vd")) {
    return is_counted(device) ||
           is_counted(absl::StrCat("ubd", device.substr(2)));
  }
  if (absl::StartsWith(device, "sd") && device.size() == 3) {
    for (const auto &[name, lun] : luns) {
      if (lun == device[2] - 'a' && is_counted(name)) return true;
    }
    return false;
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

std::string CostShardWordFromEnvironment() {
  const char *total = std::getenv("GTEST_TOTAL_SHARDS");
  const char *index = std::getenv("GTEST_SHARD_INDEX");
  return CostShardWord(total == nullptr ? "" : total,
                       index == nullptr ? "" : index);
}

std::string FormatCostLine(uint64_t usage,
                           absl::optional_ref<const DiskCounts> counts,
                           const absl::flat_hash_map<std::string, uint64_t> &io,
                           uint64_t excluded,
                           absl::optional_ref<const VfsCounts> vfs) {
  // find, never operator[]: an insertion rehashes and frees the slots of the
  // references the other counters were passed by.
  auto counter = [&io](const char *name) -> uint64_t {
    auto it = io.find(name);
    return it == io.end() ? 0 : it->second;
  };
  std::string base;
  if (counts.has_value()) {
    base = absl::StrFormat(
        "COST cpu_us=%u reads=%u writes=%u sectors_read=%u sectors_written=%u "
        "flushes=%u dcfs_reads=%u dcfs_writes=%u dcfs_read_bytes=%u "
        "dcfs_write_bytes=%u",
        usage, (*counts)[0], (*counts)[1], (*counts)[2], (*counts)[3],
        (*counts)[4], counter("rios"), counter("wios"), counter("rbytes"),
        counter("wbytes") - excluded);
  } else {
    base = absl::StrFormat(
        "COST cpu_us=%u reads=? writes=? sectors_read=? sectors_written=? "
        "flushes=? dcfs_reads=? dcfs_writes=? dcfs_read_bytes=? "
        "dcfs_write_bytes=?",
        usage);
  }
  // An absent meter prints ?, not 0: a 0 would read as a measured "no I/O".
  if (!vfs.has_value())
    return absl::StrCat(base,
                        " dcfs_vfs_reads=? dcfs_vfs_read_bytes=? "
                        "dcfs_vfs_writes=? dcfs_vfs_write_bytes=?");
  return absl::StrCat(base, " dcfs_vfs_reads=", vfs->reads,
                      " dcfs_vfs_read_bytes=", vfs->read_bytes,
                      " dcfs_vfs_writes=", vfs->writes,
                      " dcfs_vfs_write_bytes=", vfs->write_bytes);
}

}  // namespace dcfs::cost
