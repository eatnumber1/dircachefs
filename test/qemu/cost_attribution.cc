// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/cost_attribution.h"

#include <linux/btf.h>

#include <bit>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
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
#include "absl/strings/strip.h"
#include "absl/types/optional_ref.h"
#include "dcfs/status.h"
#include "dcfs/testonly/files.h"
#include "test/qemu/environment.h"
#include "test/qemu/environment_of_this_process.h"

namespace dcfs {
namespace {

// BTF v1 magic and version as the first u32 of the header (btf.rst 2.1).
constexpr uint32_t kMagicVersion = 0x0001eb9f;

// The u32 words of a BTF type record and of its u32 fields.
constexpr size_t kWordBytes = sizeof(uint32_t);

// Positions of DiskCounts's fields (cost_attribution.h): reads, writes,
// sectors read, sectors written, flushes.
constexpr size_t kSectorsWrittenIndex = 3;
constexpr size_t kFlushesIndex = 4;

// A SCSI disk's name, sdX for the first 26 disks: "sd" and one letter, as the
// sd driver names it (drivers/scsi/sd.c, sd_format_disk_name).
constexpr size_t kScsiDiskNameBytes = 3;

// The four '/'-separated fields of a VFS row's file label:
// <major>:<minor>/<inode>/<generation>/<name>.
constexpr size_t kVfsLabelFields = 4;

// A VFS row's fields: COST-FILE-VFS-{READ,WRITE} file=<label> bytes=N count=N.
constexpr size_t kVfsRowFields = 3;

// A kprobe_profile line: the probe's name, its hits and its missed hits
// (Documentation/trace/kprobetrace.rst).
constexpr size_t kProfileFields = 3;

// The four key=value fields of the VFS meter's first line (ReadVfsCounts).
constexpr size_t kVfsMeterFields = 4;

// The BTF header and a BTF type record, both from linux/btf.h.
constexpr size_t kHeaderBytes = sizeof(btf_header);
constexpr size_t kTypeBytes = sizeof(btf_type);

uint32_t Word(std::string_view data, size_t offset) {
  uint32_t value = 0;
  // BTF u32 encoding, https://docs.kernel.org/bpf/btf.html#type-encoding.
  for (size_t i = 0; i < sizeof(value); ++i) {
    value |= static_cast<uint32_t>(static_cast<unsigned char>(data[offset + i]))
             << (i * CHAR_BIT);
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
  // BTF v1 header, struct btf_header in linux/btf.h, and kind IDs and record
  // lengths:
  // https://www.kernel.org/doc/html/v6.18/bpf/btf.html#btf-type-and-string-encoding
  if (btf.size() < kHeaderBytes || Word(btf, 0) != kMagicVersion) {
    return InvalidArgumentErrorBuilder() << "expected little-endian BTF v1";
  }
  uint64_t header = Word(btf, offsetof(btf_header, hdr_len));
  uint64_t type_start = header + Word(btf, offsetof(btf_header, type_off));
  uint64_t type_end = type_start + Word(btf, offsetof(btf_header, type_len));
  uint64_t strings_start = header + Word(btf, offsetof(btf_header, str_off));
  uint64_t strings_end =
      strings_start + Word(btf, offsetof(btf_header, str_len));
  if (header < kHeaderBytes || type_end > btf.size() ||
      strings_end > btf.size() || type_end > strings_start) {
    return InvalidArgumentErrorBuilder() << "BTF section out of bounds";
  }
  return BtfSections{
      .types = btf.substr(type_start, type_end - type_start),
      .strings = btf.substr(strings_start, strings_end - strings_start)};
}

// The u32 words that follow a type's record, by its kind: the structs of
// linux/btf.h that the kind's record is made of.
absl::StatusOr<size_t> RecordWords(uint32_t kind, size_t count) {
  switch (kind) {
    case BTF_KIND_INT:
    case BTF_KIND_VAR:
    case BTF_KIND_DECL_TAG:
      return 1;
    case BTF_KIND_ARRAY:
      return sizeof(btf_array) / kWordBytes;
    case BTF_KIND_STRUCT:
    case BTF_KIND_UNION:
      return count * (sizeof(btf_member) / kWordBytes);
    case BTF_KIND_ENUM:
      return count * (sizeof(btf_enum) / kWordBytes);
    case BTF_KIND_FUNC_PROTO:
      return count * (sizeof(btf_param) / kWordBytes);
    case BTF_KIND_DATASEC:
      return count * (sizeof(btf_var_secinfo) / kWordBytes);
    case BTF_KIND_ENUM64:
      return count * (sizeof(btf_enum64) / kWordBytes);
    case BTF_KIND_PTR:
    case BTF_KIND_FWD:
    case BTF_KIND_TYPEDEF:
    case BTF_KIND_VOLATILE:
    case BTF_KIND_CONST:
    case BTF_KIND_RESTRICT:
    case BTF_KIND_FUNC:
    case BTF_KIND_FLOAT:
    case BTF_KIND_TYPE_TAG:
      return 0;
    default:
      return InvalidArgumentErrorBuilder() << "unknown BTF kind: " << kind;
  }
}

// One member of a struct or union, by the BTF type id that holds it.
struct Member {
  std::string name;
  uint32_t type;
  uint32_t offset;
};
using Aggregates = absl::flat_hash_map<uint32_t, std::vector<Member>>;

// Adds the members of the struct or union record `info` at `pos` (btf_type
// is already skipped) to `aggregates[id]`.
absl::Status ReadMembers(const BtfSections &sections, size_t pos, uint32_t info,
                         uint32_t id, Aggregates &aggregates) {
  std::string_view btf = sections.types;
  size_t count = BTF_INFO_VLEN(info);
  for (size_t i = 0; i < count; ++i) {
    size_t member = pos + (i * sizeof(btf_member));
    ASSIGN_OR_RETURN(std::string_view name,
                     Name(sections.strings,
                          Word(btf, member + offsetof(btf_member, name_off))));
    uint32_t bits = Word(btf, member + offsetof(btf_member, offset));
    // Byte-offset probe reads cannot represent C bitfields.
    if (bits % CHAR_BIT == 0 &&
        (BTF_INFO_KFLAG(info) == 0u || BTF_MEMBER_BITFIELD_SIZE(bits) == 0u)) {
      aggregates[id].push_back(
          {.name = std::string(name),
           .type = Word(btf, member + offsetof(btf_member, type)),
           .offset = bits / CHAR_BIT});
    }
  }
  return absl::OkStatus();
}

// Records the values of the enum record `info` at `pos` that we read.
absl::Status ReadEnumValues(const BtfSections &sections, size_t pos,
                            uint32_t info, CostLayout &result) {
  absl::flat_hash_set<std::string_view> enums = {
      "BIO_CGROUP_ACCT", "REQ_OP_DISCARD", "__REQ_META"};
  std::string_view btf = sections.types;
  size_t count = BTF_INFO_VLEN(info);
  for (size_t i = 0; i < count; ++i) {
    size_t value = pos + (i * sizeof(btf_enum));
    ASSIGN_OR_RETURN(std::string_view name,
                     Name(sections.strings,
                          Word(btf, value + offsetof(btf_enum, name_off))));
    if (enums.contains(name)) {
      result[absl::StrCat("enum.", name)] =
          Word(btf, value + offsetof(btf_enum, val));
    }
  }
  return absl::OkStatus();
}

// BTF kind-4/5 anonymous aggregates promote their members into the enclosing
// C struct (e.g. Linux 6.18 file.f_path). Follow only anonymous members;
// named pointer fields are fetch steps, never embedded layout to flatten.
// A work list stands in for recursion; each anonymous aggregate on it is a
// step deeper than its parent, so a chain longer than the number of
// aggregates is a cycle.
absl::Status Flatten(const Aggregates &aggregates, uint32_t root,
                     const std::string &prefix, CostLayout &result) {
  struct Step {
    uint32_t current;
    uint32_t base;
    size_t depth;
  };
  std::vector<Step> pending = {{.current = root, .base = 0, .depth = 0}};
  while (!pending.empty()) {
    Step step = pending.back();
    pending.pop_back();
    if (step.depth > aggregates.size()) {
      return InvalidArgumentErrorBuilder() << "cyclic anonymous BTF aggregate";
    }
    auto found = aggregates.find(step.current);
    if (found == aggregates.end()) continue;
    for (const auto &member : found->second) {
      if (member.name.empty()) {
        pending.push_back({.current = member.type,
                           .base = step.base + member.offset,
                           .depth = step.depth + 1});
      } else {
        result[absl::StrCat(prefix, ".", member.name)] =
            step.base + member.offset;
      }
    }
  }
  return absl::OkStatus();
}

// Records struct page's size, which ChoosePageHead reads, from the record of
// the type at `type_pos` (btf_type.size of a struct is its sizeof, btf.rst).
void RecordPageSize(std::string_view btf, size_t type_pos, uint32_t kind,
                    std::string_view name, CostLayout &result) {
  if (kind == BTF_KIND_STRUCT && name == "page") {
    result["sizeof.page"] = Word(btf, type_pos + offsetof(btf_type, size));
  }
}

// The layout of the types of one BTF section (no base section).
absl::StatusOr<CostLayout> ReadTypes(const BtfSections &sections) {
  std::string_view btf = sections.types;
  size_t type_end = btf.size();
  absl::flat_hash_set<std::string_view> structures = {
      "file",     "inode",       "super_block",
      "bio",      "bvec_iter",   "block_device",
      "blkcg_gq", "blkcg",       "cgroup_subsys_state",
      "cgroup",   "kernfs_node", "path",
      "dentry",   "qstr",        "ext4_io_end",
      "bio_vec",  "page",        "address_space"};
  CostLayout result;
  Aggregates aggregates;
  absl::flat_hash_map<std::string, uint32_t> roots;
  uint32_t id = 0;
  size_t pos = 0;
  while (pos < type_end) {
    ++id;
    if (type_end - pos < kTypeBytes) {
      return InvalidArgumentErrorBuilder() << "truncated BTF type";
    }
    ASSIGN_OR_RETURN(
        std::string_view type,
        Name(sections.strings, Word(btf, pos + offsetof(btf_type, name_off))));
    uint32_t info = Word(btf, pos + offsetof(btf_type, info));
    uint32_t kind = BTF_INFO_KIND(info);
    ASSIGN_OR_RETURN(size_t words, RecordWords(kind, BTF_INFO_VLEN(info)));
    pos += kTypeBytes;
    if (words * kWordBytes > type_end - pos) {
      return InvalidArgumentErrorBuilder() << "truncated BTF record";
    }
    if (kind == BTF_KIND_STRUCT || kind == BTF_KIND_UNION) {
      if (structures.contains(type)) roots[std::string(type)] = id;
      RecordPageSize(btf, pos - kTypeBytes, kind, type, result);
      RETURN_IF_ERROR(ReadMembers(sections, pos, info, id, aggregates));
    } else if (kind == BTF_KIND_ENUM) {
      RETURN_IF_ERROR(ReadEnumValues(sections, pos, info, result));
    }
    pos += words * kWordBytes;
  }
  for (const auto &[name, root] : roots) {
    RETURN_IF_ERROR(Flatten(aggregates, root, name, result));
  }
  return result;
}

}  // namespace

absl::StatusOr<CostLayout> ReadLayout(std::string_view btf) {
  ASSIGN_OR_RETURN(auto sections, Sections(btf));
  return ReadTypes(sections);
}

absl::StatusOr<PageHead> ChoosePageHead(const CostLayout &layout,
                                        bool hugetlb_vmemmap_optimized) {
  auto pointer = layout.find("page.compound_head");
  auto info = layout.find("page.compound_info");
  if (pointer != layout.end()) {
    // Linux 6.18 include/linux/page-flags.h, _compound_head: bit 0 of
    // compound_head marks a tail and the rest is the head's address.
    return PageHead{.offset = pointer->second, .mask = false};
  }
  if (info == layout.end()) {
    return InvalidArgumentErrorBuilder()
           << "missing BTF fields page.compound_head and "
              "page.compound_info: this kernel's struct page is unknown";
  }
  // Linux 7.3.9 include/linux/page-flags.h, compound_info_has_mask(): the
  // mask form is the one with CONFIG_HUGETLB_PAGE_OPTIMIZE_VMEMMAP and a
  // power-of-two struct page; otherwise compound_info is the pointer form,
  // which no kernel we run has, so no probe code reads it.
  auto size = layout.find("sizeof.page");
  if (size == layout.end()) {
    return InvalidArgumentErrorBuilder() << "missing BTF size sizeof.page";
  }
  if (!hugetlb_vmemmap_optimized) {
    return InvalidArgumentErrorBuilder()
           << "page.compound_info without "
              "CONFIG_HUGETLB_PAGE_OPTIMIZE_VMEMMAP is the pointer form, "
              "which the cost probe does not read; build the kernel with "
              "that option or add and test that form";
  }
  if (!std::has_single_bit(size->second)) {
    return InvalidArgumentErrorBuilder()
           << "page.compound_info with a struct page of " << size->second
           << " bytes, not a power of two, is the pointer form, which the "
              "cost probe does not read; add and test that form";
  }
  return PageHead{.offset = info->second, .mask = true};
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
    if (fields.empty() || (required.erase(fields[0]) == 0u)) continue;
    if (fields.size() != kProfileFields) {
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
  if (errors != 0) {
    return absl::StatusBuilder(absl::StatusCode::kDataLoss)
           << "cost aggregation kernel errors: " << errors;
  }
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
  if (lines.size() < 2 || !absl::ConsumePrefix(lines.data(), "raw_bytes=") ||
      !absl::ConsumePrefix(&lines[1], "excluded_bytes=")) {
    return InvalidArgumentErrorBuilder() << "invalid cost ledger";
  }
  ASSIGN_OR_RETURN(result.raw_bytes, Number(lines[0]));
  ASSIGN_OR_RETURN(result.excluded_bytes, Number(lines[1]));
  return result;
}

namespace {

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
      name == "lookup_nodes" || name == "root_lookups" ||
      name == "dead_connections_gone") {
    return std::nullopt;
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

namespace {

// One row of the VFS meter's per-file rows, added into `result`.
absl::Status AddVfsRow(std::string_view line, DaemonCounts &result) {
  bool read = absl::ConsumePrefix(&line, "COST-FILE-VFS-READ file=");
  if (!read && !absl::ConsumePrefix(&line, "COST-FILE-VFS-WRITE file=")) {
    return InvalidArgumentErrorBuilder() << "invalid VFS row: " << line;
  }
  std::vector<std::string_view> fields = absl::StrSplit(line, ' ');
  if (fields.size() != kVfsRowFields ||
      !absl::ConsumePrefix(&fields[1], "bytes=") ||
      !absl::ConsumePrefix(&fields[2], "count=")) {
    return InvalidArgumentErrorBuilder() << "invalid VFS row: " << line;
  }
  // <major>:<minor>/<inode>/<generation>/<name>
  std::vector<std::string_view> label =
      absl::StrSplit(fields[0], absl::MaxSplits('/', kVfsLabelFields - 1));
  if (label.size() != kVfsLabelFields) {
    return InvalidArgumentErrorBuilder() << "invalid VFS row: " << line;
  }
  ASSIGN_OR_RETURN(uint64_t bytes, Number(fields[1]));
  ASSIGN_OR_RETURN(uint64_t count, Number(fields[2]));
  if (absl::StartsWith(label[0], "0:")) return absl::OkStatus();
  std::string name(label[kVfsLabelFields - 1]);
  for (char &c : name) {
    if (!absl::ascii_isalnum(c) && c != '.' && c != '-' && c != '+') c = '_';
  }
  std::string_view kind = read ? "read" : "write";
  result[absl::StrCat("daemon_vfs_", kind, "_calls.", name)] += count;
  result[absl::StrCat("daemon_vfs_", kind, "_bytes.", name)] += bytes;
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<DaemonCounts> SumVfsFiles(std::string_view vfs_file) {
  DaemonCounts result;
  std::vector<std::string_view> lines =
      absl::StrSplit(vfs_file, '\n', absl::SkipEmpty());
  // The first line is the meter's totals (ReadVfsCounts).
  for (size_t i = 1; i < lines.size(); ++i) {
    RETURN_IF_ERROR(AddVfsRow(lines[i], result));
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

std::string MissingCountersVerdict(std::string_view cmdline, size_t files) {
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

absl::StatusOr<VfsCounts> ReadVfsCounts(std::string_view vfs) {
  VfsCounts result;
  std::vector<std::string_view> lines = absl::StrSplit(vfs, '\n');
  std::vector<std::string_view> fields = absl::StrSplit(lines[0], ' ');
  if (fields.size() != kVfsMeterFields ||
      !absl::ConsumePrefix(fields.data(), "vfs_reads=") ||
      !absl::ConsumePrefix(&fields[1], "vfs_read_bytes=") ||
      !absl::ConsumePrefix(&fields[2], "vfs_writes=") ||
      !absl::ConsumePrefix(&fields[kVfsMeterFields - 1], "vfs_write_bytes=")) {
    return InvalidArgumentErrorBuilder() << "invalid vfs meter";
  }
  ASSIGN_OR_RETURN(result.reads, Number(fields[0]));
  ASSIGN_OR_RETURN(result.read_bytes, Number(fields[1]));
  ASSIGN_OR_RETURN(result.writes, Number(fields[2]));
  ASSIGN_OR_RETURN(result.write_bytes, Number(fields[kVfsMeterFields - 1]));
  return result;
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

std::string FormatCostLine(uint64_t usage,
                           absl::optional_ref<const DiskCounts> counts,
                           const absl::flat_hash_map<std::string, uint64_t> &io,
                           uint64_t excluded,
                           absl::optional_ref<const VfsCounts> vfs) {
  // find, never operator[]: an insertion rehashes and frees the slots of the
  // references the other counters were passed by.
  auto counter = [&io](std::string_view name) -> uint64_t {
    auto it = io.find(name);
    return it == io.end() ? 0 : it->second;
  };
  std::string base;
  if (counts.has_value()) {
    base = absl::StrFormat(
        "COST cpu_us=%u reads=%u writes=%u sectors_read=%u sectors_written=%u "
        "flushes=%u dcfs_reads=%u dcfs_writes=%u dcfs_read_bytes=%u "
        "dcfs_write_bytes=%u",
        usage, (*counts)[0], (*counts)[1], (*counts)[2],
        (*counts)[kSectorsWrittenIndex], (*counts)[kFlushesIndex],
        counter("rios"), counter("wios"), counter("rbytes"),
        counter("wbytes") - excluded);
  } else {
    base = absl::StrFormat(
        "COST cpu_us=%u reads=? writes=? sectors_read=? sectors_written=? "
        "flushes=? dcfs_reads=? dcfs_writes=? dcfs_read_bytes=? "
        "dcfs_write_bytes=?",
        usage);
  }
  // An absent meter prints ?, not 0: a 0 would read as a measured "no I/O".
  if (!vfs.has_value()) {
    return absl::StrCat(base,
                        " dcfs_vfs_reads=? dcfs_vfs_read_bytes=? "
                        "dcfs_vfs_writes=? dcfs_vfs_write_bytes=?");
  }
  return absl::StrCat(base, " dcfs_vfs_reads=", vfs->reads,
                      " dcfs_vfs_read_bytes=", vfs->read_bytes,
                      " dcfs_vfs_writes=", vfs->writes,
                      " dcfs_vfs_write_bytes=", vfs->write_bytes);
}

}  // namespace dcfs
