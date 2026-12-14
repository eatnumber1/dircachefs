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

// time_delta is bits 5..31 of a record header (type_len takes the low 5,
// RINGBUF_TYPE_DATA_TYPE_LEN_MAX in include/linux/ring_buffer.h).
constexpr int kTimeDeltaShift = 5;

// TRACE_PRINT, the type of a trace_marker event (the enum trace_type of
// kernel/trace/trace.h at v6.18.59: TRACE_FN is 1, then TRACE_CTX, TRACE_WAKE,
// TRACE_STACK, TRACE_PRINT).
constexpr uint8_t kTracePrint = 5;

// The size of struct trace_entry (kernel/trace/trace_entries.h and
// include/linux/trace_events.h): u16 type, u8 flags, u8 preempt_count, int
// pid.
constexpr size_t kTraceEntryBytes = 8;

// The length of a record in words of RB_ALIGNMENT (4 bytes,
// kernel/trace/ring_buffer.c), which is what type_len holds for a record of up
// to 28 words: a print event is the trace_entry, the 8 byte ip and 8 bytes of
// text (24 bytes), a marker event the trace_entry, the ip and 20 bytes of text
// (36 bytes).
constexpr uint32_t kPrintEventWords = 6;
constexpr uint32_t kMarkerEventWords = 9;

// The pid a print event carries: chosen, any value would do.
constexpr uint32_t kEventPid = 1234;

// The ip of an event: chosen, an address in the x86_64 kernel text, which
// starts at __START_KERNEL (arch/x86/include/asm/page_types.h:
// __START_KERNEL_map, 0xffffffff80000000, plus LOAD_PHYSICAL_ADDR); the
// decoders do not read it.
constexpr uint64_t kEventIp = 0xffffffff81302010ULL;

inline void PutU32(std::string &s, uint32_t v) {
  AppendLittleEndian(s, v, sizeof(uint32_t));
}

inline void PutU64(std::string &s, uint64_t v) {
  AppendLittleEndian(s, v, sizeof(uint64_t));
}

// A record header: type_len in the low 5 bits, time_delta in the high 27.
inline uint32_t Header(uint32_t type_len, uint32_t time_delta) {
  return type_len | (time_delta << kTimeDeltaShift);
}

// A print event (trace_marker, type 5) of 6 words: the trace_entry (8 bytes),
// the ip (8 bytes) and 8 bytes of text, as in the survey and design note's
// example (docs/plan/notes/kernel-tracing-2026-10-31.md).
inline std::string PrintEvent(uint32_t time_delta, std::string_view text8) {
  std::string e;
  PutU32(e, Header(kPrintEventWords, time_delta));
  e.push_back(kTracePrint);
  e.push_back(0);        // the type, as a u16
  e.push_back(0);        // flags
  e.push_back(0);        // preempt count
  PutU32(e, kEventPid);  // pid
  PutU64(e, kEventIp);   // ip
  e += std::string(text8);
  return e;
}

// The print event that flight_recorder_test.cc's marker `seq` of `cpu` makes:
// 9 words, the trace_entry, the ip, and the 19 bytes of text with the NUL the
// kernel's trace_marker stores (20 in all).
inline std::string MarkerEvent(int cpu, int seq) {
  std::string e;
  PutU32(e, Header(kMarkerEventWords, 0));
  e.push_back(kTracePrint);  // the trace_entry: type, flags, preempt, pid
  e.append(kTraceEntryBytes - 1, '\0');
  PutU64(e, kEventIp);  // ip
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
