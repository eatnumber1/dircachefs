// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/flight_decoder.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"

namespace dcfs::testonly {
namespace {

// ring_buffer.c:343-347: the page header is a u64 time stamp and a 64-bit
// commit word, and the data starts at byte 16. Records are a u32 header of
// type_len (5 bits) and time_delta (27 bits, include/linux/ring_buffer.h:18)
// and what type_len says (ring_buffer.h:23-62, ring_buffer.c:205-244). All
// line numbers are of v6.18.59.
constexpr size_t kHeaderBytes = 16;
constexpr size_t kCommitOffset = 8;
// RB_MISSED_MASK is (3 << 30) as an int (ring_buffer.c:341): the committed
// byte count is the low 30 bits (applied at ring_buffer.c:6885).
constexpr uint64_t kCountMask = (1ULL << 30) - 1;
constexpr int kMissedStoredBit = 30;
constexpr int kMissedEventsBit = 31;

// include/linux/ring_buffer.h:59-61 (the type_len values) and ring_buffer.c:
// 182-183 (RB_LEN_TIME_*), 163 (RB_EVNT_HDR_SIZE), 164 (RB_ALIGNMENT).
constexpr uint32_t kTypeLenMask = 0x1f;  // type_len:5, ring_buffer.h:18
constexpr uint32_t kTypePadding = 29;
constexpr uint32_t kTypeTimeExtend = 30;
constexpr uint32_t kTypeTimeStamp = 31;
constexpr size_t kEventHeaderBytes = 4;
constexpr size_t kTimeEventBytes = 8;
constexpr size_t kAlignment = 4;
// ring_buffer.c:321 (TS_SHIFT) and 325-334 (rb_event_time_stamp): a header's
// time_delta is 27 bits; a TIME_EXTEND or TIME_STAMP puts the next 32 bits in
// array[0].
constexpr int kTsShift = 27;
constexpr int kTimeDeltaShift = 5;  // time_delta is bits 5..31 of the header
constexpr uint64_t kTsMsb = 0xf8ULL << 56;  // TS_MSB, ring_buffer.c:45

uint32_t U32(std::string_view s, size_t at) {
  uint32_t v = 0;
  std::memcpy(&v, s.data() + at, sizeof(v));  // little-endian host
  return v;
}

uint64_t U64(std::string_view s, size_t at) {
  uint64_t v = 0;
  std::memcpy(&v, s.data() + at, sizeof(v));
  return v;
}

// ring_buffer.c:758-767, rb_fix_abs_ts: the 59 bits of an absolute time
// stamp, with the top 5 bits taken from the running stamp.
uint64_t FixAbsoluteStamp(uint64_t abs, uint64_t running) {
  if ((running & kTsMsb) != 0) {
    abs |= running & kTsMsb;
    if (abs < running) {
      abs += 1ULL << 59;
    }
  }
  return abs;
}

}  // namespace

absl::StatusOr<FlightPage> DecodeFlightPage(std::string_view page) {
  if (page.size() < kHeaderBytes) {
    return absl::InvalidArgumentError(
        absl::StrCat("a page of ", page.size(), " bytes has no header"));
  }
  FlightPage out;
  out.time_stamp = U64(page, 0);
  const uint64_t commit = U64(page, kCommitOffset);
  const size_t committed = commit & kCountMask;
  out.missed_events = ((commit >> kMissedEventsBit) & 1) != 0;
  const bool stored = ((commit >> kMissedStoredBit) & 1) != 0;
  if (kHeaderBytes + committed > page.size()) {
    return absl::InvalidArgumentError(
        absl::StrCat("the commit count ", committed, " is past the end of a ",
                     page.size(), " byte page"));
  }
  if (stored) {
    // The kernel writes the count of lost events right after the committed
    // bytes, if it fits (ring_buffer.c:6890-6897).
    const size_t at = kHeaderBytes + committed;
    if (at + sizeof(uint64_t) > page.size()) {
      return absl::InvalidArgumentError("the stored missed count is cut");
    }
    out.missed_count = U64(page, at);
  }

  const std::string_view data = page.substr(kHeaderBytes, committed);
  uint64_t stamp = out.time_stamp;
  size_t pos = 0;
  while (pos < data.size()) {
    if (pos + kEventHeaderBytes > data.size()) {
      return absl::InvalidArgumentError(
          absl::StrCat("a record header is cut at byte ", pos));
    }
    const uint32_t header = U32(data, pos);
    const uint32_t type_len = header & kTypeLenMask;
    const uint32_t delta = header >> kTimeDeltaShift;
    size_t total = 0;
    if (type_len == kTypePadding) {
      if (delta == 0) {
        break;  // the rest of the page (ring_buffer.c:192-195, 226-228); a
                // trace_pipe_raw commit never counts it (real_end, 3617), so
                // only a hand-built page reaches this
      }
      if (pos + kTimeEventBytes > data.size()) {
        return absl::InvalidArgumentError(
            absl::StrCat("padding is cut at byte ", pos));
      }
      total = kEventHeaderBytes + U32(data, pos + kEventHeaderBytes);
      if (pos + total > data.size()) {
        return absl::InvalidArgumentError(
            absl::StrCat("padding runs past the page at byte ", pos));
      }
    } else if (type_len == kTypeTimeExtend || type_len == kTypeTimeStamp) {
      if (pos + kTimeEventBytes > data.size()) {
        return absl::InvalidArgumentError(
            absl::StrCat("a time record is cut at byte ", pos));
      }
      const uint64_t value =
          (static_cast<uint64_t>(U32(data, pos + kEventHeaderBytes))
           << kTsShift) +
          delta;
      stamp = type_len == kTypeTimeExtend ? stamp + value
                                          : FixAbsoluteStamp(value, stamp);
      total = kTimeEventBytes;
    } else if (type_len == 0) {
      if (pos + kTimeEventBytes > data.size()) {
        return absl::InvalidArgumentError(
            absl::StrCat("a long record is cut at byte ", pos));
      }
      total = kEventHeaderBytes + U32(data, pos + kEventHeaderBytes);
      if (total < kTimeEventBytes || pos + total > data.size()) {
        return absl::InvalidArgumentError(
            absl::StrCat("a long record runs past the page at byte ", pos));
      }
      stamp += delta;
      out.events.push_back(
          {stamp, std::string(data.substr(pos + kTimeEventBytes,
                                          total - kTimeEventBytes))});
    } else {
      total = kEventHeaderBytes + static_cast<size_t>(type_len) * kAlignment;
      if (pos + total > data.size()) {
        return absl::InvalidArgumentError(
            absl::StrCat("a record runs past the page at byte ", pos));
      }
      stamp += delta;
      out.events.push_back(
          {stamp, std::string(data.substr(pos + kEventHeaderBytes,
                                          total - kEventHeaderBytes))});
    }
    pos += total;
  }
  return out;
}

void AppendLittleEndian(std::string &out, uint64_t value, size_t width) {
  for (size_t i = 0; i < width; ++i) {
    out.push_back(static_cast<char>((value >> (8 * i)) & 0xff));
  }
}

}  // namespace dcfs::testonly
