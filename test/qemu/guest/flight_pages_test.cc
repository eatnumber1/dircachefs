// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Guest test of the trace_pipe_raw decoder on real kernel pages
// (docs/plan/notes/kernel-tracing-2026-10-31.md, S1.1 test 3): two writers
// pinned to different vCPUs write known markers to trace_marker spanning
// several 4096-byte pages. The test decodes the pages with DecodeFlightPage and
// verifies event ordering, completeness, and loss counters.
#include <fcntl.h>
#include <sched.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <future>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/fixed_array.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/flight_decoder.h"
#include "test/qemu/guest/tracefs.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::dcfs::DecodeFlightPage;
using ::dcfs::FlightEvent;
using ::dcfs::FlightPage;
using ::dcfs::NewInstance;
using ::dcfs::RemoveInstance;
using ::dcfs::TracefsPath;
using ::dcfs::Write;
using ::testing::Gt;

// Chosen: 500 markers per CPU. The event and page header sizes are the ring
// buffer's, as flight_decoder.cc decodes them. Each print event takes 4 bytes
// of event header, 8 bytes of struct trace_entry, 8 bytes of ip and ~24 bytes
// of string payload (aligned to 4 bytes), or ~44 bytes per event. In a
// 4096-byte page with a 16-byte header, ~92 events fit per page. 500 events
// span ~5.4 pages per CPU, which exercises multiple sub-buffers and a partial
// trailing page without exceeding the default 1408 KiB per-CPU buffer. The
// default is `TRACE_BUF_SIZE_DEFAULT` at kernel/trace/trace.c:944 (Linux
// v6.18.59).
constexpr int kMarkersPerCpu = 500;

// Byte offset of the text buffer in a trace_marker print event: the payload
// starts with the 8-byte struct trace_entry (flight_decoder.h), then
// print_entry's 8-byte ip field. The struct is `print_entry` at
// kernel/trace/trace_entries.h:269 (Linux v6.18.59).
constexpr size_t kPrintBufOffset = 16;

// Chosen: 4096 bytes, one page. That is the guest's x86-64 page size
// (PAGE_SHIFT 12, cited where kernel_facts_test.cc pins kPage), and
// trace_pipe_raw returns one page per read (the page's format is the
// decoder's, flight_decoder.cc).
constexpr size_t kPageSize = 4096;

// The vCPUs the test runs on (cpus = 2 in test/qemu/BUILD.bazel).
constexpr int kCpus = 2;

// Extracts the marker string from a decoded print event's payload by stripping
// the 16-byte header (trace_entry and ip) and any trailing newline or null.
absl::StatusOr<std::string_view> ExtractMarkerText(std::string_view payload) {
  if (payload.size() <= kPrintBufOffset) {
    return absl::InvalidArgumentError(
        absl::StrCat("payload too short for print event: ", payload.size()));
  }
  std::string_view text = payload.substr(kPrintBufOffset);
  size_t term = text.find_first_of(std::string_view("\n\0", 2));
  if (term != std::string_view::npos) {
    text = text.substr(0, term);
  }
  return text;
}

struct MarkerInfo {
  int cpu = -1;
  int seq = -1;
};

absl::StatusOr<MarkerInfo> ParseMarker(std::string_view text) {
  MarkerInfo info;
  constexpr std::string_view kPrefix = "flight-cpu";
  if (!text.starts_with(kPrefix)) {
    return absl::InvalidArgumentError(
        absl::StrCat("unexpected marker text: ", text));
  }
  std::string_view rest = text.substr(kPrefix.size());
  size_t dash = rest.find('-');
  if (dash == std::string_view::npos) {
    return absl::InvalidArgumentError(
        absl::StrCat("missing dash in marker: ", text));
  }
  if (!absl::SimpleAtoi(rest.substr(0, dash), &info.cpu) ||
      !absl::SimpleAtoi(rest.substr(dash + 1), &info.seq)) {
    return absl::InvalidArgumentError(
        absl::StrCat("failed to parse cpu or seq: ", text));
  }
  return info;
}

absl::StatusOr<int64_t> ParseStat(std::string_view stats,
                                  std::string_view key) {
  std::string prefix = absl::StrCat(key, ":");
  for (std::string_view line : absl::StrSplit(stats, '\n')) {
    if (line.starts_with(prefix)) {
      std::string_view val =
          absl::StripAsciiWhitespace(line.substr(prefix.size()));
      int64_t count = 0;
      if (absl::SimpleAtoi(val, &count)) {
        return count;
      }
      return absl::InvalidArgumentError(
          absl::StrCat("failed to parse number from ", line));
    }
  }
  return absl::NotFoundError(absl::StrCat("key not found in stats: ", key));
}

absl::Status WriteMarkers(int cpu, int count) {
  cpu_set_t mask;
  CPU_ZERO(&mask);
  CPU_SET(cpu, &mask);
  RETURN_IF_ERROR(syscalls::sched_setaffinity(0, mask));

  ASSIGN_OR_RETURN(FileDescriptor fd,
                   backing::BackingOpenat(
                       DirFd::Cwd(), TracefsPath("trace_marker"), O_WRONLY, 0));

  for (int i = 0; i < count; ++i) {
    std::string marker = absl::StrFormat("flight-cpu%d-%06d\n", cpu, i);
    RETURN_IF_ERROR(
        backing::BackingWrite(fd, marker.data(), marker.size()).status());
  }
  return absl::OkStatus();
}

struct CpuDrainResult {
  std::vector<FlightPage> pages;
  std::vector<FlightEvent> data_events;
};

absl::StatusOr<CpuDrainResult> DrainCpu(int cpu) {
  CpuDrainResult result;
  std::string path =
      TracefsPath(absl::StrCat("per_cpu/cpu", cpu, "/trace_pipe_raw"));
  ASSIGN_OR_RETURN(
      FileDescriptor fd,
      backing::BackingOpenat(DirFd::Cwd(), path, O_RDONLY | O_NONBLOCK, 0));

  absl::FixedArray<char> buf(kPageSize);
  while (true) {
    auto read_res = backing::BackingRead(fd, buf.data(), buf.size());
    if (!read_res.ok()) {
      // EWOULDBLOCK is EAGAIN on Linux.
      if (StatusToErrno(read_res.status()) == EAGAIN) break;
      return read_res.status();
    }
    if (*read_res == 0) {
      break;
    }
    ASSIGN_OR_RETURN(FlightPage page,
                     DecodeFlightPage(std::string_view(buf.data(), *read_res)));
    for (const auto &event : page.events) {
      result.data_events.push_back(event);
    }
    result.pages.push_back(std::move(page));
  }
  return result;
}

TEST(FlightPagesTest, DecodesRealKernelPagesFromTracePipeRaw) {
  ASSERT_THAT(NewInstance(), IsOk());
  absl::Cleanup cleanup = [] { RemoveInstance(); };

  ASSERT_THAT(Write(TracefsPath("trace_clock"), "counter"), IsOk());
  ASSERT_THAT(Write(TracefsPath("options/overwrite"), "0"), IsOk());
  ASSERT_THAT(Write(TracefsPath("tracing_on"), "1"), IsOk());

  std::future<absl::Status> w0 = std::async(
      std::launch::async, [] { return WriteMarkers(0, kMarkersPerCpu); });
  std::future<absl::Status> w1 = std::async(
      std::launch::async, [] { return WriteMarkers(1, kMarkersPerCpu); });
  absl::Status s0 = w0.get();
  absl::Status s1 = w1.get();
  ASSERT_THAT(s0, IsOk());
  ASSERT_THAT(s1, IsOk());

  ASSERT_THAT(Write(TracefsPath("tracing_on"), "0"), IsOk());

  ASSERT_OK_AND_ASSIGN(CpuDrainResult drain0, DrainCpu(0));
  ASSERT_OK_AND_ASSIGN(CpuDrainResult drain1, DrainCpu(1));

  // Assert that writers spanned multiple pages each.
  EXPECT_THAT(drain0.pages.size(), Gt(2u));
  EXPECT_THAT(drain1.pages.size(), Gt(2u));

  // 1. Assert: every writer's payloads present, complete and in order.
  ASSERT_EQ(drain0.data_events.size(), static_cast<size_t>(kMarkersPerCpu));
  for (int i = 0; i < kMarkersPerCpu; ++i) {
    ASSERT_OK_AND_ASSIGN(std::string_view text,
                         ExtractMarkerText(drain0.data_events[i].payload));
    ASSERT_OK_AND_ASSIGN(MarkerInfo marker, ParseMarker(text));
    EXPECT_EQ(marker.cpu, 0);
    EXPECT_EQ(marker.seq, i);
  }

  ASSERT_EQ(drain1.data_events.size(), static_cast<size_t>(kMarkersPerCpu));
  for (int i = 0; i < kMarkersPerCpu; ++i) {
    ASSERT_OK_AND_ASSIGN(std::string_view text,
                         ExtractMarkerText(drain1.data_events[i].payload));
    ASSERT_OK_AND_ASSIGN(MarkerInfo marker, ParseMarker(text));
    EXPECT_EQ(marker.cpu, 1);
    EXPECT_EQ(marker.seq, i);
  }

  // 2. Assert: the merged event order by counter value is consistent with each
  // writer's order.
  struct TimedMarker {
    uint64_t timestamp = 0;
    int cpu = -1;
    int seq = -1;
  };
  std::vector<TimedMarker> merged;
  merged.reserve(drain0.data_events.size() + drain1.data_events.size());
  for (const auto &ev : drain0.data_events) {
    ASSERT_OK_AND_ASSIGN(std::string_view text, ExtractMarkerText(ev.payload));
    ASSERT_OK_AND_ASSIGN(MarkerInfo marker, ParseMarker(text));
    merged.push_back(
        {.timestamp = ev.timestamp, .cpu = marker.cpu, .seq = marker.seq});
  }
  for (const auto &ev : drain1.data_events) {
    ASSERT_OK_AND_ASSIGN(std::string_view text, ExtractMarkerText(ev.payload));
    ASSERT_OK_AND_ASSIGN(MarkerInfo marker, ParseMarker(text));
    merged.push_back(
        {.timestamp = ev.timestamp, .cpu = marker.cpu, .seq = marker.seq});
  }

  absl::c_stable_sort(merged, [](const TimedMarker &a, const TimedMarker &b) {
    return a.timestamp < b.timestamp;
  });

  int next_seq[kCpus] = {};
  uint64_t prev_ts[kCpus] = {};
  for (const auto &ev : merged) {
    EXPECT_EQ(ev.seq, next_seq[ev.cpu]);
    next_seq[ev.cpu]++;
    if (ev.seq > 0) {
      EXPECT_GT(ev.timestamp, prev_ts[ev.cpu]);
    }
    prev_ts[ev.cpu] = ev.timestamp;
  }
  EXPECT_EQ(next_seq[0], kMarkersPerCpu);
  EXPECT_EQ(next_seq[1], kMarkersPerCpu);

  // 3. Assert: per-CPU decoded data events == "read events" in
  //    per_cpu/cpuK/stats;
  // 4. "dropped events", "overrun", "commit overrun" == 0.
  for (int cpu = 0; cpu < kCpus; ++cpu) {
    size_t decoded_events =
        cpu == 0 ? drain0.data_events.size() : drain1.data_events.size();
    ASSERT_OK_AND_ASSIGN(std::string stats,
                         ReadFileToString(TracefsPath(
                             absl::StrCat("per_cpu/cpu", cpu, "/stats"))));
    ASSERT_OK_AND_ASSIGN(int64_t read_events, ParseStat(stats, "read events"));
    ASSERT_OK_AND_ASSIGN(int64_t dropped_events,
                         ParseStat(stats, "dropped events"));
    ASSERT_OK_AND_ASSIGN(int64_t overrun, ParseStat(stats, "overrun"));
    ASSERT_OK_AND_ASSIGN(int64_t commit_overrun,
                         ParseStat(stats, "commit overrun"));

    EXPECT_EQ(read_events, static_cast<int64_t>(decoded_events));
    EXPECT_EQ(dropped_events, 0);
    EXPECT_EQ(overrun, 0);
    EXPECT_EQ(commit_overrun, 0);
  }
}

}  // namespace
}  // namespace dcfs
