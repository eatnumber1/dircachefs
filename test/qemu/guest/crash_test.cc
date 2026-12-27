// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A daemon killed while files are open for writing: the next one serves the
// size and time that the writers left on the backing, not those cached before,
// connects a handle of a directory the recovery forgot, and serves what nobody
// wrote to with no read of the disk. Then a change behind dcfs's back, which
// is unsupported: an open that comes upon it shows the new contents and logs
// one "out-of-band" warning, and dcfs's own mutations log none. One test: its
// run is traced too (trace_crash_test).
#include <fcntl.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/exported_handle.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::ElementsAre;
using ::testing::Gt;

constexpr std::string_view kMnt = "/mnt";
// chosen: sizes that tell one write from another.
constexpr size_t kOldBytes = 1000;
constexpr size_t kAppended = 4096;
constexpr size_t kAppendedLater = 100;
// chosen: the modes a file is made with and changed to.
constexpr mode_t kMode = 0644;
constexpr mode_t kNewMode = 0600;

std::string Mnt(std::string_view name) { return absl::StrCat(kMnt, "/", name); }

// chosen: long before now, so that a write now changes the time.
absl::Status Age(const std::string &path) {
  constexpr absl::Time kLongAgo = absl::FromUnixSeconds(1'000'000'000);
  struct timespec times[2] = {absl::ToTimespec(kLongAgo),
                              absl::ToTimespec(kLongAgo)};
  return BackingUtimensat(DirFd::kCwd, path, times, 0);
}

absl::StatusOr<off_t> SizeOf(const std::string &path) {
  ASSIGN_OR_RETURN(struct stat st, syscalls::stat(path));
  return st.st_size;
}

// Opens `path` and writes `bytes` bytes at its end, and leaves it open.
absl::StatusOr<FileDescriptor> OpenAndAppend(const std::string &path, int flags,
                                             size_t bytes) {
  ASSIGN_OR_RETURN(
      FileDescriptor file,
      BackingOpenat(DirFd::kCwd, path, O_WRONLY | O_APPEND | flags, kMode));
  std::string text(bytes, 'x');
  RETURN_IF_ERROR(BackingWrite(file, text.data(), text.size()).status());
  return file;
}

absl::Status Append(const std::string &path, std::string_view text) {
  ASSIGN_OR_RETURN(FileDescriptor file,
                   BackingOpenat(DirFd::kCwd, path, O_WRONLY | O_APPEND));
  return BackingWrite(file, text.data(), text.size()).status();
}

class CrashTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_THAT(Mkdir(source_), IsOk());
    for (std::string_view directory : {"d", "e", "empty"}) {
      ASSERT_THAT(Mkdir(Src(directory)), IsOk());
    }
    ASSERT_THAT(WriteFile(Src("f"), std::string(kOldBytes, '\0')), IsOk());
    for (std::string_view file : {"h", "d/u1", "d/u2", "u3"}) {
      ASSERT_THAT(WriteFile(Src(file), file), IsOk());
    }
    ASSERT_THAT(Age(Src("f")), IsOk());
    ASSERT_THAT(Age(Src("h")), IsOk());
    ASSERT_THAT(CountInto(daemon_.counters), IsOk());
    ASSERT_THAT(Start(), IsOk());
  }

  void TearDown() override {
    if (mount_ != nullptr) EXPECT_THAT(mount_->Unmount(), IsOk());
  }

  absl::Status Start() {
    ASSIGN_OR_RETURN(mount_, StartDcfsMount({.source = source_,
                                             .mountpoint = std::string(kMnt),
                                             .cache_db = "/cache/dcfs.db"}));
    ASSIGN_OR_RETURN(daemon_.pid, mount_->Running());
    return absl::OkStatus();
  }

  std::string Src(std::string_view name) const {
    return absl::StrCat(source_, "/", name);
  }

  void ExpectServedIsBacking(std::string_view name) const {
    ASSERT_OK_AND_ASSIGN(struct stat served, syscalls::stat(Mnt(name)));
    ASSERT_OK_AND_ASSIGN(struct stat backing, syscalls::stat(Src(name)));
    EXPECT_EQ(served.st_size, backing.st_size) << name;
    EXPECT_EQ(absl::TimeFromTimespec(served.st_mtim),
              absl::TimeFromTimespec(backing.st_mtim))
        << name;
  }

  absl::StatusOr<int> OutOfBandWarnings() const {
    ASSIGN_OR_RETURN(std::string log, mount_->Log());
    std::vector<std::string_view> lines = absl::StrSplit(log, '\n');
    return absl::c_count_if(lines, [](std::string_view line) {
      return absl::StrContains(line, "out-of-band");
    });
  }

  // Kills the daemon while f and g are open and have been written to, and just
  // after a create in e.
  void CrashWithOpenWriters() const {
    ASSERT_OK_AND_ASSIGN(FileDescriptor appended,
                         OpenAndAppend(Mnt("f"), 0, kAppended));
    ASSERT_OK_AND_ASSIGN(FileDescriptor created,
                         OpenAndAppend(Mnt("g"), O_CREAT | O_EXCL, 6));
    EXPECT_THAT(SizeOf(Src("f")), IsOkAndHolds(kOldBytes + kAppended));
    EXPECT_THAT(SizeOf(Src("g")), IsOkAndHolds(6));
    ASSERT_THAT(WriteFile(Mnt("e/x")), IsOk());
    EXPECT_THAT(OutOfBandWarnings(), IsOkAndHolds(0));
    ASSERT_THAT(mount_->Crash(), IsOk());
  }

  // The kernel connects the directory with a LOOKUP of its "..", which dcfs
  // must answer though the recovery forgot e's own entry.
  static void ExpectConnects(const ExportedHandle &handle) {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor root,
        BackingOpenat(DirFd::kCwd, kMnt, O_RDONLY | O_DIRECTORY));
    ASSERT_OK_AND_ASSIGN(FileDescriptor directory,
                         BackingOpenByHandleAt(root, handle.get(), O_RDONLY));
    ASSERT_OK_AND_ASSIGN(struct stat opened, BackingFstat(directory));
    ASSERT_OK_AND_ASSIGN(struct stat named, syscalls::stat(Mnt("e")));
    EXPECT_EQ(opened.st_ino, named.st_ino);
  }

  // Nothing has flushed or released the writer's open when the size is asked
  // for, so only a statx of the open backing file answers right.
  void ExpectALiveWritersSizeIsSeen() const {
    ASSERT_OK_AND_ASSIGN(FileDescriptor writer,
                         OpenAndAppend(Mnt("f"), 0, kAppendedLater));
    EXPECT_THAT(SizeOf(Mnt("f")),
                IsOkAndHolds(kOldBytes + kAppended + kAppendedLater));
    ASSERT_THAT(writer.Close(), IsOk());
    ExpectServedIsBacking("f");
  }

  // Every name and its attributes, of the files written during the crash too:
  // they have been read again by now.
  void ExpectServedFromTheCache() const {
    ASSERT_THAT(WaitForReleases(daemon_), IsOk());
    ASSERT_THAT(DropCachesQuiesced(source_), IsOk());
    ASSERT_THAT(WaitForForgets(daemon_), IsOk());
    ASSERT_OK_AND_ASSIGN(uint64_t before, CostCgroupReadRequests("vdb"));
    for (std::string_view file : {"d/u1", "d/u2", "u3"}) {
      EXPECT_THAT(SizeOf(Mnt(file)), IsOkAndHolds(file.size())) << file;
    }
    EXPECT_THAT(ListTree(Mnt("d")),
                IsOkAndHolds(ElementsAre(Mnt("d/u1"), Mnt("d/u2"))));
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> names, ListDirectory(kMnt));
    EXPECT_THAT(names, ElementsAre("d", "e", "empty", "f", "g", "h", "u3"));
    for (const std::string &name : names) {
      EXPECT_THAT(syscalls::stat(Mnt(name)), IsOk()) << name;
    }
    EXPECT_THAT(CostCgroupReadRequests("vdb"), IsOkAndHolds(before));
    // The counter sees a read.
    EXPECT_THAT(ReadFileToString(Src("f")), IsOk());
    EXPECT_THAT(CostCgroupReadRequests("vdb"), IsOkAndHolds(Gt(before)));
  }

  void ExpectAChangeBehindItsBackIsAdopted() const {
    ASSERT_THAT(SizeOf(Mnt("h")), IsOkAndHolds(1));
    ASSERT_THAT(Append(Src("h"), "extra"), IsOk());
    EXPECT_THAT(ReadFileToString(Mnt("h")), IsOkAndHolds("hextra"));
    EXPECT_THAT(OutOfBandWarnings(), IsOkAndHolds(1));
    // The kernel's own copy of the attributes stays until it lets go of the
    // inode (dcfs(8), "Limitations").
    ASSERT_THAT(DropCaches(source_), IsOk());
    EXPECT_THAT(SizeOf(Mnt("h")), IsOkAndHolds(6));
  }

  static absl::Status MutateEachWay() {
    constexpr uint8_t kValue[] = {'1'};
    RETURN_IF_ERROR(Mkdir(Mnt("d2")));
    RETURN_IF_ERROR(WriteFile(Mnt("d2/a"), "a"));
    RETURN_IF_ERROR(
        BackingLinkat(DirFd::kCwd, Mnt("d2/a"), DirFd::kCwd, Mnt("d2/b"), 0));
    RETURN_IF_ERROR(syscalls::rename(Mnt("d2/b"), Mnt("c")));
    RETURN_IF_ERROR(BackingFchmodat(DirFd::kCwd, Mnt("d2/a"), kNewMode, 0));
    RETURN_IF_ERROR(BackingSetxattr(Mnt("d2/a"), "user.x", kValue, 0));
    RETURN_IF_ERROR(BackingSetxattr(Mnt("d"), "user.y", kValue, 0));
    RETURN_IF_ERROR(BackingRemovexattr(Mnt("d2/a"), "user.x"));
    RETURN_IF_ERROR(Append(Mnt("d2/a"), "more"));
    RETURN_IF_ERROR(Age(Mnt("d/u1")));
    RETURN_IF_ERROR(syscalls::rename(Mnt("d/u2"), Mnt("d2/u2")));
    RETURN_IF_ERROR(Mkdir(Mnt("d/sub")));
    RETURN_IF_ERROR(syscalls::rename(Mnt("d/sub"), Mnt("d2/sub")));
    RETURN_IF_ERROR(syscalls::unlink(Mnt("c")));
    return BackingUnlinkat(DirFd::kCwd, Mnt("d2/sub"), AT_REMOVEDIR);
  }

  // Opens each file, and each directory as the parent of a create: an open is
  // where dcfs compares what it has with the backing.
  absl::Status OpenAll() const {
    RETURN_IF_ERROR(DropCaches(source_));
    RETURN_IF_ERROR(Snapshot(kMnt).status());
    for (std::string_view file : {"z", "d/z", "d2/z"}) {
      RETURN_IF_ERROR(WriteFile(Mnt(file)));
    }
    return syscalls::unlink(Mnt("d/z"));
  }

  std::string source_ = absl::StrCat(TestTmp(), "/src");
  DaemonCounters daemon_ = {.counters = "/tmp/counters",
                            .mount = std::string(kMnt)};
  std::unique_ptr<DaemonMount> absl_nullable mount_;
};

TEST_F(CrashTest, TheNextDaemonServesWhatTheWritersLeft) {
  // Every name and attribute is cached.
  ASSERT_THAT(Snapshot(kMnt), IsOk());
  ExpectServedIsBacking("f");
  ASSERT_OK_AND_ASSIGN(ExportedHandle handle, ExportedHandle::Of(Mnt("e")));
  ASSERT_NO_FATAL_FAILURE(CrashWithOpenWriters());

  ASSERT_THAT(Start(), IsOk());
  ExpectConnects(handle);
  ExpectServedIsBacking("f");
  ExpectServedIsBacking("g");
  EXPECT_THAT(ReadFileToString(Mnt("g")), IsOkAndHolds("xxxxxx"));
  ExpectALiveWritersSizeIsSeen();
  ExpectServedFromTheCache();

  ExpectAChangeBehindItsBackIsAdopted();
  ASSERT_THAT(MutateEachWay(), IsOk());
  ASSERT_THAT(OpenAll(), IsOk());
  EXPECT_THAT(OutOfBandWarnings(), IsOkAndHolds(1));
}

}  // namespace
}  // namespace dcfs
