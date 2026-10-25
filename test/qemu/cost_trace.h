// SPDX-License-Identifier: MIT
#ifndef TEST_QEMU_COST_TRACE_H_
#define TEST_QEMU_COST_TRACE_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/status/statusor.h"

namespace dcfs::cost {

struct TraceField {
  size_t offset;
  size_t size;
};
struct TraceFormat {
  uint32_t id = 0;
  std::string name;
  absl::flat_hash_map<std::string, TraceField> fields;
};
struct RawEvent {
  uint64_t timestamp;
  std::string payload;
};

absl::StatusOr<TraceFormat> ReadTraceFormat(std::string_view text);
absl::StatusOr<std::vector<RawEvent>> ReadTracePage(std::string_view page,
                                                    const TraceFormat &header);
// Canonical numeric records with hex-encoded basenames: neither a newline nor
// trace-looking text in a legal filename can become another event.
absl::StatusOr<std::string> CanonicalTrace(
    std::vector<RawEvent> events,
    const absl::flat_hash_map<uint32_t, TraceFormat> &formats);

}  // namespace dcfs::cost
#endif  // TEST_QEMU_COST_TRACE_H_
