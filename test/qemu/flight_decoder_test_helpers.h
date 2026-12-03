// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_FLIGHT_DECODER_TEST_HELPERS_H_
#define TEST_QEMU_FLIGHT_DECODER_TEST_HELPERS_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/strings/str_format.h"
#include "test/qemu/flight_decoder.h"

namespace dcfs::testonly {

// Page layout from ring_buffer.c, v6.18.59; shared by the page and stream
// tests.
constexpr size_t kPageSize = 4096;
constexpr size_t kHeaderBytes = 16;
constexpr uint64_t kMissedEvents = 1ULL << 31;
constexpr uint64_t kMissedStored = 1ULL << 30;

inline void PutU32(std::string &s, uint32_t v) { AppendLittleEndian(s, v, 4); }

inline void PutU64(std::string &s, uint64_t v) { AppendLittleEndian(s, v, 8); }

// A record header: type_len in the low 5 bits, time_delta in the high 27.
inline uint32_t Header(uint32_t type_len, uint32_t time_delta) {
  return type_len | (time_delta << 5);
}

// A print event (trace_marker, type 5) of 6 words: the trace_entry (8 bytes),
// the ip (8 bytes) and 8 bytes of text, as in the survey and design note's
// example (docs/plan/notes/kernel-tracing-2026-10-31.md).
inline std::string PrintEvent(uint32_t time_delta, std::string_view text8) {
  std::string e;
  PutU32(e, Header(6, time_delta));
  e.push_back(5);
  e.push_back(0);                    // type 5, as a u16
  e.push_back(0);                    // flags
  e.push_back(0);                    // preempt count
  PutU32(e, 1234);                   // pid
  PutU64(e, 0xffffffff81302010ULL);  // ip
  e += std::string(text8);
  return e;
}

// The print event that flight_recorder_test.cc's marker `seq` of `cpu` makes:
// 9 words, the trace_entry, the ip, and the 19 bytes of text with the NUL the
// kernel's trace_marker stores (20 in all).
inline std::string MarkerEvent(int cpu, int seq) {
  std::string e;
  PutU32(e, Header(9, 0));
  e.push_back(5);  // the trace_entry: type 5 (print), flags, preempt, pid
  e.append(7, '\0');
  PutU64(e, 0xffffffff81302010ULL);  // ip
  e += absl::StrFormat("flight-cpu%d-%06d\n", cpu, seq);
  e.push_back('\0');
  return e;
}

// A page: the header and `records`, committed as is, zero filled.
inline std::string Page(uint64_t time_stamp, const std::string &records,
                        uint64_t commit_flags = 0) {
  std::string p;
  PutU64(p, time_stamp);
  PutU64(p, records.size() | commit_flags);
  p += records;
  p.resize(kPageSize, '\0');
  return p;
}

}  // namespace dcfs::testonly

#endif  // TEST_QEMU_FLIGHT_DECODER_TEST_HELPERS_H_
