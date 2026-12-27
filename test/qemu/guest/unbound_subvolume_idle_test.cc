// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Whether subvolumes nobody binds over wake an idle disk (F1549). A stub's
// attributes are live (attr_timeout 0: DirCacheFS::PinnedRootStat), so every
// stat reaches dcfs; with the guest's caches dropped, a scan of a pool that
// holds subvolumes must read the disk no more than a scan of ordinary
// directories (formal/subvol_pins.tla, PinsKept). The layout is snapper's
// and btrbk's: SOURCE is a snapshot of a subvolume that held two nested ones
// (so it holds their placeholders), with subvolumes and snapshots of one in
// directories. None is bound over.
#include <fcntl.h>
#include <linux/btrfs.h>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/ioctl_named_requests.h"  // IWYU pragma: keep
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::IsEmpty;

constexpr std::string_view kTestutil = "/test/data/testutil";

// Copies `name` into an ioctl's fixed name field, keeping its last byte the
// NUL that ends it (the names here are a few bytes long).
template <typename Args>
void SetName(Args &args, std::string_view name) {
  name.copy(args.name, sizeof(args.name) - 1);
}

absl::StatusOr<FileDescriptor> OpenDirectory(std::string_view path) {
  return BackingOpenat(DirFd::kCwd, path, O_RDONLY | O_DIRECTORY);
}

// An empty subvolume `name` in the directory `dir`
// (fs/btrfs/ioctl.c:btrfs_ioctl_snap_create, create_subvol).
absl::Status MakeSubvolume(std::string_view dir, std::string_view name) {
  btrfs_ioctl_vol_args args = {};
  SetName(args, name);
  ASSIGN_OR_RETURN(FileDescriptor at, OpenDirectory(dir));
  return BackingIoctl<BTRFS_IOC_SUBVOL_CREATE>(at, &args).status();
}

// A writable snapshot `name` in `dir` of the subvolume at `source`
// (fs/btrfs/ioctl.c:btrfs_ioctl_snap_create_v2).
absl::Status MakeSnapshot(std::string_view source, std::string_view dir,
                          std::string_view name) {
  btrfs_ioctl_vol_args_v2 args = {};
  SetName(args, name);
  ASSIGN_OR_RETURN(FileDescriptor from, OpenDirectory(source));
  ASSIGN_OR_RETURN(FileDescriptor at, OpenDirectory(dir));
  return BackingIoctl<BTRFS_IOC_SNAP_CREATE_V2>(at,
                                                {.args = args, .named = from})
      .status();
}

// The paths of SOURCE, relative to it, by what they are to dcfs.
const std::vector<std::string> &OrdinaryDirectories() {
  static const absl::NoDestructor<std::vector<std::string>>
      kOrdinaryDirectories(std::vector<std::string>{
          "", "d", "plain", "plain/p0", "plain/p1", "plain/p2", "snaps",
          "snaps/1", "snaps/2", "s1", "s2"});
  return *kOrdinaryDirectories;
}
const std::vector<std::string> &OrdinaryFiles() {
  static const absl::NoDestructor<std::vector<std::string>> kOrdinaryFiles([] {
    std::vector<std::string> names{"f"};
    for (std::string_view dir : {"d", "plain/p0", "plain/p1", "plain/p2"}) {
      // chosen: names enough that a directory spans more than a node.
      constexpr int kFiles = 40;
      for (int i = 0; i < kFiles; ++i) {
        names.push_back(absl::StrCat(dir, "/file-", i));
      }
    }
    return names;
  }());
  return *kOrdinaryFiles;
}
// The subvolumes: stubs with a root of their own.
const std::vector<std::string> &Subvolumes() {
  static const absl::NoDestructor<std::vector<std::string>> kSubvolumes(
      std::vector<std::string>{"sv0", "sv1", "sv2", "sv3", "snaps/1/snapshot",
                               "snaps/2/snapshot"});
  return *kSubvolumes;
}
// The placeholders of the subvolumes SOURCE's own snapshot held.
const std::vector<std::string> &Placeholders() {
  static const absl::NoDestructor<std::vector<std::string>> kPlaceholders(
      std::vector<std::string>{"s1/n", "s2/n"});
  return *kPlaceholders;
}

// What a measurement saw.
struct Measured {
  uint64_t reads = 0;
  Costs daemon;
};

// The reads and the daemon's costs of `m`, for a failure's message.
std::string Describe(const Measured &m) {
  std::string text = absl::StrCat(m.reads, " reads;");
  for (const auto &[kind, count] : m.daemon) {
    absl::StrAppend(&text, " ", kind, "=", count);
  }
  return text;
}

class UnboundSubvolumeIdleTest : public ::testing::Test {
 protected:
  void SetUp() override {
    // Names of the case's own: each case makes its own tree and mount.
    std::string name =
        ::testing::UnitTest::GetInstance()->current_test_info()->name();
    base_ = absl::StrCat(TestTmp(), "/", name);
    cached_ = absl::StrCat("/mnt/", name, ".cached");
    counters_file_ = absl::StrCat("/tmp/", name, "-counters");
    std::string cache_dir = absl::StrCat("/tmp/", name, "-cache");
    ASSERT_THAT(Mkdir(base_), IsOk());
    ASSERT_THAT(Mkdir(cached_), IsOk());
    ASSERT_THAT(Mkdir(cache_dir), IsOk());
    ASSERT_THAT(MakeSubvolume(base_, "a"), IsOk());
    for (std::string_view dir : {"a/s1", "a/s2"}) {
      ASSERT_THAT(Mkdir(InBase(dir)), IsOk());
      ASSERT_THAT(MakeSubvolume(InBase(dir), "n"), IsOk());
    }
    ASSERT_THAT(MakeSnapshot(InBase("a"), base_, "src"), IsOk());
    for (const std::string &dir : OrdinaryDirectories()) {
      if (dir.empty() || dir == "s1" || dir == "s2") continue;
      ASSERT_THAT(Mkdir(Src(dir)), IsOk());
    }
    for (const std::string &file : OrdinaryFiles()) {
      ASSERT_THAT(WriteFile(Src(file), "data"), IsOk());
    }
    for (std::string_view subvolume : {"sv0", "sv1", "sv2", "sv3"}) {
      ASSERT_THAT(MakeSubvolume(Src(), subvolume), IsOk());
      ASSERT_THAT(WriteFile(Src(absl::StrCat(subvolume, "/inner")), "inner"),
                  IsOk());
    }
    for (std::string_view dir : {"snaps/1", "snaps/2"}) {
      ASSERT_THAT(MakeSnapshot(Src("sv0"), Src(dir), "snapshot"), IsOk());
    }

    ASSERT_THAT(CountInto(counters_file_), IsOk());
    ASSERT_OK_AND_ASSIGN(mount_,
                         StartDcfsMount({.source = Src(),
                                         .mountpoint = cached_,
                                         .cache_db = cache_dir + "/db"}));
    // Warm: every directory listed, every name stat'ed.
    ASSERT_THAT(ListAll(), IsOk());
    ASSERT_THAT(StatAll(OrdinaryFiles()), IsOk());
    ASSERT_THAT(StatAll(Subvolumes()), IsOk());
    ASSERT_THAT(StatAll(Placeholders()), IsOk());
  }

  void TearDown() override {
    if (mount_ != nullptr) EXPECT_THAT(mount_->Unmount(), IsOk());
    RemoveAll(base_);
  }

  std::string InBase(std::string_view rel) const {
    return absl::StrCat(base_, "/", rel);
  }
  std::string Src(std::string_view rel = "") const {
    return rel.empty() ? InBase("src") : InBase(absl::StrCat("src/", rel));
  }
  std::string Cached(std::string_view rel) const {
    return rel.empty() ? cached_ : absl::StrCat(cached_, "/", rel);
  }

  // Lists the directories dcfs lists, as a scanner does.
  absl::Status ListAll() const {
    for (const std::string &dir : OrdinaryDirectories()) {
      RETURN_IF_ERROR(ListDirectory(Cached(dir)).status());
    }
    return absl::OkStatus();
  }

  // Stats each of `paths` through the mount.
  absl::Status StatAll(const std::vector<std::string> &paths) const {
    for (const std::string &path : paths) {
      RETURN_IF_ERROR(
          BackingFstatat(DirFd::kCwd, Cached(path), AT_SYMLINK_NOFOLLOW)
              .status());
    }
    return absl::OkStatus();
  }

  // What `fn` costs once the kernel's caches are dropped and the daemon has
  // been sent every FORGET they made (it holds the lookup of the root
  // alone): the read requests of vdb that the cost cgroup (the test and the
  // daemon) issued, and what the daemon did.
  // `warmup` runs after the drop, before the count.
  absl::StatusOr<Measured> MeasureAfterDrop(
      absl::FunctionRef<absl::Status()> fn,
      absl::FunctionRef<absl::Status()> warmup = [] {
        return absl::OkStatus();
      }) const {
    RETURN_IF_ERROR(DropCachesQuiesced(Src()));
    ASSIGN_OR_RETURN(pid_t pid, mount_->Running());
    RETURN_IF_ERROR(RunCommand(
        {std::string(kTestutil), "waitcount", counters_file_,
         "lookup_nodes-0==root_lookups-0", "--", absl::StrCat(pid)}));
    RETURN_IF_ERROR(warmup());
    Measured measured;
    ASSIGN_OR_RETURN(uint64_t before, CostCgroupReadRequests("vdb"));
    ASSIGN_OR_RETURN(
        measured.daemon,
        CostsOf({.counters = counters_file_, .mount = cached_, .pid = pid},
                fn));
    ASSIGN_OR_RETURN(uint64_t after, CostCgroupReadRequests("vdb"));
    measured.reads = after - before;
    return measured;
  }

  absl::StatusOr<uint64_t> ReadsAfterDrop(
      absl::FunctionRef<absl::Status()> fn) const {
    ASSIGN_OR_RETURN(Measured measured, MeasureAfterDrop(fn));
    return measured.reads;
  }

  std::string base_;
  std::string cached_;
  std::string counters_file_;
  std::unique_ptr<DaemonMount> mount_;
};

// The control for every zero below: the counter sees a read of the backing
// filesystem. A stat of a file of SOURCE itself, with the caches dropped,
// reads its inode.
TEST_F(UnboundSubvolumeIdleTest, TheCounterSeesAReadOfTheDisk) {
  ASSERT_OK_AND_ASSIGN(uint64_t reads, ReadsAfterDrop([&]() -> absl::Status {
                         return BackingFstatat(DirFd::kCwd,
                                               Src("plain/p0/file-39"),
                                               AT_SYMLINK_NOFOLLOW)
                             .status();
                       }));
  EXPECT_GT(reads, 0u) << "the cost cgroup's counter did not see a read";
}

// What the measurement itself costs: nothing between the drop and the count.
TEST_F(UnboundSubvolumeIdleTest, DoingNothingReadsNothing) {
  ASSERT_OK_AND_ASSIGN(Measured m, MeasureAfterDrop([]() -> absl::Status {
                         return absl::OkStatus();
                       }));
  EXPECT_EQ(m.reads, 0u) << Describe(m);
}

// The baseline: ordinary files and directories, stat'ed through the mount,
// are answered from dcfs's cache.
TEST_F(UnboundSubvolumeIdleTest, StatingOrdinaryEntriesReadsNothing) {
  ASSERT_OK_AND_ASSIGN(Measured m, MeasureAfterDrop([&]() -> absl::Status {
                         RETURN_IF_ERROR(StatAll(OrdinaryFiles()));
                         return StatAll(OrdinaryDirectories());
                       }));
  EXPECT_EQ(m.reads, 0u) << Describe(m);
}

// A snapshot's placeholders are made without a read (S5c).
TEST_F(UnboundSubvolumeIdleTest, StatingAPlaceholderReadsNothing) {
  ASSERT_OK_AND_ASSIGN(Measured m, MeasureAfterDrop([&]() -> absl::Status {
                         return StatAll(Placeholders());
                       }));
  EXPECT_EQ(m.reads, 0u) << Describe(m);
}

// Each subvolume root, stat'ed after the warm-up's first stat and after the
// host forgot its inodes. Before F1549 the last FORGET dropped the pin, and
// this stat read the root's inode and its parent's (2 reads of a subvolume, 3
// of a snapshot below a directory): PinBoundary opens the parent by handle
// and the name below it, which makes btrfs load the root.
TEST_F(UnboundSubvolumeIdleTest, StatingAnEvictedSubvolumeRootReadsNothing) {
  std::vector<std::string> readers;
  for (const std::string &name : Subvolumes()) {
    ASSERT_OK_AND_ASSIGN(Measured m, MeasureAfterDrop([&]() -> absl::Status {
                           return StatAll({name});
                         }));
    if (m.reads != 0) readers.push_back(absl::StrCat(name, ": ", Describe(m)));
  }
  EXPECT_THAT(readers, IsEmpty());
}

// Listing every directory again, with the caches dropped, makes no backing
// call other than a pin's (the cost counters leave out kPinnedRootCall:
// F1554; Opendir's FreshAttr reads the backing only for attributes marked
// unknown). Its reads are ScanningEverythingReadsNothing's.
TEST_F(UnboundSubvolumeIdleTest, ListingCachedDirectoriesCallsNothing) {
  ASSERT_OK_AND_ASSIGN(Measured m, MeasureAfterDrop([&]() -> absl::Status {
                         return ListAll();
                       }));
  EXPECT_EQ(m.daemon.count(std::string(kBackingCalls)), 0u) << Describe(m);
}

// The whole scan, as a media scanner makes it: every directory listed, every
// name stat'ed, after the caches are dropped. The listings of the
// directories that hold stubs read nothing either: their READDIRPLUS
// entries reuse the pins.
TEST_F(UnboundSubvolumeIdleTest, ScanningEverythingReadsNothing) {
  ASSERT_OK_AND_ASSIGN(Measured m, MeasureAfterDrop([&]() -> absl::Status {
                         RETURN_IF_ERROR(ListAll());
                         RETURN_IF_ERROR(StatAll(OrdinaryFiles()));
                         RETURN_IF_ERROR(StatAll(Subvolumes()));
                         return StatAll(Placeholders());
                       }));
  EXPECT_EQ(m.reads, 0u) << Describe(m);
}

}  // namespace
}  // namespace dcfs
