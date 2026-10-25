// SPDX-License-Identifier: MIT
#include "test/qemu/cost_attribution.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/status.h"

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

}  // namespace

absl::StatusOr<Layout> ReadLayout(std::string_view btf) {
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
  std::string_view strings =
      btf.substr(strings_start, strings_end - strings_start);
  absl::flat_hash_set<std::string_view> structures = {
      "file",     "inode",       "super_block",
      "bio",      "bvec_iter",   "block_device",
      "blkcg_gq", "blkcg",       "cgroup_subsys_state",
      "cgroup",   "kernfs_node", "path",
      "dentry",   "qstr"};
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
  size_t pos = type_start;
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
        // Only whole-byte, non-bitfield members can be kprobe fetchargs.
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

absl::Status CheckTraceStats(std::string_view stats) {
  // Documentation/trace/ftrace.rst: per_cpu/cpu*/stats loss counters.
  absl::flat_hash_set<std::string_view> required = {"overrun", "commit overrun",
                                                    "dropped events"};
  for (std::string_view line : absl::StrSplit(stats, '\n')) {
    size_t colon = line.find(':');
    if (colon == std::string_view::npos) continue;
    auto key = absl::StripAsciiWhitespace(line.substr(0, colon));
    if (!required.erase(key)) continue;
    ASSIGN_OR_RETURN(
        auto value, Number(absl::StripAsciiWhitespace(line.substr(colon + 1))));
    if (value != 0) {
      return absl::StatusBuilder(absl::StatusCode::kDataLoss)
             << "cost attribution lost trace events";
    }
  }
  if (!required.empty()) {
    return InvalidArgumentErrorBuilder() << "missing trace loss counters";
  }
  return absl::OkStatus();
}

absl::Status CheckProbeProfile(std::string_view profile) {
  // Documentation/trace/kprobetrace.rst: name, hits, missed hits.
  absl::flat_hash_set<std::string_view> required = {"file_open", "bio_queue"};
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

absl::StatusOr<Attribution> ReadCostLedger(std::string_view ledger) {
  Attribution result;
  std::vector<std::string_view> lines = absl::StrSplit(ledger, '\n');
  if (lines.size() < 2 || !lines[0].starts_with("raw_bytes=") ||
      !lines[1].starts_with("excluded_bytes="))
    return InvalidArgumentErrorBuilder() << "invalid cost ledger";
  ASSIGN_OR_RETURN(result.raw_bytes, Number(lines[0].substr(10)));
  ASSIGN_OR_RETURN(result.excluded_bytes, Number(lines[1].substr(15)));
  return result;
}

}  // namespace dcfs::cost
