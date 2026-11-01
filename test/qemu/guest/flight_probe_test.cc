// SPDX-License-Identifier: MIT
// What the flight recorder relies on, tried on the pinned kernel in a guest
// (docs/plan/notes/kernel-tracing-2026-10-31.md, "Flight recorder design" and
// "Unverified, and open"): a tracefs instance of its own, trace_clock
// "counter", trace_marker, the stats file's loss counters, the fuse events
// once the module is loaded, and a kprobe on vfs_rename that prints both
// dentries' names (a kprobe on lock_rename does not see an ordinary rename:
// it is inlined). Each test names the claim it checks; a failure here is a
// claim of the note that is wrong.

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
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::Gt;
using ::testing::HasSubstr;
using ::testing::Lt;
using ::testing::Not;

constexpr std::string_view kTracing = "/sys/kernel/tracing";
constexpr mode_t kDirMode = 0755;
constexpr mode_t kFileMode = 0600;
constexpr std::string_view kInstance =
    "/sys/kernel/tracing/instances/dcfs_flight_probe";

absl::Status Write(std::string_view path, std::string_view text) {
  ASSIGN_OR_RETURN(auto fd, backing::Openat(DirFd::Cwd(), path,
                                            O_WRONLY | O_TRUNC, kFileMode));
  RETURN_IF_ERROR(backing::Write(fd, text.data(), text.size()).status())
      << " to " << path << ": " << text;
  return absl::OkStatus();
}

std::string Path(std::string_view name) {
  return absl::StrCat(kInstance, "/", name);
}

// The guest's init mounts sysfs, not tracefs (tools/nfs_stock_trace.cc has the
// same step).
absl::Status EnsureTracefs() {
  auto st =
      backing::Fstatat(DirFd::Cwd(), absl::StrCat(kTracing, "/instances"));
  if (st.ok()) return absl::OkStatus();
  if (!absl::IsNotFound(st.status())) return st.status();
  return backing::Mount("tracefs", kTracing, "tracefs", 0, nullptr);
}

void RemoveInstance() {
  // rmdir removes an instance and disables its events (ftrace.rst,
  // "Instances"); none is there on the first run.
  (void)backing::Unlinkat(DirFd::Cwd(), kInstance, AT_REMOVEDIR);
}

absl::Status NewInstance() {
  RETURN_IF_ERROR(EnsureTracefs());
  RemoveInstance();
  return backing::Mkdirat(DirFd::Cwd(), kInstance, kDirMode);
}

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
  ASSERT_THAT(Write(Path("trace_clock"), "counter"), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string clock,
                       testonly::ReadFileToString(Path("trace_clock")));
  EXPECT_THAT(clock, HasSubstr("[counter]"));
  ASSERT_THAT(Write(Path("options/overwrite"), "0"), IsOk());
  ASSERT_THAT(Write(Path("events/sched/sched_switch/enable"), "1"), IsOk());
  ASSERT_THAT(Write(Path("tracing_on"), "1"), IsOk());
  ASSERT_THAT(Write(Path("trace_marker"), "flight-probe-a"), IsOk());
  ASSERT_THAT(Write(Path("trace_marker"), "flight-probe-b"), IsOk());
  ASSERT_THAT(Write(Path("tracing_on"), "0"), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string trace,
                       testonly::ReadFileToString(Path("trace")));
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
                       testonly::ReadFileToString(Path("per_cpu/cpu0/stats")));
  EXPECT_THAT(stats, HasSubstr("overrun:"));
  EXPECT_THAT(stats, HasSubstr("dropped events:"));
  EXPECT_THAT(stats, HasSubstr("commit overrun:"));
}

// Claim: the fuse module's events exist in an instance once the module is
// loaded (the guest loads fuse before the test body).
TEST(FlightProbeTest, FuseEventsExistInTheInstance) {
  ASSERT_THAT(NewInstance(), IsOk());
  absl::Cleanup cleanup = [] { RemoveInstance(); };
  EXPECT_THAT(Write(Path("events/fuse/fuse_request_send/enable"), "1"), IsOk());
  EXPECT_THAT(Write(Path("events/fuse/fuse_request_end/enable"), "1"), IsOk());
}

std::string ErrorLog() {
  auto log = testonly::ReadFileToString(absl::StrCat(kTracing, "/error_log"));
  return log.ok() ? *log : std::string("(no error_log)");
}

// Runs one rename of a file between two directories of a fresh tree while the
// instance records, and returns its trace.
absl::StatusOr<std::string> TraceOneRename(std::string_view probe,
                                           std::string_view event) {
  RETURN_IF_ERROR(NewInstance());
  RETURN_IF_ERROR(Write(absl::StrCat(kTracing, "/kprobe_events"), probe))
      << " error_log: " << ErrorLog();
  RETURN_IF_ERROR(Write(Path("trace_clock"), "counter"));
  RETURN_IF_ERROR(
      Write(Path(absl::StrCat("events/kprobes/", event, "/enable")), "1"));
  RETURN_IF_ERROR(Write(Path("tracing_on"), "1"));
  std::string root = "/tmp/flight_probe_rename";
  testonly::RemoveAll(root);
  RETURN_IF_ERROR(backing::Mkdirat(DirFd::Cwd(), root, kDirMode));
  RETURN_IF_ERROR(backing::Mkdirat(DirFd::Cwd(), root + "/from_dir", kDirMode));
  RETURN_IF_ERROR(backing::Mkdirat(DirFd::Cwd(), root + "/to_dir", kDirMode));
  ASSIGN_OR_RETURN(auto file,
                   backing::Openat(DirFd::Cwd(), root + "/from_dir/f",
                                   O_CREAT | O_WRONLY, kFileMode));
  (void)file;
  RETURN_IF_ERROR(backing::Renameat2(DirFd::Cwd(), root + "/from_dir/f",
                                     DirFd::Cwd(), root + "/to_dir/f", 0));
  RETURN_IF_ERROR(Write(Path("tracing_on"), "0"));
  return testonly::ReadFileToString(Path("trace"));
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

// Claim (a correction of the note): lock_rename is called by do_renameat2 in
// the same file (fs/namei.c:5343 at v6.18.59), so the compiler inlines it and
// a kprobe on the out-of-line symbol does not see an ordinary rename: the
// recorder uses vfs_rename (above), not lock_rename, for the rename span.
TEST(FlightProbeTest, KprobeOnLockRenameDoesNotSeeTheInKernelRename) {
  absl::Cleanup cleanup = [] {
    // The instance goes first: an O_TRUNC open of kprobe_events fails with
    // EBUSY while a probe's event is enabled (trace_kprobe.c:1341-1344).
    RemoveInstance();
    (void)Write(absl::StrCat(kTracing, "/kprobe_events"), "");
  };
  ASSERT_OK_AND_ASSIGN(
      std::string trace,
      TraceOneRename("p:flight_probe_lockren lock_rename p1=$arg1:%pd "
                     "p2=$arg2:%pd\n",
                     "flight_probe_lockren"));
  EXPECT_THAT(trace, Not(HasSubstr("flight_probe_lockren"))) << trace;
}

}  // namespace
}  // namespace dcfs
