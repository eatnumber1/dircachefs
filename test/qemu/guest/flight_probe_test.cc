// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the flight recorder relies on, tried on the pinned kernel in a guest
// (docs/plan/notes/kernel-tracing-2026-10-31.md, "Flight recorder design" and
// "Unverified, and open"): a tracefs instance of its own, trace_clock
// "counter", trace_marker, the stats file's loss counters, the fuse events
// once the module is loaded, and a kprobe on vfs_rename that prints both
// dentries' names, once for each rename (lock_rename is no choice: whether a
// kprobe on it sees the rename depends on the compiler inlining it). Each
// test names the claim it checks; a failure here is a claim of the note that
// is wrong.

#include <fcntl.h>

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/tracefs.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::dcfs::kDirMode;
using ::dcfs::kFileMode;
using ::dcfs::kTracing;
using ::dcfs::NewInstance;
using ::dcfs::RemoveInstance;
using ::dcfs::TracefsPath;
using ::dcfs::Write;
using ::testing::Gt;
using ::testing::HasSubstr;
using ::testing::Lt;

// The text of a "trace" file as (timestamp, line) pairs; the counter clock
// prints its count where a time would be (ftrace.rst, "trace_clock").
std::vector<std::pair<double, std::string>> Events(const std::string &trace) {
  std::vector<std::pair<double, std::string>> events;
  for (std::string_view line : absl::StrSplit(trace, '\n')) {
    if (line.empty() || line[0] == '#') continue;
    size_t colon = line.find(": ");
    if (colon == std::string_view::npos) continue;
    size_t space = line.substr(0, colon).rfind(' ');
    double stamp = 0;
    if (space == std::string_view::npos ||
        !absl::SimpleAtod(line.substr(space + 1, colon - space - 1), &stamp)) {
      continue;
    }
    events.emplace_back(stamp, std::string(line));
  }
  return events;
}

// Claim: an instance of its own takes trace_clock "counter" and the
// "overwrite" option off, records a trace_marker write and a sched event, and
// its events come out with strictly increasing counts.
TEST(FlightProbeTest, InstanceWithCounterClockRecordsMarkersInOrder) {
  ASSERT_THAT(NewInstance(), IsOk());
  absl::Cleanup cleanup = [] { RemoveInstance(); };
  ASSERT_THAT(Write(TracefsPath("trace_clock"), "counter"), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string clock,
                       ReadFileToString(TracefsPath("trace_clock")));
  EXPECT_THAT(clock, HasSubstr("[counter]"));
  ASSERT_THAT(Write(TracefsPath("options/overwrite"), "0"), IsOk());
  ASSERT_THAT(Write(TracefsPath("events/sched/sched_switch/enable"), "1"),
              IsOk());
  ASSERT_THAT(Write(TracefsPath("tracing_on"), "1"), IsOk());
  ASSERT_THAT(Write(TracefsPath("trace_marker"), "flight-probe-a"), IsOk());
  ASSERT_THAT(Write(TracefsPath("trace_marker"), "flight-probe-b"), IsOk());
  ASSERT_THAT(Write(TracefsPath("tracing_on"), "0"), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string trace,
                       ReadFileToString(TracefsPath("trace")));
  auto events = Events(trace);
  ASSERT_THAT(events.size(), Gt(1u)) << trace;
  // The first count of a fresh instance is not 1 (the guest printed 2): the
  // note's host tool cannot take the first id as the start of the run, so the
  // reader writes a start marker
  // (docs/plan/notes/kernel-tracing-2026-10-31.md).
  EXPECT_THAT(events.front().first, Gt(0.0));
  size_t a = trace.find("flight-probe-a");
  size_t b = trace.find("flight-probe-b");
  ASSERT_NE(a, std::string::npos) << trace;
  ASSERT_NE(b, std::string::npos) << trace;
  EXPECT_THAT(a, Lt(b)) << "markers come out in write order";
  for (size_t i = 1; i < events.size(); ++i) {
    EXPECT_THAT(events[i].first, Gt(events[i - 1].first))
        << events[i - 1].second << "\n"
        << events[i].second;
  }
}

// Claim: per_cpu/cpuN/stats names the loss counters the note lists.
TEST(FlightProbeTest, StatsNamesTheLossCounters) {
  ASSERT_THAT(NewInstance(), IsOk());
  absl::Cleanup cleanup = [] { RemoveInstance(); };
  ASSERT_OK_AND_ASSIGN(std::string stats,
                       ReadFileToString(TracefsPath("per_cpu/cpu0/stats")));
  EXPECT_THAT(stats, HasSubstr("overrun:"));
  EXPECT_THAT(stats, HasSubstr("dropped events:"));
  EXPECT_THAT(stats, HasSubstr("commit overrun:"));
}

// Claim: the fuse module's events exist in an instance once the module is
// loaded (the guest loads fuse before the test body).
TEST(FlightProbeTest, FuseEventsExistInTheInstance) {
  ASSERT_THAT(NewInstance(), IsOk());
  absl::Cleanup cleanup = [] { RemoveInstance(); };
  EXPECT_THAT(Write(TracefsPath("events/fuse/fuse_request_send/enable"), "1"),
              IsOk());
  EXPECT_THAT(Write(TracefsPath("events/fuse/fuse_request_end/enable"), "1"),
              IsOk());
}

std::string ErrorLog() {
  auto log = ReadFileToString(absl::StrCat(kTracing, "/error_log"));
  return log.ok() ? *log : std::string("(no error_log)");
}

// Runs one rename of a file `f` between two directories of a fresh tree while
// the instance records, and returns its trace. The probe sees the whole guest,
// whose memory sampler (mem_sampler.cc) renames a file of its own whenever it
// takes a sample; `other` is renamed too, so that each trace has such a rename.
absl::StatusOr<std::string> TraceOneRename(std::string_view probe,
                                           std::string_view event) {
  RETURN_IF_ERROR(NewInstance());
  RETURN_IF_ERROR(Write(absl::StrCat(kTracing, "/kprobe_events"), probe))
      << " error_log: " << ErrorLog();
  RETURN_IF_ERROR(Write(TracefsPath("trace_clock"), "counter"));
  RETURN_IF_ERROR(Write(
      TracefsPath(absl::StrCat("events/kprobes/", event, "/enable")), "1"));
  RETURN_IF_ERROR(Write(TracefsPath("tracing_on"), "1"));
  std::string root = "/tmp/flight_probe_rename";
  RemoveAll(root);
  RETURN_IF_ERROR(BackingMkdirat(DirFd::kCwd, root, kDirMode));
  RETURN_IF_ERROR(BackingMkdirat(DirFd::kCwd, root + "/from_dir", kDirMode));
  RETURN_IF_ERROR(BackingMkdirat(DirFd::kCwd, root + "/to_dir", kDirMode));
  ASSIGN_OR_RETURN(auto file, BackingOpenat(DirFd::kCwd, root + "/from_dir/f",
                                            O_CREAT | O_WRONLY, kFileMode));
  (void)file;
  ASSIGN_OR_RETURN(auto other, BackingOpenat(DirFd::kCwd, root + "/other.new",
                                             O_CREAT | O_WRONLY, kFileMode));
  (void)other;
  RETURN_IF_ERROR(BackingRenameat2(DirFd::kCwd, root + "/other.new",
                                   DirFd::kCwd, root + "/other", 0));
  RETURN_IF_ERROR(BackingRenameat2(DirFd::kCwd, root + "/from_dir/f",
                                   DirFd::kCwd, root + "/to_dir/f", 0));
  RETURN_IF_ERROR(Write(TracefsPath("tracing_on"), "0"));
  return ReadFileToString(TracefsPath("trace"));
}

// Claim: a kprobe on vfs_rename, which runs with both parents locked, prints
// both dentries' names through BTF argument names and the %pd type (the %pd
// syntax is the kernel's own selftest at v6.18.59,
// tools/testing/selftests/ftrace/test.d/kprobe/kprobe_args_vfs.tc:
// `p:testprobe dput name=$arg1:%pd`; `rd->old_dentry` is a field of the
// function's `struct renamedata *rd` argument, CONFIG_PROBE_EVENTS_BTF_ARGS).
// kprobe_events is global; the probe is removed afterwards.
TEST(FlightProbeTest, KprobeOnVfsRenameNamesBothEntries) {
  absl::Cleanup cleanup = [] {
    // The instance goes first: an O_TRUNC open of kprobe_events fails with
    // EBUSY while a probe's event is enabled (trace_kprobe.c:1341-1344).
    RemoveInstance();
    (void)Write(absl::StrCat(kTracing, "/kprobe_events"), "");
  };
  ASSERT_OK_AND_ASSIGN(
      std::string trace,
      TraceOneRename("p:flight_probe_vfsren vfs_rename old=rd->old_dentry:%pd "
                     "new=rd->new_dentry:%pd\n",
                     "flight_probe_vfsren"));
  EXPECT_THAT(trace, HasSubstr("flight_probe_vfsren"));
  EXPECT_THAT(trace, HasSubstr("old=\"f\""));
  EXPECT_THAT(trace, HasSubstr("new=\"f\""));
}

// Claim (a correction of the note): the recorder takes the rename span from
// vfs_rename, not lock_rename. do_renameat2 (fs/namei.c) calls lock_rename,
// an exported function in the same file, so whether a kprobe on the symbol
// sees an ordinary rename depends on whether the compiler inlined the call
// (gcc did, clang does not): that is no fact to rely on. What the recorder
// relies on is that vfs_rename, which do_renameat2 calls once for the rename
// with both parents locked, fires exactly once for one rename(2).
TEST(FlightProbeTest, KprobeOnVfsRenameFiresOncePerRename) {
  absl::Cleanup cleanup = [] {
    // The instance goes first: an O_TRUNC open of kprobe_events fails with
    // EBUSY while a probe's event is enabled (trace_kprobe.c:1341-1344).
    RemoveInstance();
    (void)Write(absl::StrCat(kTracing, "/kprobe_events"), "");
  };
  ASSERT_OK_AND_ASSIGN(
      std::string trace,
      TraceOneRename("p:flight_probe_vfsren vfs_rename old=rd->old_dentry:%pd "
                     "new=rd->new_dentry:%pd\n",
                     "flight_probe_vfsren"));
  int hits = 0;
  for (std::string_view line : absl::StrSplit(trace, '\n')) {
    if (!line.starts_with('#') &&
        absl::StrContains(line, "flight_probe_vfsren") &&
        absl::StrContains(line, "old=\"f\"")) {
      ++hits;
    }
  }
  EXPECT_EQ(hits, 1) << trace;
}

}  // namespace
}  // namespace dcfs
