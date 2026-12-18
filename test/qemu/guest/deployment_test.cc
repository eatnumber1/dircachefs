// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// russ's layouts under the clone of SOURCE
// (docs/plan/notes/clone-of-source-plan-2026-12-15.md, section 3,
// deployment_test). (b), the submount: dcfs over a directory of vdb with vdc,
// another file system, mounted below it, and the administrator's bind of
// vdc's mount over the same relative path in the dcfs mount; dcfs serves the
// directory vdc covers, read through its clone of SOURCE
// (CloneSource). (a), the subvolume: dcfs over the whole btrfs, and
// the bind of a subvolume over its stub in the dcfs mount. The bind serves
// what is below it uncached, at no FUSE request; the rest stays cached. Each
// case runs cold (a new database) and then warm (dcfs restarted over it).
#include <fcntl.h>
#include <linux/btrfs.h>
#include <linux/magic.h>
#include <sys/stat.h>
#include <sys/statfs.h>

#include <cerrno>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/ioctl_requests.h"  // IWYU pragma: keep
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/error_lines.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::Eq;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Key;
using ::testing::Not;
using ::testing::Pair;
using ::testing::StartsWith;

// The file system mounted below SOURCE.
constexpr std::string_view kSubmountDevice = "/dev/vdc";
constexpr std::string_view kSubmountType = "ext4";
// The name vdc is mounted at below SOURCE, and bound at in the dcfs mount.
constexpr std::string_view kSub = "sub";
// The file of the directory vdc covers, which only dcfs shows.
constexpr std::string_view kCoveredFile = "covered";
constexpr std::string_view kCoveredContents = "the covered directory's own";

// The subvolume of layout (a), below SOURCE and bound in the dcfs mount.
constexpr std::string_view kSubvolume = "subvol";
// A subvolume's nodeid is this plus its tree id (dcfs/subvolume.h).
constexpr uint64_t kSubvolumeNodeidBase = uint64_t{1} << 63;

// What is below SOURCE at `sub`, which the administrator binds.
enum class UnderSource {
  kSubmount,  // layout (b): vdc mounted over a directory
  kSubvolume  // layout (a): a btrfs subvolume
};

// One case's places: SOURCE, the dcfs mount and its database, and the
// counters file of the daemon running now.
struct Layout {
  UnderSource below = UnderSource::kSubmount;
  std::string src;     // SOURCE: a directory of vdb, or all of it for (a)
  std::string cached;  // the dcfs mount
  std::string db;
  std::string name;
  std::string sub;  // the name below SOURCE the bind is made at
  std::string counters;
  pid_t pid = 0;       // the daemon running now
  int generation = 0;  // daemons started so far

  std::string Below() const { return absl::StrCat(src, "/", sub); }
  std::string BindTarget() const { return absl::StrCat(cached, "/", sub); }
  // A file of vdc's or the subvolume's, which only the bind shows.
  std::string VdcFile() const { return absl::StrCat("vdc-", name); }
};

// Each case's own names: no two cases share a directory or a database.
absl::StatusOr<Layout> NewLayout(std::string_view name) {
  Layout l;
  l.name = std::string(name);
  l.sub = std::string(kSub);
  l.src = absl::StrCat(TestTmp(), "/", name);
  l.cached = absl::StrCat("/mnt/", name, ".cached");
  l.db = absl::StrCat("/tmp/", name, "-cache/db");
  RETURN_IF_ERROR(Mkdir(l.src));
  RETURN_IF_ERROR(Mkdir(l.cached));
  RETURN_IF_ERROR(MakeDirectory(absl::StrCat("/tmp/", name, "-cache")));
  RETURN_IF_ERROR(Mkdir(absl::StrCat(l.src, "/d")));
  RETURN_IF_ERROR(WriteFile(absl::StrCat(l.src, "/f"), "data"));
  RETURN_IF_ERROR(WriteFile(absl::StrCat(l.src, "/d/x"), "x"));
  RETURN_IF_ERROR(Mkdir(l.Below()));
  RETURN_IF_ERROR(
      WriteFile(absl::StrCat(l.Below(), "/", kCoveredFile), kCoveredContents));
  return l;
}

// Layout (a): SOURCE is the whole btrfs of vdb, holding files and the
// subvolume kSubvolume with a file of its own
// (fs/btrfs/ioctl.c:btrfs_ioctl_snap_create, create_subvol).
absl::StatusOr<Layout> NewSubvolumeLayout(std::string_view name) {
  Layout l;
  l.below = UnderSource::kSubvolume;
  l.name = std::string(name);
  l.sub = std::string(kSubvolume);
  l.src = TestTmp();
  l.cached = absl::StrCat("/mnt/", name, ".cached");
  l.db = absl::StrCat("/tmp/", name, "-cache/db");
  RETURN_IF_ERROR(Mkdir(l.cached));
  RETURN_IF_ERROR(MakeDirectory(absl::StrCat("/tmp/", name, "-cache")));
  RETURN_IF_ERROR(Mkdir(absl::StrCat(l.src, "/d")));
  RETURN_IF_ERROR(WriteFile(absl::StrCat(l.src, "/f"), "data"));
  RETURN_IF_ERROR(WriteFile(absl::StrCat(l.src, "/d/x"), "x"));
  btrfs_ioctl_vol_args args = {};
  kSubvolume.copy(args.name, sizeof(args.name) - 1);
  ASSIGN_OR_RETURN(FileDescriptor top,
                   BackingOpenat(DirFd::Cwd(), l.src, O_RDONLY | O_DIRECTORY));
  RETURN_IF_ERROR(BackingIoctl<BTRFS_IOC_SUBVOL_CREATE>(top, &args).status());
  RETURN_IF_ERROR(
      WriteFile(absl::StrCat(l.Below(), "/", l.VdcFile()), "in the subvolume"));
  return l;
}

// vdc mounted below SOURCE, with a file of its own written through the mount.
absl::Status MountSubmount(const Layout &l) {
  RETURN_IF_ERROR(BackingMount(std::string(kSubmountDevice).c_str(), l.Below(),
                               std::string(kSubmountType).c_str(), 0, nullptr));
  return WriteFile(absl::StrCat(l.Below(), "/", l.VdcFile()), "on vdc");
}

absl::StatusOr<std::unique_ptr<DcfsMount>> StartDaemon(Layout &l) {
  ++l.generation;
  // A counters file of its own for each daemon: a new daemon's counts start
  // at 0, and the last one's file is not mistaken for them.
  l.counters = absl::StrCat("/tmp/", l.name, "-counters-", l.generation);
  RETURN_IF_ERROR(CountInto(l.counters));
  // stderrthreshold=0: recovery's INFO line, which the checks of a clean
  // shutdown read, reaches the log.
  ASSIGN_OR_RETURN(std::unique_ptr<DcfsMount> mount,
                   DcfsMount::Start({.source = l.src,
                                     .mountpoint = l.cached,
                                     .cache_db = l.db,
                                     .flags = {"stderrthreshold=0"}}));
  ASSIGN_OR_RETURN(l.pid, mount->Running());
  return mount;
}

// The costs of `fn` (CostsOf) to the daemon running now.
absl::StatusOr<Costs> CostsOf(const Layout &l,
                              absl::FunctionRef<absl::Status()> fn) {
  return CostsOf(
      DaemonCounters{.counters = l.counters, .mount = l.cached, .pid = l.pid},
      fn);
}

absl::Status ExpectContents(std::string_view path, std::string_view want) {
  ASSIGN_OR_RETURN(std::string got, ReadFileToString(path));
  if (got != want) {
    return absl::DataLossError(
        absl::StrCat(path, " holds '", got, "', not '", want, "'"));
  }
  return absl::OkStatus();
}

absl::Status ExpectGone(std::string_view path) {
  absl::StatusOr<struct stat> st = BackingFstatat(DirFd::Cwd(), path);
  if (st.ok()) return absl::AlreadyExistsError(absl::StrCat(path, " exists"));
  if (StatusToErrno(st.status()) != ENOENT) return st.status();
  return absl::OkStatus();
}

absl::Status ExpectListed(std::string_view dir, std::string_view name) {
  ASSIGN_OR_RETURN(std::vector<std::string> names, ListDirectory(dir));
  if (!absl::c_linear_search(names, name)) {
    return absl::NotFoundError(absl::StrCat(name, " is not listed in ", dir,
                                            ": ", absl::StrJoin(names, " ")));
  }
  return absl::OkStatus();
}

// A create, a write, a mkdir and their removals, each made on one side of the
// bind and seen at once on the other: the bind in the dcfs mount and vdc's
// own mount below SOURCE.
absl::Status OperateUnderBind(const Layout &l) {
  std::string via_bind = l.BindTarget();
  std::string direct = l.Below();
  RETURN_IF_ERROR(WriteFile(absl::StrCat(via_bind, "/a"), "through the bind"));
  RETURN_IF_ERROR(
      ExpectContents(absl::StrCat(direct, "/a"), "through the bind"));
  RETURN_IF_ERROR(WriteFile(absl::StrCat(direct, "/b"), "through vdc"));
  RETURN_IF_ERROR(ExpectContents(absl::StrCat(via_bind, "/b"), "through vdc"));
  RETURN_IF_ERROR(Mkdir(absl::StrCat(via_bind, "/dir")));
  RETURN_IF_ERROR(ExpectListed(direct, "dir"));
  RETURN_IF_ERROR(ExpectListed(via_bind, "b"));
  RETURN_IF_ERROR(syscalls::unlink(absl::StrCat(via_bind, "/a")));
  RETURN_IF_ERROR(ExpectGone(absl::StrCat(direct, "/a")));
  RETURN_IF_ERROR(syscalls::unlink(absl::StrCat(direct, "/b")));
  RETURN_IF_ERROR(ExpectGone(absl::StrCat(via_bind, "/b")));
  RETURN_IF_ERROR(syscalls::rmdir(absl::StrCat(via_bind, "/dir")));
  return ExpectGone(absl::StrCat(direct, "/dir"));
}

// Visits every directory below `root` on its own file system (find -xdev).
absl::Status Walk(const std::string &root) {
  ASSIGN_OR_RETURN(struct stat top, BackingFstatat(DirFd::Cwd(), root));
  std::vector<std::string> to_visit = {root};
  while (!to_visit.empty()) {
    std::string dir = std::move(to_visit.back());
    to_visit.pop_back();
    ASSIGN_OR_RETURN(std::vector<std::string> names, ListDirectory(dir));
    for (const std::string &name : names) {
      std::string child = absl::StrCat(dir, "/", name);
      ASSIGN_OR_RETURN(struct stat st, BackingFstatat(DirFd::Cwd(), child,
                                                      AT_SYMLINK_NOFOLLOW));
      if (S_ISDIR(st.st_mode) && st.st_dev == top.st_dev) {
        to_visit.push_back(std::move(child));
      }
    }
  }
  return absl::OkStatus();
}

// dcfs serves `sub` as the directory vdc covers: its own file, none of vdc's,
// which vdc's mount below SOURCE does show. A subvolume is listed and stat'ed
// as its stub, a directory of nodeid 2^63 + its tree id; nothing inside it is
// asked for, so no refusal is logged. The stub's first reply of the run (a
// READDIRPLUS entry) pins its root, at a cost the counter sees
// (ExpectStubLive's control).
void ExpectCoveredServed(const Layout &l) {
  if (l.below == UnderSource::kSubvolume) {
    ASSERT_OK_AND_ASSIGN(
        Costs first, CostsOf(l, [&] { return ExpectListed(l.cached, l.sub); }));
    EXPECT_THAT(first, Contains(Key(kBackingCalls)))
        << "the stub's first reply of the run opened nothing: the counter "
           "is blind";
    ASSERT_OK_AND_ASSIGN(struct stat stub,
                         BackingFstatat(DirFd::Cwd(), l.BindTarget()));
    EXPECT_TRUE(S_ISDIR(stub.st_mode));
    ASSERT_OK_AND_ASSIGN(FileDescriptor root,
                         BackingOpenat(DirFd::Cwd(), l.Below(), O_RDONLY));
    btrfs_ioctl_get_subvol_info_args info = {};
    ASSERT_THAT(BackingIoctl<BTRFS_IOC_GET_SUBVOL_INFO>(root, &info), IsOk());
    EXPECT_EQ(stub.st_ino, kSubvolumeNodeidBase + info.treeid);
    return;
  }
  ASSERT_THAT(ExpectListed(l.Below(), l.VdcFile()), IsOk())
      << "vdc is not mounted below SOURCE";
  EXPECT_THAT(ListDirectory(l.BindTarget()),
              IsOkAndHolds(ElementsAre(kCoveredFile)));
  EXPECT_THAT(ExpectContents(absl::StrCat(l.BindTarget(), "/", kCoveredFile),
                             kCoveredContents),
              IsOk());
}

// Layout (a): the writes under the bind changed the subvolume root's times,
// and never reached dcfs. A stat of the stub, through `stub`, a descriptor
// taken before the bind covered it, shows them: one GETATTR, which dcfs
// answers from its pin of the root, with no backing call
// (formal/subvol_pins.tla, AttrsLive).
void ExpectStubLive(const Layout &l, const FileDescriptor &stub) {
  ASSERT_OK_AND_ASSIGN(struct stat root,
                       BackingFstatat(DirFd::Cwd(), l.Below()));
  ASSERT_OK_AND_ASSIGN(Costs made,
                       CostsOf(l, [&] { return BackingFstat(stub).status(); }));
  EXPECT_THAT(made, ElementsAre(Pair("request.GETATTR", 1)));
  // Again, for what it answers (one more GETATTR, not measured).
  ASSERT_OK_AND_ASSIGN(struct stat served, BackingFstat(stub));
  EXPECT_EQ(served.st_size, root.st_size);
  EXPECT_EQ(served.st_mtim.tv_sec, root.st_mtim.tv_sec);
  EXPECT_EQ(served.st_mtim.tv_nsec, root.st_mtim.tv_nsec);
  EXPECT_EQ(served.st_ctim.tv_sec, root.st_ctim.tv_sec);
  EXPECT_EQ(served.st_ctim.tv_nsec, root.st_ctim.tv_nsec);
}

// The rest of the dcfs mount is served from the cache: after the kernel's
// caches are dropped, a walk of it reaches dcfs and makes no call on the
// backing filesystem. The control: the first walk of a new database makes
// some (so the counter sees them).
void ExpectRestStaysCached(const Layout &l) {
  ASSERT_OK_AND_ASSIGN(Costs first, CostsOf(l, [&] { return Walk(l.cached); }));
  if (l.generation == 1) {
    EXPECT_THAT(first, Contains(Key(kBackingCalls)))
        << "a walk of a new database made no backing call: the counter is "
           "blind";
  }
  ASSERT_THAT(DropCaches(l.src), IsOk());
  ASSERT_OK_AND_ASSIGN(Costs warm, CostsOf(l, [&] { return Walk(l.cached); }));
  EXPECT_THAT(warm, Contains(Key(StartsWith("request."))))
      << "the walk after the drop did not reach dcfs";
  EXPECT_THAT(warm, Not(Contains(Key(kBackingCalls))))
      << "the second walk of the dcfs mount called the backing";
}

// How vdc comes to be below SOURCE in a pass.
enum class Submount {
  kAlreadyMounted,        // mounted before dcfs started
  kMountedOverCachedName  // mounted after start, `sub` listed through dcfs
};

// One run of dcfs over SOURCE with the bind made over `sub`, then the orderly
// end: the bind unmounted, then dcfs, whose daemon exits with status 0; vdc
// too, if the pass mounted it.
void RunPass(Layout &l, Submount submount) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DcfsMount> mount, StartDaemon(l));
  if (l.generation > 1) {
    ASSERT_OK_AND_ASSIGN(std::string log, mount->Log());
    EXPECT_THAT(log, HasSubstr("recovery: the last run ended cleanly"));
  }
  if (submount == Submount::kMountedOverCachedName) {
    ASSERT_THAT(ListDirectory(l.BindTarget()),
                IsOkAndHolds(ElementsAre(kCoveredFile)));
    ASSERT_THAT(MountSubmount(l), IsOk());
  }
  ASSERT_NO_FATAL_FAILURE(ExpectCoveredServed(l));
  // (a): a descriptor on the stub, which the bind is about to cover.
  std::optional<FileDescriptor> stub;
  if (l.below == UnderSource::kSubvolume) {
    ASSERT_OK_AND_ASSIGN(stub, BackingOpenat(DirFd::Cwd(), l.BindTarget(),
                                             O_PATH | O_DIRECTORY));
  }

  // The bind. Its path walk costs no request: ExpectCoveredServed looked
  // `sub` up, and the kernel keeps that entry for dcfs's entry timeout
  // (DirCacheFS::Options::entry_timeout, an hour).
  absl::StatusOr<Costs> made = CostsOf(l, [&] {
    return BackingMount(l.Below().c_str(), l.BindTarget(), nullptr, MS_BIND,
                        nullptr);
  });
  ASSERT_THAT(made, IsOk()) << "the bind of " << l.Below();
  EXPECT_THAT(*made, IsEmpty());
  ASSERT_THAT(ExpectListed(l.BindTarget(), l.VdcFile()), IsOk())
      << "the bind does not show vdc";

  // Operations under the bind reach vdc at once and cost no request.
  made = CostsOf(l, [&] { return OperateUnderBind(l); });
  ASSERT_THAT(made, IsOk());
  EXPECT_THAT(*made, IsEmpty()) << "operations under the bind reached dcfs";
  if (stub.has_value()) ASSERT_NO_FATAL_FAILURE(ExpectStubLive(l, *stub));

  ASSERT_NO_FATAL_FAILURE(ExpectRestStaysCached(l));

  // An umount of dcfs under the bind: EBUSY, and both keep working.
  EXPECT_THAT(StatusToErrno(BackingUmount2(l.cached, 0)), Eq(EBUSY));
  EXPECT_THAT(ExpectContents(absl::StrCat(l.cached, "/f"), "data"), IsOk());
  EXPECT_THAT(OperateUnderBind(l), IsOk());
  EXPECT_THAT(mount->Alive(), IsOk());

  // busybox's umount has no -R: the bind first, then dcfs, as -R orders it.
  ASSERT_THAT(BackingUmount2(l.BindTarget(), 0), IsOk());
  stub.reset();  // a descriptor on the dcfs mount would keep it busy
  ASSERT_THAT(mount->Unmount(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string log, mount->Log());
  // The refusal to cache the subvolume is not an error and is not shown at
  // the default level (README: dcfs.v=1 shows it); nothing asked of its stub
  // is an error either.
  EXPECT_THAT(ErrorLines(log), IsEmpty());
  EXPECT_THAT(
      log, Not(HasSubstr(absl::StrCat("boundary ", l.sub, " under inode "))));
  if (submount == Submount::kMountedOverCachedName) {
    ASSERT_THAT(BackingUmount2(l.Below(), 0), IsOk());
  }
}

// The next start finds the last run's clean shutdown.
void ExpectCleanStart(Layout &l) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DcfsMount> mount, StartDaemon(l));
  ASSERT_OK_AND_ASSIGN(std::string log, mount->Log());
  EXPECT_THAT(log, HasSubstr("recovery: the last run ended cleanly"));
  ASSERT_THAT(mount->Unmount(), IsOk());
}

// vdc is mounted below SOURCE before dcfs starts, and stays mounted across the
// restart: dcfs starts both times (no refusal) and serves the covered `sub`.
TEST(DeploymentSubmountTest, MountedBeforeStartColdThenWarm) {
  ASSERT_OK_AND_ASSIGN(Layout l, NewLayout("before"));
  ASSERT_THAT(MountSubmount(l), IsOk());
  ASSERT_NO_FATAL_FAILURE(RunPass(l, Submount::kAlreadyMounted));
  ASSERT_NO_FATAL_FAILURE(RunPass(l, Submount::kAlreadyMounted));
  ASSERT_NO_FATAL_FAILURE(ExpectCleanStart(l));
  EXPECT_THAT(BackingUmount2(l.Below(), 0), IsOk());
}

// vdc is mounted after dcfs listed `sub`, from a cold cache and then a warm
// one: dcfs keeps serving the covered directory it listed. (A name never
// looked up before the mount is readonly.sh's covered-listed.)
TEST(DeploymentSubmountTest, MountedAfterStartOverACachedNameColdThenWarm) {
  ASSERT_OK_AND_ASSIGN(Layout l, NewLayout("after"));
  ASSERT_NO_FATAL_FAILURE(RunPass(l, Submount::kMountedOverCachedName));
  ASSERT_NO_FATAL_FAILURE(RunPass(l, Submount::kMountedOverCachedName));
  ASSERT_NO_FATAL_FAILURE(ExpectCleanStart(l));
}

// Layout (a): dcfs over the whole btrfs, and the subvolume bound over its stub
// in the dcfs mount, cold then warm. btrfs only.
TEST(DeploymentSubvolumeTest, ColdThenWarm) {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor disk,
      BackingOpenat(DirFd::Cwd(), TestTmp(), O_PATH | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(struct statfs fs, BackingFstatfs(disk));
  if (std::cmp_not_equal(fs.f_type, BTRFS_SUPER_MAGIC)) {
    GTEST_SKIP() << "vdb is not btrfs";
  }
  ASSERT_OK_AND_ASSIGN(Layout l, NewSubvolumeLayout("whole"));
  // A subvolume is below SOURCE before dcfs starts, as an already mounted vdc.
  ASSERT_NO_FATAL_FAILURE(RunPass(l, Submount::kAlreadyMounted));
  ASSERT_NO_FATAL_FAILURE(RunPass(l, Submount::kAlreadyMounted));
  ASSERT_NO_FATAL_FAILURE(ExpectCleanStart(l));
}

}  // namespace
}  // namespace dcfs
