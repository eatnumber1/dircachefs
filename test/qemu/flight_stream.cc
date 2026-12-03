// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/flight_stream.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_builder.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/status.h"
#include "test/qemu/flight_decoder.h"

namespace dcfs::testonly {
namespace {

// FLT1 layout documented by EncodeFlightFrame in flight_stream.h.
constexpr uint32_t kMagic = 0x31544c46;
constexpr size_t kFrameHeaderBytes = 12;
// A trace_pipe_raw read returns at most one page, 4096 bytes on x86_64
// (ring_buffer.c, Linux v6.18.59; flight_decoder.cc).
constexpr size_t kMaxPageBytes = 4096;

constexpr uint32_t LittleEndian(std::string_view bytes, size_t offset,
                                size_t width) {
  uint32_t value = 0;
  for (size_t i = 0; i < width; ++i) {
    value |= static_cast<uint32_t>(static_cast<uint8_t>(bytes[offset + i]))
             << (8 * i);
  }
  return value;
}

}  // namespace

std::string EncodeFlightFrame(uint16_t cpu, std::string_view page) {
  std::string out;
  out.reserve(kFrameHeaderBytes + page.size());
  AppendLittleEndian(out, kMagic, 4);
  AppendLittleEndian(out, cpu, 2);
  AppendLittleEndian(out, static_cast<uint32_t>(page.size()), 2);
  AppendLittleEndian(out, static_cast<uint32_t>(FlightRecordKind::kPage), 4);
  out.append(page);
  return out;
}

absl::StatusOr<std::string> EncodeFlightRecord(FlightRecordKind kind,
                                               std::string_view text) {
  if (text.empty() || text.size() > kMaxPageBytes) {
    return absl::InvalidArgumentError(absl::StrCat(
        "a text record holds 1..", kMaxPageBytes, " bytes, not ", text.size()));
  }
  std::string out;
  out.reserve(kFrameHeaderBytes + text.size());
  AppendLittleEndian(out, kMagic, 4);
  AppendLittleEndian(out, 0, 2);
  AppendLittleEndian(out, static_cast<uint32_t>(text.size()), 2);
  AppendLittleEndian(out, static_cast<uint32_t>(kind), 4);
  out.append(text);
  return out;
}

absl::StatusOr<FlightStream> DecodeFlightStream(std::string_view bytes) {
  FlightStream out;
  size_t frame = 0;
  while (!bytes.empty()) {
    ++frame;
    if (bytes.size() < kFrameHeaderBytes) {
      out.cut = true;
      break;
    }
    if (LittleEndian(bytes, 0, 4) != kMagic) {
      return InvalidArgumentErrorBuilder()
             << "frame " << frame << ": bad magic";
    }
    uint32_t kind = LittleEndian(bytes, 8, 4);
    if (kind > static_cast<uint32_t>(FlightRecordKind::kStats)) {
      return InvalidArgumentErrorBuilder()
             << "frame " << frame << ": unknown kind " << kind;
    }
    auto cpu = static_cast<uint16_t>(LittleEndian(bytes, 4, 2));
    size_t length = LittleEndian(bytes, 6, 2);
    if (length == 0 || length > kMaxPageBytes) {
      return InvalidArgumentErrorBuilder()
             << "frame " << frame << ": invalid length " << length;
    }
    bytes.remove_prefix(kFrameHeaderBytes);
    if (bytes.size() < length) {
      out.cut = true;
      break;
    }
    std::string_view payload = bytes.substr(0, length);
    bytes.remove_prefix(length);

    if (kind == static_cast<uint32_t>(FlightRecordKind::kSetup)) {
      out.setup = std::string(payload);
      continue;
    }
    if (kind == static_cast<uint32_t>(FlightRecordKind::kStats)) {
      out.stats = std::string(payload);
      continue;
    }

    auto page = DecodeFlightPage(payload);
    if (!page.ok()) {
      return absl::StatusBuilder(page.status()) << " in frame " << frame;
    }

    out.missed_events += page->missed_count;
    if (page->missed_events && page->missed_count == 0) {
      // RB_MISSED_EVENTS without RB_MISSED_STORED (ring_buffer.c, Linux
      // v6.18.59) says events were lost and not how many: at least one, and
      // zero would report a lossless stream.
      ++out.missed_events;
    }
    for (auto &event : page->events) {
      out.events.push_back({cpu, event.timestamp, std::move(event.payload)});
    }
  }
  absl::c_stable_sort(out.events, [](const auto &a, const auto &b) {
    return std::tie(a.timestamp, a.cpu) < std::tie(b.timestamp, b.cpu);
  });
  return out;
}

}  // namespace dcfs::testonly
