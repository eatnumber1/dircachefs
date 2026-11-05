// SPDX-License-Identifier: MIT
// The guest flight reader (docs/plan/notes/kernel-tracing-2026-10-31.md,
// S1.2b) against real kernel pages: markers pinned to each of the guest's
// two vCPUs are written to trace_marker, DrainFlightPages is drained into a
// file whose bytes decode into exactly the markers, in counter order, each
// CPU's sequence intact and the drain's statistics equal to an independent
// count of the wire. A second drain of the same instance is empty, and a
// descriptor with no reader answers the write error.

#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <unistd.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>

#include "absl/cleanup/cleanup.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/flight_stream.h"
#include "test/qemu/guest/flight_reader.h"
#include "test/qemu/guest/tracefs.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::dcfs::testonly::DecodeFlightStream;
using ::dcfs::testonly::DrainFlightPages;
using ::dcfs::testonly::FlightDrainStats;
using ::dcfs::testonly::FlightFrameEvent;
using ::dcfs::testonly::FlightStream;
using ::dcfs::testonly::NewInstance;
using ::dcfs::testonly::Path;
using ::dcfs::testonly::RemoveInstance;
using ::dcfs::testonly::Tracefs;
using ::dcfs::testonly::Write;
using ::testing::AnyOf;
using ::testing::Eq;
using ::testing::Gt;
using ::testing::IsEmpty;

// The guest runs with cpus = 2 (the target in test/qemu/BUILD.bazel).
constexpr int kCpus = 2;

// Chosen: 200 markers per CPU. A trace_marker print event takes ~44 bytes
// (the sizing of flight_pages_test.cc), so 200 events take at least two
// 4096-byte pages even at the smallest the event can be (a 4-byte event
// header, the 8-byte trace_entry, the 8-byte ip and ~20 bytes of string):
// the drain reads more than one frame per CPU.
constexpr int kMarkersPerCpu = 200;

// Byte offset of the text buffer in a trace_marker print event: the payload
// starts with the 8-byte struct trace_entry (flight_decoder.h), then
// print_entry's 8-byte ip field. The struct is `print_entry` at
// kernel/trace/trace_entries.h:269 (Linux v6.18.59); flight_pages_test.cc's
// ExtractMarkerText is the same.
constexpr size_t kPrintBufOffset = 16;

// The FLT1 wire header (flight_stream.h, EncodeFlightFrame): u32 magic, u16
// cpu, u16 page length, u32 reserved (zero).
constexpr uint32_t kFrameMagic = 0x31544c46;
constexpr size_t kFrameHeaderBytes = 12;

uint32_t LittleEndianAt(std::string_view bytes, size_t offset, size_t width) {
  uint32_t value = 0;
  for (size_t i = 0; i < width; ++i) {
    value |= static_cast<uint32_t>(static_cast<uint8_t>(bytes[offset + i]))
             << (8 * i);
  }
  return value;
}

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

// The instance config the flight pages' tests use (flight_pages_test.cc);
// the caller removes the instance.
absl::Status StartInstance() {
  RETURN_IF_ERROR(NewInstance());
  RETURN_IF_ERROR(Write(Path("trace_clock"), "counter"));
  RETURN_IF_ERROR(Write(Path("options/overwrite"), "0"));
  return Write(Path("tracing_on"), "1");
}

// Writes `count` markers to trace_marker pinned to `cpu`.
absl::Status WriteMarkers(int cpu, int count) {
  cpu_set_t mask;
  CPU_ZERO(&mask);
  CPU_SET(cpu, &mask);
  RETURN_IF_ERROR(syscalls::sched_setaffinity(0, mask));

  ASSIGN_OR_RETURN(
      FileDescriptor fd,
      backing::Openat(DirFd::Cwd(), Path("trace_marker"), O_WRONLY, 0));

  for (int i = 0; i < count; ++i) {
    std::string marker = absl::StrFormat("flight-cpu%d-%06d\n", cpu, i);
    RETURN_IF_ERROR(backing::Write(fd, marker.data(), marker.size()).status());
  }
  return absl::OkStatus();
}

struct DrainArtifact {
  FlightDrainStats stats;
  std::string wire;
};

// Drains the default instance into a fresh regular file and reads the bytes
// back: a pipe could fill before the test reads it, the drain writes without
// a reader the other side.
absl::StatusOr<DrainArtifact> DrainToFile(std::string_view path) {
  ASSIGN_OR_RETURN(
      FileDescriptor fd,
      backing::Openat(DirFd::Cwd(), path, O_WRONLY | O_CREAT | O_TRUNC,
                      testonly::kFileMode));
  DrainArtifact artifact;
  RETURN_IF_ERROR(
      DrainFlightPages(Tracefs(), testonly::DescriptorNumber(fd),
                       &artifact.stats));
  RETURN_IF_ERROR(fd.Close());
  ASSIGN_OR_RETURN(artifact.wire, testonly::ReadFileToString(path));
  return artifact;
}

struct WalkedWire {
  uint64_t frames = 0;
  uint64_t payload_bytes = 0;
  absl::flat_hash_map<int, uint64_t> per_cpu_frames;
};

// Counts the frames on the wire by their headers, without decoding the pages
// (DecodeFlightStream checks the pages): the drain's statistics are compared
// against an independent walk of the bytes it wrote.
absl::StatusOr<WalkedWire> WalkWire(std::string_view bytes) {
  WalkedWire walked;
  while (!bytes.empty()) {
    if (bytes.size() < kFrameHeaderBytes) {
      return absl::InvalidArgumentError("cut frame header");
    }
    if (LittleEndianAt(bytes, 0, 4) != kFrameMagic ||
        LittleEndianAt(bytes, 8, 4) != 0) {
      return absl::InvalidArgumentError("bad frame header");
    }
    const auto cpu = static_cast<uint16_t>(LittleEndianAt(bytes, 4, 2));
    const size_t length = LittleEndianAt(bytes, 6, 2);
    bytes.remove_prefix(kFrameHeaderBytes);
    if (bytes.size() < length) {
      return absl::InvalidArgumentError("cut page");
    }
    bytes.remove_prefix(length);
    ++walked.frames;
    walked.payload_bytes += length;
    ++walked.per_cpu_frames[cpu];
  }
  return walked;
}

TEST(FlightReaderTest, DrainsEveryCpuIntoExactlyTheMarkersInCounterOrder) {
  ASSERT_THAT(StartInstance(), IsOk());
  absl::Cleanup cleanup = [] { RemoveInstance(); };
  for (int cpu = 0; cpu < kCpus; ++cpu) {
    ASSERT_THAT(WriteMarkers(cpu, kMarkersPerCpu), IsOk());
  }
  ASSERT_THAT(Write(Path("tracing_on"), "0"), IsOk());

  ASSERT_OK_AND_ASSIGN(
      DrainArtifact artifact,
      DrainToFile(absl::StrCat(std::getenv("TEST_TMPDIR"),
                               "/flight_reader_order.raw")));
  ASSERT_OK_AND_ASSIGN(WalkedWire walked, WalkWire(artifact.wire));

  // The statistics are the wire, independently counted: every frame of every
  // CPU arrived, and the byte total is the pages' payloads.
  EXPECT_EQ(artifact.stats.frames, walked.frames);
  EXPECT_EQ(artifact.stats.bytes, walked.payload_bytes);
  EXPECT_EQ(artifact.stats.per_cpu_frames, walked.per_cpu_frames);
  for (int cpu = 0; cpu < kCpus; ++cpu) {
    EXPECT_THAT(artifact.stats.per_cpu_frames.at(cpu), Gt(1u)) << "cpu " << cpu;
  }

  // The decoded events are exactly the markers, in counter order, each CPU's
  // sequence intact with a strictly increasing counter.
  ASSERT_OK_AND_ASSIGN(FlightStream stream, DecodeFlightStream(artifact.wire));
  EXPECT_FALSE(stream.cut);
  EXPECT_EQ(stream.missed_events, 0u);
  ASSERT_EQ(stream.events.size(),
            static_cast<size_t>(kCpus * kMarkersPerCpu));
  int next_seq[kCpus] = {};
  uint64_t prev_ts[kCpus] = {};
  for (const FlightFrameEvent &event : stream.events) {
    ASSERT_OK_AND_ASSIGN(std::string_view text,
                         ExtractMarkerText(event.payload));
    ASSERT_OK_AND_ASSIGN(MarkerInfo marker, ParseMarker(text));
    ASSERT_THAT(marker.cpu, AnyOf(0, 1));
    EXPECT_EQ(text, absl::StrFormat("flight-cpu%d-%06d", marker.cpu,
                                    marker.seq));
    EXPECT_EQ(marker.cpu, event.cpu);
    EXPECT_EQ(marker.seq, next_seq[marker.cpu]);
    ++next_seq[marker.cpu];
    if (marker.seq > 0) {
      EXPECT_GT(event.timestamp, prev_ts[marker.cpu]);
    }
    prev_ts[marker.cpu] = event.timestamp;
  }
  for (int cpu = 0; cpu < kCpus; ++cpu) {
    EXPECT_EQ(next_seq[cpu], kMarkersPerCpu);
  }
}

TEST(FlightReaderTest, ASecondDrainIsEmpty) {
  ASSERT_THAT(StartInstance(), IsOk());
  absl::Cleanup cleanup = [] { RemoveInstance(); };
  for (int cpu = 0; cpu < kCpus; ++cpu) {
    ASSERT_THAT(WriteMarkers(cpu, 1), IsOk());
  }
  ASSERT_THAT(Write(Path("tracing_on"), "0"), IsOk());

  const std::string dir = std::getenv("TEST_TMPDIR");
  ASSERT_OK_AND_ASSIGN(DrainArtifact first,
                       DrainToFile(absl::StrCat(dir, "/flight_first.raw")));
  EXPECT_THAT(first.stats.frames, Gt(0u));

  ASSERT_OK_AND_ASSIGN(DrainArtifact second,
                       DrainToFile(absl::StrCat(dir, "/flight_second.raw")));
  EXPECT_EQ(second.stats.frames, 0u);
  EXPECT_EQ(second.stats.bytes, 0u);
  EXPECT_THAT(second.stats.per_cpu_frames, IsEmpty());
  EXPECT_THAT(second.wire, IsEmpty());
  ASSERT_OK_AND_ASSIGN(FlightStream stream,
                       DecodeFlightStream(second.wire));
  EXPECT_THAT(stream.events, IsEmpty());
  EXPECT_FALSE(stream.cut);
}

TEST(FlightReaderTest, AClosedPipeAnswersTheWriteError) {
  ASSERT_THAT(StartInstance(), IsOk());
  absl::Cleanup cleanup = [] { RemoveInstance(); };
  ASSERT_THAT(WriteMarkers(0, 1), IsOk());
  ASSERT_THAT(Write(Path("tracing_on"), "0"), IsOk());

  // write(2) to a pipe without a reader raises SIGPIPE and fails EPIPE; the
  // signal is ignored so the error reaches the drain's return instead of
  // killing the test.
  signal(SIGPIPE, SIG_IGN);
  int pipe_fds[2] = {-1, -1};
  ASSERT_EQ(pipe(pipe_fds), 0);
  ASSERT_EQ(close(pipe_fds[0]), 0);

  FlightDrainStats stats;
  const absl::Status status =
      DrainFlightPages(Tracefs(), pipe_fds[1], &stats);
  EXPECT_THAT(StatusToErrno(status), Eq(EPIPE));
  ASSERT_EQ(close(pipe_fds[1]), 0);
}

}  // namespace
}  // namespace dcfs
