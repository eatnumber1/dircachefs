// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A measurement, not for main: what one sync point after one kind of change
// costs (F4234), by the daemon's counters and the disk's.
#include <fcntl.h>
#include <sys/stat.h>

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/spinup_disk.h"
#include "test/qemu/guest/spinup_ratchet_judge.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

constexpr char kCounters[] = "/tmp/measure.counters";
constexpr char kTestutil[] = "/test/data/testutil";

std::string Flag(std::string_view flag) {
  for (const std::string &word : ::testing::internal::GetArgvs()) {
    if (word.starts_with(flag)) return word.substr(flag.size());
  }
  return "";
}

absl::StatusOr<std::map<std::string, int64_t>> Lines() {
  ASSIGN_OR_RETURN(std::string text, ReadFileToString(kCounters));
  std::map<std::string, int64_t> lines;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    std::vector<std::string> words = absl::StrSplit(line, ' ');
    int64_t value = 0;
    if (words.size() == 2 && absl::SimpleAtoi(words[1], &value)) {
      lines[words[0]] = value;
    }
  }
  return lines;
}

absl::Status CreateAs(const std::string &path, int flags,
                      std::string_view data, bool fsync) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::kCwd, path, O_CREAT | O_EXCL | flags,
                                 0644));
  if (!data.empty()) {
    RETURN_IF_ERROR(BackingPwrite(fd, data.data(), data.size(), 0).status());
  }
  return fsync ? BackingFsync(fd) : absl::OkStatus();
}

TEST(SyncMeasureTest, OnePointAfterEachChange) {
  std::string label = Flag("--label=");
  BackingDisk disk(Flag("--fs="), "noatime", "/dev/vdb", "/src");
  ASSERT_THAT(disk.Open(), IsOk());
  ASSERT_THAT(disk.Mount(), IsOk());
  ASSERT_THAT(Mkdir("/src/d"), IsOk());
  ASSERT_OK_AND_ASSIGN(QuietWriteback quiet, QuietWriteback::Pin());
  ASSERT_THAT(Mkdir("/tmp/measure-cache"), IsOk());
  ASSERT_THAT(CountInto(kCounters), IsOk());
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount,
                       StartDcfsMount({.source = "/src",
                                       .mountpoint = "/mnt",
                                       .cache_db = "/tmp/measure-cache/c.db"}));
  ASSERT_OK_AND_ASSIGN(pid_t pid, mount->Running());
  DaemonCounters daemon = {.counters = kCounters, .mount = "/mnt", .pid = pid};
  auto barrier = [&daemon]() -> absl::Status {
    RETURN_IF_ERROR(WaitForReleases(daemon));
    return Barrier(daemon);
  };
  std::string page(4096, 'a');
  struct Change {
    std::string what;
    std::function<absl::Status(int)> make;
  };
  auto name = [](std::string_view kind, int i) {
    return absl::StrCat("/mnt/d/", kind, i);
  };
  std::vector<Change> changes = {
      {"mkdir", [&](int i) { return Mkdir(name("dir", i)); }},
      {"create", [&](int i) { return CreateAs(name("e", i), O_RDONLY, "", false); }},
      {"create+write", [&](int i) { return CreateAs(name("w", i), O_WRONLY, page, false); }},
      {"create+write+fsync", [&](int i) { return CreateAs(name("s", i), O_WRONLY, page, true); }},
  };
  for (const Change &change : changes) {
    for (int count : {1, 10}) {
      ASSERT_THAT(RunCommand({kTestutil, "sync-point", "/mnt", "--", "/bin/true"}),
                  IsOk());
      ASSERT_THAT(disk.Quiesce(), IsOk());
      ASSERT_THAT(disk.Quiesce(), IsOk());
      ASSERT_THAT(barrier(), IsOk());
      ASSERT_OK_AND_ASSIGN(auto c0, Lines());
      ASSERT_OK_AND_ASSIGN(Seen s0, disk.Read());
      for (int i = 0; i < count; ++i) {
        ASSERT_THAT(change.make(count * 100 + i), IsOk());
      }
      ASSERT_THAT(barrier(), IsOk());
      ASSERT_OK_AND_ASSIGN(auto c1, Lines());
      ASSERT_OK_AND_ASSIGN(Seen s1, disk.Read());
      ASSERT_THAT(RunCommand({kTestutil, "sync-point", "/mnt", "--", "/bin/true"}),
                  IsOk());
      ASSERT_THAT(barrier(), IsOk());
      ASSERT_OK_AND_ASSIGN(auto c2, Lines());
      ASSERT_OK_AND_ASSIGN(Seen s2, disk.Read());
      ASSERT_THAT(disk.Quiesce(), IsOk());
      ASSERT_OK_AND_ASSIGN(Seen s3, disk.Read());
      auto of = [](const std::map<std::string, int64_t> &after,
                   const std::map<std::string, int64_t> &before,
                   const std::string &key) {
        return after.at(key) - before.at(key);
      };
      constexpr char kCalls[] = "backing_calls";
      constexpr char kSyncs[] = "io.backing.sync_calls";
      absl::PrintF(
          "MEASURE %s|%s x%d|change: calls %d syncs %d writes %d flushes %d"
          "|point: calls %d syncs %d reads %d writes %d flushes %d"
          "|later: writes %d flushes %d|all: writes %d\n",
          label, change.what, count, of(c1, c0, kCalls), of(c1, c0, kSyncs),
          s1.writes - s0.writes, s1.flushes - s0.flushes, of(c2, c1, kCalls),
          of(c2, c1, kSyncs), s2.reads - s1.reads, s2.writes - s1.writes,
          s2.flushes - s1.flushes, s3.writes - s2.writes,
          s3.flushes - s2.flushes, s3.writes - s0.writes);
    }
  }
  ASSERT_THAT(StopDcfsMount(*mount, "/mnt"), IsOk());
  ASSERT_THAT(disk.Unmount(), IsOk());
}

}  // namespace
}  // namespace dcfs
