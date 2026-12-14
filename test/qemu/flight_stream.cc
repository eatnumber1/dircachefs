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
// The fields of the 12 byte header: magic (4 bytes), cpu (2), payload length
// (2), kind (4), all little-endian.
constexpr size_t kMagicBytes = 4;
constexpr size_t kCpuBytes = 2;
constexpr size_t kLengthBytes = 2;
constexpr size_t kKindBytes = 4;
constexpr size_t kCpuOffset = kMagicBytes;
constexpr size_t kLengthOffset = kCpuOffset + kCpuBytes;
constexpr size_t kKindOffset = kLengthOffset + kLengthBytes;
constexpr size_t kFrameHeaderBytes = kKindOffset + kKindBytes;
// The bits in a byte (CHAR_BIT, 8 on x86_64, the only target of the stream).
constexpr int kBitsPerByte = 8;
// A trace_pipe_raw read returns at most one page, 4096 bytes on x86_64
// (ring_buffer.c, Linux v6.18.59; flight_decoder.cc).
constexpr size_t kMaxPageBytes = 4096;

constexpr uint32_t LittleEndian(std::string_view bytes, size_t offset,
                                size_t width) {
  uint32_t value = 0;
  for (size_t i = 0; i < width; ++i) {
    value |= static_cast<uint32_t>(static_cast<uint8_t>(bytes[offset + i]))
             << (kBitsPerByte * i);
  }
  return value;
}

struct FrameHeader {
  uint32_t kind = 0;
  uint16_t cpu = 0;
  size_t length = 0;
};

// The header at the start of `bytes`, at least kFrameHeaderBytes long, of
// frame number `frame` (for the message).
absl::StatusOr<FrameHeader> ParseFrameHeader(std::string_view bytes,
                                             size_t frame) {
  if (LittleEndian(bytes, 0, kMagicBytes) != kMagic) {
    return InvalidArgumentErrorBuilder() << "frame " << frame << ": bad magic";
  }
  FrameHeader header;
  header.kind = LittleEndian(bytes, kKindOffset, kKindBytes);
  if (header.kind > static_cast<uint32_t>(FlightRecordKind::kStats)) {
    return InvalidArgumentErrorBuilder()
           << "frame " << frame << ": unknown kind " << header.kind;
  }
  header.cpu =
      static_cast<uint16_t>(LittleEndian(bytes, kCpuOffset, kCpuBytes));
  header.length = LittleEndian(bytes, kLengthOffset, kLengthBytes);
  if (header.length == 0 || header.length > kMaxPageBytes) {
    return InvalidArgumentErrorBuilder()
           << "frame " << frame << ": invalid length " << header.length;
  }
  return header;
}

// Decodes the page in `payload`, of frame number `frame`, and adds its events
// and its count of lost events to `out`.
absl::Status AddPage(std::string_view payload, uint16_t cpu, size_t frame,
                     FlightStream &out) {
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
    out.events.push_back({.cpu = cpu,
                          .timestamp = event.timestamp,
                          .payload = std::move(event.payload)});
  }
  return absl::OkStatus();
}

}  // namespace

std::string EncodeFlightFrame(uint16_t cpu, std::string_view page) {
  std::string out;
  out.reserve(kFrameHeaderBytes + page.size());
  AppendLittleEndian(out, kMagic, kMagicBytes);
  AppendLittleEndian(out, cpu, kCpuBytes);
  AppendLittleEndian(out, static_cast<uint32_t>(page.size()), kLengthBytes);
  AppendLittleEndian(out, static_cast<uint32_t>(FlightRecordKind::kPage),
                     kKindBytes);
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
  AppendLittleEndian(out, kMagic, kMagicBytes);
  AppendLittleEndian(out, 0, kCpuBytes);
  AppendLittleEndian(out, static_cast<uint32_t>(text.size()), kLengthBytes);
  AppendLittleEndian(out, static_cast<uint32_t>(kind), kKindBytes);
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
    absl::StatusOr<FrameHeader> header = ParseFrameHeader(bytes, frame);
    if (!header.ok()) return header.status();
    bytes.remove_prefix(kFrameHeaderBytes);
    if (bytes.size() < header->length) {
      out.cut = true;
      break;
    }
    std::string_view payload = bytes.substr(0, header->length);
    bytes.remove_prefix(header->length);

    if (header->kind == static_cast<uint32_t>(FlightRecordKind::kSetup)) {
      out.setup = std::string(payload);
    } else if (header->kind ==
               static_cast<uint32_t>(FlightRecordKind::kStats)) {
      out.stats = std::string(payload);
    } else {
      absl::Status added = AddPage(payload, header->cpu, frame, out);
      if (!added.ok()) return added;
    }
  }
  absl::c_stable_sort(out.events, [](const auto &a, const auto &b) {
    return std::tie(a.timestamp, a.cpu) < std::tie(b.timestamp, b.cpu);
  });
  return out;
}

}  // namespace dcfs::testonly
