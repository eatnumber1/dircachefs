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
#include "absl/strings/match.h"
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

absl::StatusOr<uint64_t> Field(std::string_view data, std::string_view key) {
  std::string prefix = absl::StrCat(" ", key, "=");
  size_t start = data.find(prefix);
  if (start == std::string_view::npos) {
    return InvalidArgumentErrorBuilder() << "missing trace field: " << key;
  }
  data.remove_prefix(start + prefix.size());
  return Number(data.substr(0, data.find(' ')));
}

std::string Device(uint64_t encoded) {
  // Kernel dev_t has 20 minor bits (include/linux/kdev_t.h, MINORBITS).
  constexpr uint32_t kMinorBits = 20;
  return absl::StrCat(encoded >> kMinorBits, ":",
                      encoded & ((uint64_t{1} << kMinorBits) - 1));
}

absl::StatusOr<std::string> Ext4Key(std::string_view data) {
  std::vector<std::string_view> words =
      absl::StrSplit(data, ' ', absl::SkipEmpty());
  if (words.size() < 4 || words[0] != "dev" || words[2] != "ino") {
    return InvalidArgumentErrorBuilder() << "invalid ext4 inode event";
  }
  std::vector<std::string_view> dev = absl::StrSplit(words[1], ',');
  if (dev.size() != 2) {
    return InvalidArgumentErrorBuilder() << "invalid ext4 device";
  }
  ASSIGN_OR_RETURN(uint64_t major, Number(dev[0]));
  ASSIGN_OR_RETURN(uint64_t minor, Number(dev[1]));
  ASSIGN_OR_RETURN(uint64_t ino, Number(words[3]));
  return absl::StrCat(major, ":", minor, "#", ino);
}

absl::StatusOr<uint32_t> Constant(const Layout &layout, std::string_view key) {
  auto found = layout.find(key);
  if (found == layout.end()) {
    return InvalidArgumentErrorBuilder() << "missing BTF field: " << key;
  }
  return found->second;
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
      "file",     "inode",      "super_block",
      "bio",      "bvec_iter",  "block_device",
      "blkcg_gq", "blkcg",      "cgroup_subsys_state",
      "cgroup",   "kernfs_node"};
  absl::flat_hash_set<std::string_view> enums = {
      "BIO_CGROUP_ACCT", "REQ_OP_DISCARD", "__REQ_META"};
  Layout result;
  size_t pos = type_start;
  while (pos < type_end) {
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
    if (kind == 4 && structures.contains(type)) {
      for (size_t i = 0; i < count; ++i) {
        size_t member = pos + i * kTypeBytes;
        ASSIGN_OR_RETURN(std::string_view name,
                         Name(strings, Word(btf, member)));
        uint32_t bits = Word(btf, member + 8);
        // Only whole-byte, non-bitfield members can be kprobe fetchargs.
        if (!name.empty() && bits % 8 == 0 &&
            (!(info >> 31) || !(bits >> 24))) {
          result[absl::StrCat(type, ".", name)] = bits / 8;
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

absl::StatusOr<Attribution> AttributeWrites(std::string_view trace,
                                            std::string_view devices,
                                            uint64_t cgroup_id,
                                            const Layout &layout) {
  ASSIGN_OR_RETURN(uint32_t acct, Constant(layout, "enum.BIO_CGROUP_ACCT"));
  ASSIGN_OR_RETURN(uint32_t meta, Constant(layout, "enum.__REQ_META"));
  ASSIGN_OR_RETURN(uint32_t discard, Constant(layout, "enum.REQ_OP_DISCARD"));
  // bi_flags is u16; bi_opf is u32 (include/linux/blk_types.h).
  if (acct >= 16 || meta >= 32) {
    return InvalidArgumentErrorBuilder() << "BTF bio flag outside its field";
  }
  absl::flat_hash_set<std::string_view> wanted =
      absl::StrSplit(devices, absl::ByAnyChar(" \n"), absl::SkipEmpty());
  absl::flat_hash_map<std::string, std::string> names;
  absl::flat_hash_map<std::string, std::string> active;
  Attribution result;
  for (std::string_view line : absl::StrSplit(trace, '\n')) {
    size_t event_pos = line.find(": ");
    if (event_pos == std::string_view::npos) continue;
    std::string_view event = line.substr(event_pos + 2);
    if (!absl::StartsWith(event, "file_open: ") &&
        !absl::StartsWith(event, "ext4_writepages: ") &&
        !absl::StartsWith(event, "ext4_writepages_result: ") &&
        !absl::StartsWith(event, "ext4_evict_inode: ") &&
        !absl::StartsWith(event, "bio_queue: "))
      continue;
    std::string_view task =
        absl::StripAsciiWhitespace(line.substr(0, line.find('[')));
    std::string pid(task.substr(task.rfind('-') + 1));
    std::string_view data = event.substr(event.find(": ") + 2);
    if (absl::StartsWith(event, "file_open: ")) {
      ASSIGN_OR_RETURN(uint64_t dev, Field(data, "dev"));
      ASSIGN_OR_RETURN(uint64_t ino, Field(data, "ino"));
      constexpr std::string_view kName = " name_hex=";
      size_t start = data.find(kName);
      if (start == std::string_view::npos) {
        return InvalidArgumentErrorBuilder() << "unreadable kernel filename";
      }
      names[absl::StrCat(Device(dev), "#", ino)] =
          data.substr(start + kName.size());
    } else if (absl::StartsWith(event, "ext4_writepages: ")) {
      ASSIGN_OR_RETURN(active[pid], Ext4Key(data));
    } else if (absl::StartsWith(event, "ext4_writepages_result: ")) {
      active.erase(pid);
    } else if (absl::StartsWith(event, "ext4_evict_inode: ")) {
      ASSIGN_OR_RETURN(std::string key, Ext4Key(data));
      names.erase(key);
    } else {
      ASSIGN_OR_RETURN(uint64_t dev, Field(data, "dev"));
      ASSIGN_OR_RETURN(uint64_t cg, Field(data, "cgid"));
      ASSIGN_OR_RETURN(uint64_t op, Field(data, "op"));
      ASSIGN_OR_RETURN(uint64_t flags, Field(data, "flags"));
      // REQ_OP_BITS=8, include/linux/blk_types.h. Match the byte charge,
      // ignoring split bios already charged by blk_cgroup_bio_start.
      std::string device = Device(dev);
      // blk_cgroup_io_type tests discard first, then op_is_write (bit zero).
      if (!wanted.contains(device) || cg != cgroup_id || !(op & 1) ||
          (op & 255) == discard || (flags & (uint64_t{1} << acct)))
        continue;
      ASSIGN_OR_RETURN(uint64_t bytes, Field(data, "bytes"));
      result.raw_bytes += bytes;
      std::string ino = "-";
      std::string name = "<unattributed>";
      auto wb = active.find(pid);
      if (wb != active.end() && absl::StartsWith(wb->second, device + "#") &&
          !(op & (uint64_t{1} << meta))) {
        ino = wb->second.substr(wb->second.find('#') + 1);
        auto path = names.find(wb->second);
        if (path != names.end()) name = path->second;
      }
      // ASCII "-shm", hex-encoded so legal filename bytes cannot delimit
      // records. Names arrive from length-delimited binary trace events.
      if (absl::EndsWith(name, "2d73686d")) result.excluded_bytes += bytes;
      absl::StrAppend(&result.ledger, device, "\t", ino, "\t", name, "\t",
                      bytes, "\n");
    }
  }
  return result;
}

}  // namespace dcfs::cost
