// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The guest flight reader (docs/plan/notes/kernel-tracing-2026-10-31.md,
// S1.2) against real kernel pages: markers pinned to each of the guest's
// two vCPUs are written to trace_marker, DrainFlightPages is drained into a
// file whose bytes decode into exactly the markers, in counter order, each
// CPU's sequence intact and the drain's statistics equal to an independent
// count of the wire. A second drain of the same instance is empty, and a
// descriptor without a reader answers the write error.

#include <fcntl.h>
#include <sched.h>
// include-cleaner looks for sigaction and SIGPIPE in <signal.h>, not
// <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the declarations' header
#include <signal.h>
#include <sys/socket.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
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
using ::absl_testing::StatusIs;
using ::dcfs::testonly::DecodeFlightStream;
using ::dcfs::testonly::DrainFlightPages;
using ::dcfs::testonly::FlightCpuStats;
using ::dcfs::testonly::FlightDrainStats;
using ::dcfs::testonly::FlightFrameEvent;
using ::dcfs::testonly::FlightStream;
using ::dcfs::testonly::ListFlightCpus;
using ::dcfs::testonly::NewInstance;
using ::dcfs::testonly::ParseFlightCpuStats;
using ::dcfs::testonly::Path;
using ::dcfs::testonly::RemoveInstance;
using ::dcfs::testonly::Tracefs;
using ::dcfs::testonly::Write;
using ::dcfs::testonly::WriteFlightSetupRecord;
using ::dcfs::testonly::WriteFlightStatsRecord;
using ::testing::AnyOf;
using ::testing::ContainsRegex;
using ::testing::Eq;
using ::testing::Gt;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::UnorderedElementsAreArray;

// The guest runs with cpus = 2 (the target in test/qemu/BUILD.bazel).
constexpr int kCpus = 2;

// Chosen: 200 markers per CPU. A trace_marker print event takes ~44 bytes
// (the sizing of flight_pages_test.cc), so 200 events take at least two
// 4096-byte pages even at the smallest the event can be (a 4-byte event
// header, the 8-byte trace_entry, the 8-byte ip and ~20 bytes of string):
// the drain reads more than one frame per CPU.
constexpr int kMarkersPerCpu = 200;

// The guest's init mounts tmpfs at /tmp/test_tmpdir and exports TEST_TMPDIR
// with it (test/qemu/guest/init's unit branch); getenv is a banned
// mt-unsafe call, so the drain's scratch file names the path.
constexpr std::string_view kTestTmpDir = "/tmp/test_tmpdir";

// Byte offset of the text buffer in a trace_marker print event: the payload
// starts with the 8-byte struct trace_entry (flight_decoder.h), then
// print_entry's 8-byte ip field. The struct is `print_entry` at
// kernel/trace/trace_entries.h:269 (Linux v6.18.59); flight_pages_test.cc's
// ExtractMarkerText is the same.
constexpr size_t kPrintBufOffset = 16;

// The FLT1 wire header (flight_stream.h, EncodeFlightFrame): u32 magic, u16
// cpu, u16 page length, u32 kind,
constexpr uint32_t kFrameMagic = 0x31544c46;
// at these offsets of little-endian values.
constexpr size_t kFrameMagicOffset = 0;
constexpr size_t kFrameCpuOffset = kFrameMagicOffset + sizeof(uint32_t);
constexpr size_t kFrameLengthOffset = kFrameCpuOffset + sizeof(uint16_t);
constexpr size_t kFrameKindOffset = kFrameLengthOffset + sizeof(uint16_t);
constexpr size_t kFrameHeaderBytes = kFrameKindOffset + sizeof(uint32_t);

uint16_t U16At(std::string_view bytes, size_t at) {
  uint16_t value = 0;
  std::memcpy(&value, bytes.data() + at, sizeof(value));  // little-endian host
  return value;
}

uint32_t U32At(std::string_view bytes, size_t at) {
  uint32_t value = 0;
  std::memcpy(&value, bytes.data() + at, sizeof(value));  // little-endian host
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
// back: a pipe could fill before the test reads it, since the drain writes
// with nobody reading the other end until it returns.
absl::StatusOr<DrainArtifact> DrainToFile(std::string_view path) {
  ASSIGN_OR_RETURN(
      FileDescriptor fd,
      backing::Openat(DirFd::Cwd(), path, O_WRONLY | O_CREAT | O_TRUNC,
                      testonly::kFileMode));
  DrainArtifact artifact;
  RETURN_IF_ERROR(DrainFlightPages(Tracefs(), fd, &artifact.stats));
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
    if (U32At(bytes, kFrameMagicOffset) != kFrameMagic ||
        U32At(bytes, kFrameKindOffset) != 0) {
      return absl::InvalidArgumentError("bad frame header");
    }
    uint16_t cpu = U16At(bytes, kFrameCpuOffset);
    size_t length = U16At(bytes, kFrameLengthOffset);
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
      DrainToFile(absl::StrCat(kTestTmpDir, "/flight_reader_order.raw")));
  ASSERT_OK_AND_ASSIGN(WalkedWire walked, WalkWire(artifact.wire));

  // The statistics are the wire, independently counted: every frame of every
  // CPU arrived, and the byte total is the pages' payloads.
  EXPECT_EQ(artifact.stats.frames, walked.frames);
  EXPECT_EQ(artifact.stats.bytes, walked.payload_bytes);
  EXPECT_EQ(artifact.stats.per_cpu_frames, walked.per_cpu_frames);
  for (int cpu = 0; cpu < kCpus; ++cpu) {
    EXPECT_THAT(artifact.stats.per_cpu_frames.at(cpu), Gt(1u)) << cpu;
  }

  // The decoded events are exactly the markers, in counter order, each CPU's
  // sequence intact with a strictly increasing counter.
  ASSERT_OK_AND_ASSIGN(FlightStream stream, DecodeFlightStream(artifact.wire));
  EXPECT_FALSE(stream.cut);
  EXPECT_EQ(stream.missed_events, 0u);
  ASSERT_EQ(stream.events.size(), static_cast<size_t>(kCpus * kMarkersPerCpu));
  int next_seq[kCpus] = {};
  uint64_t prev_ts[kCpus] = {};
  for (const FlightFrameEvent &event : stream.events) {
    ASSERT_OK_AND_ASSIGN(std::string_view text,
                         ExtractMarkerText(event.payload));
    ASSERT_OK_AND_ASSIGN(MarkerInfo marker, ParseMarker(text));
    ASSERT_THAT(marker.cpu, AnyOf(0, 1));
    EXPECT_EQ(text,
              absl::StrFormat("flight-cpu%d-%06d", marker.cpu, marker.seq));
    EXPECT_EQ(marker.cpu, event.cpu);
    EXPECT_EQ(marker.seq, next_seq[marker.cpu]);
    ++next_seq[marker.cpu];
    if (marker.seq > 0) {
      EXPECT_GT(event.timestamp, prev_ts[marker.cpu]);
    }
    prev_ts[marker.cpu] = event.timestamp;
  }
  for (int seq : next_seq) {
    EXPECT_EQ(seq, kMarkersPerCpu);
  }
}

TEST(FlightReaderTest, ASecondDrainIsEmpty) {
  ASSERT_THAT(StartInstance(), IsOk());
  absl::Cleanup cleanup = [] { RemoveInstance(); };
  for (int cpu = 0; cpu < kCpus; ++cpu) {
    ASSERT_THAT(WriteMarkers(cpu, 1), IsOk());
  }
  ASSERT_THAT(Write(Path("tracing_on"), "0"), IsOk());

  ASSERT_OK_AND_ASSIGN(
      DrainArtifact first,
      DrainToFile(absl::StrCat(kTestTmpDir, "/flight_reader_first.raw")));
  EXPECT_THAT(first.stats.frames, Gt(0u));

  ASSERT_OK_AND_ASSIGN(
      DrainArtifact second,
      DrainToFile(absl::StrCat(kTestTmpDir, "/flight_reader_second.raw")));
  EXPECT_EQ(second.stats.frames, 0u);
  EXPECT_EQ(second.stats.bytes, 0u);
  EXPECT_THAT(second.stats.per_cpu_frames, IsEmpty());
  EXPECT_THAT(second.wire, IsEmpty());
  ASSERT_OK_AND_ASSIGN(FlightStream stream, DecodeFlightStream(second.wire));
  EXPECT_THAT(stream.events, IsEmpty());
  EXPECT_FALSE(stream.cut);
}

TEST(FlightReaderTest, AClosedReadEndAnswersTheWriteError) {
  ASSERT_THAT(StartInstance(), IsOk());
  absl::Cleanup cleanup = [] { RemoveInstance(); };
  ASSERT_THAT(WriteMarkers(0, 1), IsOk());
  ASSERT_THAT(Write(Path("tracing_on"), "0"), IsOk());

  // A write to a socket whose peer is closed raises SIGPIPE and fails EPIPE;
  // the signal is ignored (the way lane_sandbox_probe.cc installs its
  // handler) so the error reaches the drain's return instead of killing the
  // test.
  struct sigaction action = {};
  action.sa_handler = SIG_IGN;
  struct sigaction previous = {};
  ASSERT_EQ(sigaction(SIGPIPE, &action, &previous), 0);
  absl::Cleanup restore = [&previous] {
    sigaction(SIGPIPE, &previous, nullptr);
  };

  using DescriptorPair = std::pair<FileDescriptor, FileDescriptor>;
  ASSERT_OK_AND_ASSIGN(DescriptorPair ends,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  ASSERT_THAT(ends.first.Close(), IsOk());

  FlightDrainStats stats;
  absl::Status status = DrainFlightPages(Tracefs(), ends.second, &stats);
  EXPECT_THAT(StatusToErrno(status), Eq(EPIPE));
}

TEST(FlightReaderTest, SetupRecordReportsOnlineCpuCount) {
  ASSERT_THAT(StartInstance(), IsOk());
  absl::Cleanup cleanup = [] { RemoveInstance(); };

  std::string path = absl::StrCat(kTestTmpDir, "/flight_reader_setup.raw");
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor fd,
      backing::Openat(DirFd::Cwd(), path, O_WRONLY | O_CREAT | O_TRUNC,
                      testonly::kFileMode));
  ASSERT_THAT(WriteFlightSetupRecord(Tracefs(), fd, "test-kernel-release"),
              IsOk());
  ASSERT_THAT(fd.Close(), IsOk());

  ASSERT_OK_AND_ASSIGN(std::string wire, testonly::ReadFileToString(path));
  ASSERT_OK_AND_ASSIGN(FlightStream stream, DecodeFlightStream(wire));
  EXPECT_FALSE(stream.cut);
  EXPECT_THAT(stream.events, IsEmpty());
  EXPECT_EQ(stream.setup,
            absl::StrCat("uname=test-kernel-release\ncpus=", kCpus, "\n"));
}

// The recorder polls one descriptor for each CPU of this list.
TEST(FlightReaderTest, ListsTheInstancesCpusInOrder) {
  ASSERT_THAT(StartInstance(), IsOk());
  absl::Cleanup cleanup = [] { RemoveInstance(); };
  ASSERT_OK_AND_ASSIGN(std::vector<int> cpus, ListFlightCpus(Tracefs()));
  std::vector<int> want;
  want.reserve(kCpus);
  for (int cpu = 0; cpu < kCpus; ++cpu) want.push_back(cpu);
  EXPECT_EQ(cpus, want);
}

// The counters of a stats file in the order of the kernel's file, with the
// value each has unless a test overrides it.
constexpr std::pair<std::string_view, std::string_view> kStatsDefaults[] = {
    {"entries", "5"},           {"overrun", "0"},
    {"commit overrun", "0"},    {"bytes", "100"},
    {"oldest event ts", "1.5"}, {"now ts", "2.5"},
    {"dropped events", "7"},    {"read events", "7"},
};

// A per_cpu/cpuN/stats file (ftrace.rst) with the four counters the stats
// record carries replaced by `overrides`, a line each, and the rest as is.
std::string StatsFile(
    const absl::flat_hash_map<std::string, std::string> &overrides = {}) {
  std::string text;
  for (const auto &[key, value] : kStatsDefaults) {
    auto it = overrides.find(std::string(key));
    absl::StrAppend(&text, key, ": ",
                    it == overrides.end() ? value : it->second, "\n");
  }
  return text;
}

TEST(FlightReaderTest, ParsesTheFiveCounters) {
  ASSERT_OK_AND_ASSIGN(FlightCpuStats stats,
                       ParseFlightCpuStats(StatsFile(
                           {{"entries", "9"},
                            {"overrun", "1"},
                            {"commit overrun", "2"},
                            {"dropped events", "3"},
                            {"read events", "18446744073709551615"}})));
  EXPECT_EQ(stats.entries, 9u);
  EXPECT_EQ(stats.overrun, 1u);
  EXPECT_EQ(stats.commit_overrun, 2u);
  EXPECT_EQ(stats.dropped, 3u);
  EXPECT_EQ(stats.read_events, 18446744073709551615u);
}

TEST(FlightReaderTest, ACounterThatIsNotANumberIsAnErrorNotZero) {
  for (std::string_view key : {"entries", "overrun", "commit overrun",
                               "dropped events", "read events"}) {
    for (std::string_view bad :
         {"abc", "-1", "", "99999999999999999999", "1 2", "0x10"}) {
      EXPECT_THAT(ParseFlightCpuStats(
                      StatsFile({{std::string(key), std::string(bad)}})),
                  StatusIs(absl::StatusCode::kInvalidArgument,
                           HasSubstr(std::string(key))))
          << key << ": '" << bad << "'";
    }
  }
}

TEST(FlightReaderTest, AMissingOrRepeatedCounterIsAnError) {
  for (std::string_view key : {"entries", "overrun", "commit overrun",
                               "dropped events", "read events"}) {
    std::string text = StatsFile();
    size_t at = text.find(absl::StrCat(key, ": "));
    ASSERT_NE(at, std::string::npos);
    size_t end = text.find('\n', at);
    std::string line = text.substr(at, end - at + 1);
    std::string missing = text;
    missing.erase(at, line.size());
    EXPECT_THAT(ParseFlightCpuStats(missing),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         HasSubstr(std::string(key))))
        << "missing " << key;
    EXPECT_THAT(ParseFlightCpuStats(text + line),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         HasSubstr(std::string(key))))
        << "repeated " << key;
  }
}

TEST(FlightReaderTest, StatsRecordSumsToDecodedEventCount) {
  ASSERT_THAT(StartInstance(), IsOk());
  absl::Cleanup cleanup = [] { RemoveInstance(); };
  for (int cpu = 0; cpu < kCpus; ++cpu) {
    ASSERT_THAT(WriteMarkers(cpu, kMarkersPerCpu), IsOk());
  }
  ASSERT_THAT(Write(Path("tracing_on"), "0"), IsOk());

  std::string path = absl::StrCat(kTestTmpDir, "/flight_reader_stats.raw");
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor fd,
      backing::Openat(DirFd::Cwd(), path, O_WRONLY | O_CREAT | O_TRUNC,
                      testonly::kFileMode));
  FlightDrainStats drain_stats;
  ASSERT_THAT(DrainFlightPages(Tracefs(), fd, &drain_stats), IsOk());
  ASSERT_THAT(WriteFlightStatsRecord(Tracefs(), fd), IsOk());
  ASSERT_THAT(fd.Close(), IsOk());

  ASSERT_OK_AND_ASSIGN(std::string wire, testonly::ReadFileToString(path));
  ASSERT_OK_AND_ASSIGN(FlightStream stream, DecodeFlightStream(wire));
  EXPECT_FALSE(stream.cut);
  EXPECT_EQ(stream.events.size(), static_cast<size_t>(kCpus * kMarkersPerCpu));
  ASSERT_TRUE(stream.stats.has_value());

  std::string stats_text = stream.stats.value_or("");
  uint64_t total_read_events = 0;
  for (std::string_view line :
       absl::StrSplit(stats_text, '\n', absl::SkipEmpty())) {
    size_t pos = line.find("read_events=");
    ASSERT_NE(pos, std::string_view::npos) << line;
    std::string_view rest =
        line.substr(pos + std::string_view("read_events=").size());
    size_t space = rest.find(' ');
    uint64_t count = 0;
    ASSERT_TRUE(absl::SimpleAtoi(rest.substr(0, space), &count));
    total_read_events += count;
    EXPECT_THAT(line, HasSubstr(" entries=0")) << "the ring was drained";
  }
  EXPECT_EQ(total_read_events, stream.events.size());
}

// entries is what is still in the ring: the host check wants it 0 after the
// last drain, so the record must carry the kernel's number, not a constant.
// tracing_on=0 does not wait for a write in flight on another CPU, so a
// stray entry is possible in principle (the markers are written by this
// thread before it, which leaves the window empty here).
TEST(FlightReaderTest, StatsRecordCarriesTheEntriesLeftInTheRing) {
  ASSERT_THAT(StartInstance(), IsOk());
  absl::Cleanup cleanup = [] { RemoveInstance(); };
  for (int cpu = 0; cpu < kCpus; ++cpu) {
    ASSERT_THAT(WriteMarkers(cpu, kMarkersPerCpu), IsOk());
  }
  ASSERT_THAT(Write(Path("tracing_on"), "0"), IsOk());

  std::string path = absl::StrCat(kTestTmpDir, "/flight_reader_entries.raw");
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor fd,
      backing::Openat(DirFd::Cwd(), path, O_WRONLY | O_CREAT | O_TRUNC,
                      testonly::kFileMode));
  ASSERT_THAT(WriteFlightStatsRecord(Tracefs(), fd), IsOk());
  ASSERT_THAT(fd.Close(), IsOk());

  ASSERT_OK_AND_ASSIGN(std::string wire, testonly::ReadFileToString(path));
  ASSERT_OK_AND_ASSIGN(FlightStream stream, DecodeFlightStream(wire));
  ASSERT_TRUE(stream.stats.has_value());
  std::string stats_text = stream.stats.value_or("");
  // One line per CPU: a pattern over the whole text would match across lines.
  // Each line names its own CPU: a writer that printed one CPU's line twice,
  // or labelled the lines cpu0 and cpu7, would still have kCpus lines with
  // entries.
  std::vector<std::string> cpu_names;
  for (std::string_view line :
       absl::StrSplit(stats_text, '\n', absl::SkipEmpty())) {
    EXPECT_THAT(std::string(line), ContainsRegex(" entries=[1-9]")) << line;
    cpu_names.emplace_back(line.substr(0, line.find(' ')));
  }
  std::vector<std::string> want_names;
  want_names.reserve(kCpus);
  for (int cpu = 0; cpu < kCpus; ++cpu) {
    want_names.push_back(absl::StrCat("cpu", cpu));
  }
  EXPECT_THAT(cpu_names, UnorderedElementsAreArray(want_names));
}

}  // namespace
}  // namespace dcfs
