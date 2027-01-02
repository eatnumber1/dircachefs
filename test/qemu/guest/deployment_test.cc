// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// russ's layouts under the clone of SOURCE
// (docs/plan/notes/clone-of-source-plan-2026-12-15.md, section 3,
// deployment_test). (b): vdc mounted below a directory of vdb, and vdc's
// mount bound over the same path in the dcfs mount, whose clone of SOURCE
// shows the directory vdc covers. (a): dcfs over all of vdb's btrfs, and a
// subvolume bound over its stub. (c): the raw `.snapraid` directory bound
// over its name, where SnapRAID changes snapshots natively. A bind serves
// what is below it uncached, at no FUSE request; the rest stays cached.
// Each case runs cold, then warm (dcfs restarted).
#include <dirent.h>
#include <fcntl.h>
#include <linux/btrfs.h>
#include <linux/btrfs_tree.h>
#include <linux/magic.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/types.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <span>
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
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/ioctl_named_requests.h"  // IWYU pragma: keep
#include "dcfs/dcfs_ioctl.h"
#include "dcfs/dcfs_ioctl_request.h"  // IWYU pragma: keep
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/deployment_checks.h"
#include "test/qemu/guest/error_lines.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/kernel_release.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::Eq;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::IsSupersetOf;
using ::testing::Key;
using ::testing::Not;
using ::testing::Pair;
using ::testing::StartsWith;
using ::testing::UnorderedElementsAre;
using ::testing::UnorderedElementsAreArray;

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

// Layout (c): the ordinary directory of SOURCE where SnapRAID 15.3 keeps its
// snapshots of SOURCE's subvolume, bound in the dcfs mount; and the subvolume
// SnapRAID is told to ignore, bound too, as on russ's disks (2026-12-18).
constexpr std::string_view kSnapshotDirectory = ".snapraid";
constexpr std::string_view kIgnoredSubvolume = "snapraid-ignore";

// What is below SOURCE at `sub`, which the administrator binds.
enum class UnderSource {
  kSubmount,   // layout (b): vdc mounted over a directory
  kSubvolume,  // layout (a): a btrfs subvolume
  kDirectory   // layout (c): an ordinary directory of SOURCE's own filesystem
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
  // Layout (c): whether SOURCE is a subvolume whose snapshots SnapRAID makes
  // in kSnapshotDirectory, with kIgnoredSubvolume a subvolume (btrfs only),
  // or a plain directory where a sync makes plain directories (any
  // filesystem).
  bool snapshots = false;
  // Flags every start of the daemon passes (mountpoints=).
  std::vector<std::string> flags;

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

// A read-only snapshot `name` in `dir` of the subvolume at `source`, as
// SnapRAID 15.3 makes one (`btrfs subvolume snapshot -r`;
// fs/btrfs/ioctl.c:btrfs_ioctl_snap_create_v2, BTRFS_SUBVOL_RDONLY).
absl::Status MakeReadOnlySnapshot(std::string_view source, std::string_view dir,
                                  std::string_view name) {
  btrfs_ioctl_vol_args_v2 args = {};
  args.flags = BTRFS_SUBVOL_RDONLY;
  SetName(args, name);
  ASSIGN_OR_RETURN(FileDescriptor from,
                   BackingOpenat(DirFd::Cwd(), source, O_RDONLY | O_DIRECTORY));
  ASSIGN_OR_RETURN(FileDescriptor at,
                   BackingOpenat(DirFd::Cwd(), dir, O_RDONLY | O_DIRECTORY));
  return BackingIoctl<BTRFS_IOC_SNAP_CREATE_V2>(at,
                                                {.args = args, .named = from})
      .status();
}

// Layout (a): SOURCE is the whole btrfs of vdb, holding files and the
// subvolume kSubvolume with a file of its own.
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
  RETURN_IF_ERROR(MakeSubvolume(l.src, kSubvolume));
  RETURN_IF_ERROR(
      WriteFile(absl::StrCat(l.Below(), "/", l.VdcFile()), "in the subvolume"));
  return l;
}

// Layout (c): SOURCE holds files and kIgnoredSubvolume with a file of its
// own. With `snapshots`, SOURCE and kIgnoredSubvolume are subvolumes of
// vdb's btrfs (SOURCE one of its own per test, where russ's disks have the
// top level; dcfs serves either as the root of a subvolume); otherwise
// plain directories. kSnapshotDirectory is not there yet: SnapRAID's first
// sync makes it, so each test makes it in its own order.
absl::StatusOr<Layout> NewDirectoryLayout(std::string_view name,
                                          bool snapshots) {
  Layout l;
  l.below = UnderSource::kDirectory;
  l.snapshots = snapshots;
  l.name = std::string(name);
  l.sub = std::string(kSnapshotDirectory);
  l.src = absl::StrCat(TestTmp(), "/", name);
  l.cached = absl::StrCat("/mnt/", name, ".cached");
  l.db = absl::StrCat("/tmp/", name, "-cache/db");
  RETURN_IF_ERROR(Mkdir(l.cached));
  RETURN_IF_ERROR(MakeDirectory(absl::StrCat("/tmp/", name, "-cache")));
  RETURN_IF_ERROR(snapshots ? MakeSubvolume(TestTmp(), name) : Mkdir(l.src));
  RETURN_IF_ERROR(Mkdir(absl::StrCat(l.src, "/d")));
  RETURN_IF_ERROR(WriteFile(absl::StrCat(l.src, "/f"), "data"));
  RETURN_IF_ERROR(WriteFile(absl::StrCat(l.src, "/d/x"), "x"));
  std::string ignored = absl::StrCat(l.src, "/", kIgnoredSubvolume);
  RETURN_IF_ERROR(snapshots ? MakeSubvolume(l.src, kIgnoredSubvolume)
                            : Mkdir(ignored));
  RETURN_IF_ERROR(WriteFile(absl::StrCat(ignored, "/ignored"), "ignored"));
  return l;
}

// Deletes a `snapshots` layout's subvolumes: the snapshots in
// kSnapshotDirectory and kIgnoredSubvolume, then SOURCE.
// DeploymentSubvolumeTest serves all of vdb, and dcfs refuses a listing
// inside a subvolume's stub (dcfs(8) "What a btrfs subvolume below SOURCE
// does"), which its walk of the dcfs mount would make.
absl::Status DeleteDirectoryLayout(const Layout &l) {
  ASSIGN_OR_RETURN(std::vector<std::string> names, ListDirectory(l.Below()));
  for (const std::string &name : names) {
    ASSIGN_OR_RETURN(
        struct stat st,
        BackingFstatat(DirFd::Cwd(), absl::StrCat(l.Below(), "/", name),
                       AT_SYMLINK_NOFOLLOW));
    if (st.st_ino == BTRFS_FIRST_FREE_OBJECTID) {
      RETURN_IF_ERROR(DeleteSubvolume(l.Below(), name));
    }
  }
  RETURN_IF_ERROR(DeleteSubvolume(l.src, kIgnoredSubvolume));
  return DeleteSubvolume(TestTmp(), l.name);
}

// vdc mounted below SOURCE, with a file of its own written through the mount.
absl::Status MountSubmount(const Layout &l) {
  RETURN_IF_ERROR(BackingMount(std::string(kSubmountDevice).c_str(), l.Below(),
                               std::string(kSubmountType).c_str(), 0, nullptr));
  return WriteFile(absl::StrCat(l.Below(), "/", l.VdcFile()), "on vdc");
}

// `flags` go to the daemon besides the layout's and stderrthreshold=0.
absl::StatusOr<std::unique_ptr<DaemonMount>> StartDaemon(
    Layout &l, std::vector<std::string> flags = {}) {
  flags.insert(flags.end(), l.flags.begin(), l.flags.end());
  ++l.generation;
  // A counters file of its own for each daemon: a new daemon's counts start
  // at 0, and the last one's file is not mistaken for them.
  l.counters = absl::StrCat("/tmp/", l.name, "-counters-", l.generation);
  RETURN_IF_ERROR(CountInto(l.counters));
  // stderrthreshold=0: recovery's INFO line, which the checks of a clean
  // shutdown read, reaches the log.
  flags.emplace_back("stderrthreshold=0");
  ASSIGN_OR_RETURN(std::unique_ptr<DaemonMount> mount,
                   StartDcfsMount({.source = l.src,
                                   .mountpoint = l.cached,
                                   .cache_db = l.db,
                                   .flags = std::move(flags)}));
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
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount, StartDaemon(l));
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
  // `sub` up, and the kernel keeps that entry, which never expires
  // (dcfs/dir_cache_fs_internal.h:kKernelCacheTimeout).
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
  // the default level (dcfs(8): v=1 shows it); nothing asked of its stub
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
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount, StartDaemon(l));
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
// one: dcfs keeps serving the covered directory it listed.
TEST(DeploymentSubmountTest, MountedAfterStartOverACachedNameColdThenWarm) {
  ASSERT_OK_AND_ASSIGN(Layout l, NewLayout("after"));
  ASSERT_NO_FATAL_FAILURE(RunPass(l, Submount::kMountedOverCachedName));
  ASSERT_NO_FATAL_FAILURE(RunPass(l, Submount::kMountedOverCachedName));
  ASSERT_NO_FATAL_FAILURE(ExpectCleanStart(l));
}

// vdc is mounted after the start over a name that dcfs was never asked for: the
// covered directory is served and written, because dcfs reads SOURCE through a
// clone of its mount without the mounts below it.
TEST(DeploymentSubmountTest, MountedAfterStartOverANameNeverLookedUp) {
  ASSERT_OK_AND_ASSIGN(Layout l, NewLayout("unseen"));
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount, StartDaemon(l));
  ASSERT_THAT(MountSubmount(l), IsOk());
  ASSERT_NO_FATAL_FAILURE(ExpectCoveredServed(l));
  EXPECT_THAT(WriteFile(absl::StrCat(l.BindTarget(), "/new"), "new"), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string log, mount->Log());
  EXPECT_THAT(ErrorLines(log), IsEmpty());

  // The new file is in the directory that vdc covered.
  ASSERT_THAT(BackingUmount2(l.Below(), 0), IsOk());
  EXPECT_THAT(ListDirectory(l.Below()),
              IsOkAndHolds(ElementsAre(kCoveredFile, "new")));
  EXPECT_THAT(mount->Unmount(), IsOk());
}

absl::StatusOr<int64_t> VdbMagic() {
  ASSIGN_OR_RETURN(FileDescriptor disk, BackingOpenat(DirFd::Cwd(), TestTmp(),
                                                      O_PATH | O_DIRECTORY));
  ASSIGN_OR_RETURN(struct statfs fs, BackingFstatfs(disk));
  return static_cast<int64_t>(fs.f_type);
}

absl::StatusOr<bool> VdbIsBtrfs() {
  ASSIGN_OR_RETURN(int64_t magic, VdbMagic());
  return std::cmp_equal(magic, BTRFS_SUPER_MAGIC);
}

// Layout (a): dcfs over the whole btrfs, and the subvolume bound over its stub
// in the dcfs mount, cold then warm. btrfs only.
TEST(DeploymentSubvolumeTest, ColdThenWarm) {
  ASSERT_OK_AND_ASSIGN(bool btrfs, VdbIsBtrfs());
  if (!btrfs) GTEST_SKIP() << "vdb is not btrfs";
  ASSERT_OK_AND_ASSIGN(Layout l, NewSubvolumeLayout("whole"));
  // A subvolume is below SOURCE before dcfs starts, as an already mounted vdc.
  ASSERT_NO_FATAL_FAILURE(RunPass(l, Submount::kAlreadyMounted));
  ASSERT_NO_FATAL_FAILURE(RunPass(l, Submount::kAlreadyMounted));
  ASSERT_NO_FATAL_FAILURE(ExpectCleanStart(l));
}

// Layout (c): the raw path of an ordinary directory bound over its name in
// the dcfs mount (dcfs(8) "Binding a raw directory over its name").

absl::StatusOr<bool> Exists(std::string_view path) {
  absl::StatusOr<struct stat> st =
      BackingFstatat(DirFd::Cwd(), path, AT_SYMLINK_NOFOLLOW);
  if (st.ok()) return true;
  if (StatusToErrno(st.status()) == ENOENT) return false;
  return st.status();
}

// One SnapRAID 15.3 sync's rotation in kSnapshotDirectory, made natively on
// the raw path: `scan` made (a read-only snapshot of SOURCE, or a plain
// directory with a file) and a file read from it; `stable` renamed to
// `stable.retiring`, `pending` to `stable`, `scan` to `pending`;
// `stable.retiring` deleted.
absl::Status SyncNatively(const Layout &l) {
  std::string raw = l.Below();
  auto in = [&](std::string_view name) { return absl::StrCat(raw, "/", name); };
  if (l.snapshots) {
    RETURN_IF_ERROR(MakeReadOnlySnapshot(l.src, raw, "scan"));
  } else {
    RETURN_IF_ERROR(Mkdir(in("scan")));
    RETURN_IF_ERROR(WriteFile(in("scan/f"), "data"));
  }
  RETURN_IF_ERROR(ExpectContents(in("scan/f"), "data"));
  ASSIGN_OR_RETURN(bool retiring, Exists(in("stable")));
  if (retiring) {
    RETURN_IF_ERROR(syscalls::rename(in("stable"), in("stable.retiring")));
  }
  ASSIGN_OR_RETURN(bool pending, Exists(in("pending")));
  if (pending) RETURN_IF_ERROR(syscalls::rename(in("pending"), in("stable")));
  RETURN_IF_ERROR(syscalls::rename(in("scan"), in("pending")));
  if (!retiring) return absl::OkStatus();
  if (l.snapshots) return DeleteSubvolume(raw, "stable.retiring");
  RETURN_IF_ERROR(syscalls::unlink(in("stable.retiring/f")));
  return syscalls::rmdir(in("stable.retiring"));
}

// From an empty kSnapshotDirectory, the third sync is the first that deletes:
// with three, each of the rotation's creates, renames and deletes happens.
constexpr int kSyncsPerChange = 3;

absl::Status ChangeNatively(const Layout &l) {
  for (int sync = 0; sync < kSyncsPerChange; ++sync) {
    RETURN_IF_ERROR(SyncNatively(l));
  }
  return absl::OkStatus();
}

// What a path shows of kSnapshotDirectory: its names, its own attributes and
// those of `stable`, and a file of `stable`.
struct SnapshotDirectoryView {
  std::vector<std::string> names;
  struct stat dir = {};
  struct stat stable = {};
  std::string stable_file;
};

absl::StatusOr<SnapshotDirectoryView> ViewOf(std::string_view dir) {
  SnapshotDirectoryView view;
  ASSIGN_OR_RETURN(view.names, ListDirectory(dir));
  ASSIGN_OR_RETURN(view.dir, BackingFstatat(DirFd::Cwd(), dir));
  ASSIGN_OR_RETURN(view.stable,
                   BackingFstatat(DirFd::Cwd(), absl::StrCat(dir, "/stable")));
  ASSIGN_OR_RETURN(view.stable_file,
                   ReadFileToString(absl::StrCat(dir, "/stable/f")));
  return view;
}

// The attributes an object served by dcfs shares with the backing object:
// all but the device and inode number, and the access time (reads change
// it).
void ExpectSameAttrs(const struct stat &served, const struct stat &raw,
                     std::string_view what) {
  SCOPED_TRACE(what);
  EXPECT_EQ(served.st_mode, raw.st_mode);
  EXPECT_EQ(served.st_nlink, raw.st_nlink);
  EXPECT_EQ(served.st_uid, raw.st_uid);
  EXPECT_EQ(served.st_gid, raw.st_gid);
  EXPECT_EQ(served.st_size, raw.st_size);
  EXPECT_EQ(served.st_mtim.tv_sec, raw.st_mtim.tv_sec);
  EXPECT_EQ(served.st_mtim.tv_nsec, raw.st_mtim.tv_nsec);
  EXPECT_EQ(served.st_ctim.tv_sec, raw.st_ctim.tv_sec);
  EXPECT_EQ(served.st_ctim.tv_nsec, raw.st_ctim.tv_nsec);
}

// The dcfs path shows kSnapshotDirectory as the raw path does, after the
// native syncs: through the bind it is the raw directory itself, and
// `stable` the raw one too, a snapshot's root (inode 256 on a device of its
// own: kernel_facts_btrfs_subvol_test:
// ASubvolumeRootIsInode256OnADeviceOfItsOwn), not dcfs's stub of one. The
// ignored name shows its file through its own bind. All read at no request
// to dcfs.
void ExpectNativeThroughTheBinds(const Layout &l) {
  ASSERT_OK_AND_ASSIGN(
      Costs made, CostsOf(l, [&]() -> absl::Status {
        RETURN_IF_ERROR(ViewOf(l.BindTarget()).status());
        return ExpectContents(
            absl::StrCat(l.cached, "/", kIgnoredSubvolume, "/ignored"),
            "ignored");
      }));
  EXPECT_THAT(made, IsEmpty()) << "reads below the binds reached dcfs";
  // Read again for what it shows, which the costs above did not keep.
  ASSERT_OK_AND_ASSIGN(SnapshotDirectoryView served, ViewOf(l.BindTarget()));
  ASSERT_OK_AND_ASSIGN(SnapshotDirectoryView raw, ViewOf(l.Below()));
  EXPECT_THAT(served.names, UnorderedElementsAre("pending", "stable"));
  EXPECT_THAT(served.names, UnorderedElementsAreArray(raw.names));
  EXPECT_EQ(served.dir.st_dev, raw.dir.st_dev);
  EXPECT_EQ(served.dir.st_ino, raw.dir.st_ino);
  ExpectSameAttrs(served.dir, raw.dir, kSnapshotDirectory);
  EXPECT_EQ(served.stable.st_dev, raw.stable.st_dev);
  EXPECT_EQ(served.stable.st_ino, raw.stable.st_ino);
  if (l.snapshots) {
    EXPECT_EQ(served.stable.st_ino, BTRFS_FIRST_FREE_OBJECTID);
    EXPECT_NE(served.stable.st_dev, served.dir.st_dev);
  }
  EXPECT_EQ(served.stable_file, "data");
}

// Nothing else dcfs serves changed: SOURCE's root, a file and a directory
// with a file in it show what the raw path does.
void ExpectRestAsRaw(const Layout &l) {
  for (std::string_view rel : {"", "/f", "/d", "/d/x"}) {
    ASSERT_OK_AND_ASSIGN(
        struct stat served,
        BackingFstatat(DirFd::Cwd(), absl::StrCat(l.cached, rel),
                       AT_SYMLINK_NOFOLLOW));
    ASSERT_OK_AND_ASSIGN(struct stat raw,
                         BackingFstatat(DirFd::Cwd(), absl::StrCat(l.src, rel),
                                        AT_SYMLINK_NOFOLLOW));
    ExpectSameAttrs(served, raw, rel.empty() ? "SOURCE" : rel);
  }
  EXPECT_THAT(ExpectContents(absl::StrCat(l.cached, "/f"), "data"), IsOk());
  EXPECT_THAT(ExpectContents(absl::StrCat(l.cached, "/d/x"), "x"), IsOk());
}

// The two fstab binds of russ's disks: the raw kSnapshotDirectory and the
// raw kIgnoredSubvolume, each over its name in the dcfs mount.
absl::Status Bind(const Layout &l) {
  RETURN_IF_ERROR(BackingMount(l.Below().c_str(), l.BindTarget(), nullptr,
                               MS_BIND, nullptr));
  std::string ignored = absl::StrCat("/", kIgnoredSubvolume);
  return BackingMount(absl::StrCat(l.src, ignored).c_str(),
                      absl::StrCat(l.cached, ignored), nullptr, MS_BIND,
                      nullptr);
}

absl::Status Unbind(const Layout &l) {
  RETURN_IF_ERROR(BackingUmount2(l.BindTarget(), 0));
  return BackingUmount2(absl::StrCat(l.cached, "/", kIgnoredSubvolume), 0);
}

// How kSnapshotDirectory came to be, which SnapRAID's first sync would make
// natively.
enum class SnapshotDirectoryMade {
  // By the test on the raw path, before dcfs's first start (a new cache).
  kNativelyBeforeTheFirstStart,
  // Through the dcfs mount, in the first pass, before the binds.
  kThroughDcfs,
};

// The binds made, SnapRAID's syncs on the raw path reaching no request, the
// dcfs path showing them, the rest served from the cache as the raw path
// shows it.
void BindAndSync(const Layout &l) {
  ASSERT_THAT(Bind(l), IsOk());
  ASSERT_OK_AND_ASSIGN(Costs made,
                       CostsOf(l, [&] { return ChangeNatively(l); }));
  // Not the kernel's FORGETs: they come when they come (WithoutForgets).
  EXPECT_THAT(WithoutForgets(made), IsEmpty())
      << "SnapRAID's syncs reached dcfs";
  ASSERT_NO_FATAL_FAILURE(ExpectNativeThroughTheBinds(l));
  // The walk first: its control needs `d` not yet listed in a cold pass.
  ASSERT_NO_FATAL_FAILURE(ExpectRestStaysCached(l));
  ASSERT_NO_FATAL_FAILURE(ExpectRestAsRaw(l));
}

// One run of dcfs over layout (c) with the binds in place, as fstab orders
// them: the dcfs mount, then the binds (BindAndSync); then the orderly end,
// the binds first, with nothing in the log taken for an out-of-band change.
void RunDirectoryPass(Layout &l, SnapshotDirectoryMade made_by) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount, StartDaemon(l));
  if (l.generation > 1) {
    ASSERT_OK_AND_ASSIGN(std::string log, mount->Log());
    EXPECT_THAT(log, HasSubstr("recovery: the last run ended cleanly"));
  }
  if (made_by == SnapshotDirectoryMade::kThroughDcfs && l.generation == 1) {
    ASSERT_THAT(Mkdir(l.BindTarget()), IsOk());
  }
  ASSERT_NO_FATAL_FAILURE(BindAndSync(l));
  ASSERT_THAT(Unbind(l), IsOk());
  ASSERT_THAT(mount->Unmount(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string log, mount->Log());
  ExpectNoOutOfBandChange(log);
}

// kSnapshotDirectory made through dcfs, then bound: cold, then warm. Then
// the binds are missing at a start (a `nofail` bind line that failed, or a
// bind unit stopped): dcfs serves the empty directory it made and cached,
// silently, though SnapRAID filled it since, and a snapshot's name is not
// found; the ignored subvolume is dcfs's stub, which refuses a listing. The
// binds made again over the same daemon: SnapRAID's syncs and dcfs are as in
// a pass. A wiped cache lists what is there. Pinned limitations: dcfs(8)
// "Binding a raw directory over its name".
void MadeThroughDcfsThenMissing(std::string_view name, bool snapshots) {
  ASSERT_OK_AND_ASSIGN(Layout l, NewDirectoryLayout(name, snapshots));
  ASSERT_NO_FATAL_FAILURE(
      RunDirectoryPass(l, SnapshotDirectoryMade::kThroughDcfs));
  ASSERT_NO_FATAL_FAILURE(
      RunDirectoryPass(l, SnapshotDirectoryMade::kThroughDcfs));
  {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount, StartDaemon(l));
    EXPECT_THAT(ListDirectory(l.Below()),
                IsOkAndHolds(UnorderedElementsAre("pending", "stable")));
    EXPECT_THAT(ListDirectory(l.BindTarget()), IsOkAndHolds(IsEmpty()));
    EXPECT_EQ(
        StatusToErrno(BackingFstatat(DirFd::Cwd(),
                                     absl::StrCat(l.BindTarget(), "/stable"))
                          .status()),
        ENOENT);
    absl::StatusOr<std::vector<std::string>> ignored =
        ListDirectory(absl::StrCat(l.cached, "/", kIgnoredSubvolume));
    if (snapshots) {
      EXPECT_EQ(StatusToErrno(ignored.status()), ENOTSUP);
    } else {
      EXPECT_THAT(ignored, IsOkAndHolds(ElementsAre("ignored")));
    }
    ASSERT_NO_FATAL_FAILURE(BindAndSync(l));
    ASSERT_THAT(Unbind(l), IsOk());
    ASSERT_THAT(mount->Unmount(), IsOk());
    ASSERT_OK_AND_ASSIGN(std::string log, mount->Log());
    // The stale listing is not noticed; a stub's refusal is an ERROR.
    EXPECT_THAT(log, Not(HasSubstr(kOutOfBand)));
    if (snapshots) {
      EXPECT_THAT(ErrorLines(log),
                  ElementsAre(HasSubstr(absl::StrCat(
                      "refusing opendir on or inside the boundary stub ",
                      kIgnoredSubvolume))));
    } else {
      EXPECT_THAT(ErrorLines(log), IsEmpty());
    }
  }

  // The wipe (dcfs(8) "Wiping the cache of one instance"): a new database.
  l.db = absl::StrCat(l.db, "-wiped");
  {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount, StartDaemon(l));
    EXPECT_THAT(ListDirectory(l.BindTarget()),
                IsOkAndHolds(UnorderedElementsAre("pending", "stable")));
    ASSERT_THAT(mount->Unmount(), IsOk());
  }
  if (snapshots) EXPECT_THAT(DeleteDirectoryLayout(l), IsOk());
}

TEST(DeploymentDirectoryTest, MadeThroughDcfsThenMissing) {
  MadeThroughDcfsThenMissing("made", /*snapshots=*/false);
}

TEST(DeploymentSnapshotTest, MadeThroughDcfsThenMissing) {
  ASSERT_OK_AND_ASSIGN(bool btrfs, VdbIsBtrfs());
  if (!btrfs) GTEST_SKIP() << "needs btrfs subvolumes";
  MadeThroughDcfsThenMissing("made-snapshots", /*snapshots=*/true);
}

// kSnapshotDirectory made natively before dcfs's first start, then bound:
// cold, then warm. Then the binds are missing at a start: dcfs never listed
// the directory, so its first listing is read from the disk and shows what
// is there; opening the directory to read it finds the attributes SnapRAID
// changed since dcfs's first listing of SOURCE's root recorded them, which
// dcfs logs as an out-of-band change and adopts (ReconcileAttrs). With
// snapshots, that listing pins each one's root (PinnedRootStat), and the
// pin outlives the snapshot's deletion by the next syncs once the binds
// are back, until dcfs stops: btrfs cannot free it until then. Pinned
// limitation: dcfs(8) "Binding a raw directory over its name".
void MadeBeforeTheFirstStartThenMissing(std::string_view name, bool snapshots) {
  ASSERT_OK_AND_ASSIGN(Layout l, NewDirectoryLayout(name, snapshots));
  ASSERT_THAT(Mkdir(l.Below()), IsOk());
  ASSERT_NO_FATAL_FAILURE(
      RunDirectoryPass(l, SnapshotDirectoryMade::kNativelyBeforeTheFirstStart));
  ASSERT_NO_FATAL_FAILURE(
      RunDirectoryPass(l, SnapshotDirectoryMade::kNativelyBeforeTheFirstStart));
  std::optional<uint64_t> stable;
  if (snapshots) {
    ASSERT_OK_AND_ASSIGN(stable, TreeIdOf(absl::StrCat(l.Below(), "/stable")));
  }
  {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount, StartDaemon(l));
    EXPECT_THAT(ListDirectory(l.BindTarget()),
                IsOkAndHolds(UnorderedElementsAre("pending", "stable")));
    if (snapshots) {
      ASSERT_OK_AND_ASSIGN(HeldRoots held, HeldRootsOf(l.pid));
      EXPECT_THAT(held.tree_ids, Contains(*stable));
      EXPECT_EQ(held.deleted, 0);
    }
    ASSERT_NO_FATAL_FAILURE(BindAndSync(l));
    if (snapshots) {
      // The syncs deleted both snapshots the gap listed; dcfs still holds
      // them.
      ASSERT_OK_AND_ASSIGN(HeldRoots held, HeldRootsOf(l.pid));
      EXPECT_THAT(held.tree_ids, Not(Contains(*stable)));
      EXPECT_EQ(held.deleted, 2);
    }
    ASSERT_THAT(Unbind(l), IsOk());
    ASSERT_THAT(mount->Unmount(), IsOk());
    ASSERT_OK_AND_ASSIGN(std::string log, mount->Log());
    // The gap's listing alone; nothing after the binds came back.
    EXPECT_EQ(Occurrences(log, kOutOfBand), 1) << log;
    EXPECT_THAT(ErrorLines(log), IsEmpty());
  }
  if (!snapshots) return;
  // A restart lets them go.
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount, StartDaemon(l));
  EXPECT_THAT(HeldRootsOf(l.pid), IsOkAndHolds(Field(&HeldRoots::deleted, 0)));
  ASSERT_THAT(mount->Unmount(), IsOk());
  EXPECT_THAT(DeleteDirectoryLayout(l), IsOk());
}

TEST(DeploymentDirectoryTest, MadeBeforeTheFirstStartThenMissing) {
  MadeBeforeTheFirstStartThenMissing("before-start", /*snapshots=*/false);
}

TEST(DeploymentSnapshotTest, MadeBeforeTheFirstStartThenMissing) {
  ASSERT_OK_AND_ASSIGN(bool btrfs, VdbIsBtrfs());
  if (!btrfs) GTEST_SKIP() << "needs btrfs subvolumes";
  MadeBeforeTheFirstStartThenMissing("before-start-snapshots",
                                     /*snapshots=*/true);
}

// A descriptor opened on kSnapshotDirectory through dcfs before the binds
// keeps reaching dcfs after them: reopened through /proc/self/fd (which
// reaches the object itself, not what is mounted on it), its listing is a
// request to dcfs, answered as a missing bind's is.
void HeldDescriptor(std::string_view name, SnapshotDirectoryMade made_by) {
  ASSERT_OK_AND_ASSIGN(Layout l, NewDirectoryLayout(name, /*snapshots=*/true));
  if (made_by == SnapshotDirectoryMade::kNativelyBeforeTheFirstStart) {
    ASSERT_THAT(Mkdir(l.Below()), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount, StartDaemon(l));
  if (made_by == SnapshotDirectoryMade::kThroughDcfs) {
    ASSERT_THAT(Mkdir(l.BindTarget()), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor held,
      BackingOpenat(DirFd::Cwd(), l.BindTarget(), O_PATH | O_DIRECTORY));
  ASSERT_NO_FATAL_FAILURE(BindAndSync(l));
  std::string through = ProcFdPath(held);
  ASSERT_OK_AND_ASSIGN(
      Costs made, CostsOf(l, [&] { return ListDirectory(through).status(); }));
  EXPECT_THAT(made, Contains(Key("request.OPENDIR")));
  ASSERT_OK_AND_ASSIGN(uint64_t stable,
                       TreeIdOf(absl::StrCat(l.Below(), "/stable")));
  absl::StatusOr<std::vector<std::string>> listed = ListDirectory(through);
  ASSERT_THAT(Unbind(l), IsOk());
  ASSERT_OK_AND_ASSIGN(HeldRoots held_roots, HeldRootsOf(l.pid));
  bool pinned = held_roots.tree_ids.contains(stable);
  held = FileDescriptor();
  ASSERT_THAT(mount->Unmount(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string log, mount->Log());
  if (made_by == SnapshotDirectoryMade::kNativelyBeforeTheFirstStart) {
    // Listed from the disk, its snapshots pinned, its change logged.
    EXPECT_THAT(listed,
                IsOkAndHolds(UnorderedElementsAre("pending", "stable")));
    EXPECT_TRUE(pinned);
    EXPECT_EQ(Occurrences(log, kOutOfBand), 1) << log;
  } else {
    // The empty listing dcfs made and cached, stale and silent.
    EXPECT_THAT(listed, IsOkAndHolds(IsEmpty()));
    EXPECT_FALSE(pinned);
    EXPECT_EQ(Occurrences(log, kOutOfBand), 0) << log;
  }
  EXPECT_THAT(DeleteDirectoryLayout(l), IsOk());
}

struct HeldDirectory {
  std::string_view name;
  std::string_view layout;
  SnapshotDirectoryMade made;
};

class DeploymentHeldDescriptorTest
    : public testing::TestWithParam<HeldDirectory> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(DeploymentHeldDescriptorTest, KeepsReachingDcfs) {
  ASSERT_OK_AND_ASSIGN(bool btrfs, VdbIsBtrfs());
  if (!btrfs) GTEST_SKIP() << "needs btrfs subvolumes";
  HeldDescriptor(GetParam().layout, GetParam().made);
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, DeploymentHeldDescriptorTest,
    testing::Values(HeldDirectory{"HeldDescriptorMadeThroughDcfs", "held-made",
                                  SnapshotDirectoryMade::kThroughDcfs},
                    HeldDirectory{
                        "HeldDescriptorMadeBeforeTheFirstStart", "held-before",
                        SnapshotDirectoryMade::kNativelyBeforeTheFirstStart}),
    bedrock::CaseName());

// kSnapshotDirectory made natively while dcfs serves SOURCE's root from a
// complete listing, as SnapRAID's first sync would make it with no bind:
// dcfs does not see the name, so the bind cannot be made over it, and a
// restart does not show it either. A wiped cache does.
TEST(DeploymentDirectoryTest, MadeNativelyWhileServedIsNotSeen) {
  ASSERT_OK_AND_ASSIGN(Layout l,
                       NewDirectoryLayout("while-served", /*snapshots=*/false));
  for (int start = 0; start < 2; ++start) {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount, StartDaemon(l));
    ASSERT_THAT(ListDirectory(l.cached),
                IsOkAndHolds(Not(Contains(kSnapshotDirectory))));
    if (start == 0) ASSERT_THAT(Mkdir(l.Below()), IsOk());
    EXPECT_EQ(
        StatusToErrno(BackingFstatat(DirFd::Cwd(), l.BindTarget()).status()),
        ENOENT);
    EXPECT_EQ(StatusToErrno(Bind(l)), ENOENT);
    ASSERT_THAT(mount->Unmount(), IsOk());
  }
  l.db = absl::StrCat(l.db, "-wiped");
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount, StartDaemon(l));
  ASSERT_THAT(Bind(l), IsOk());
  ASSERT_THAT(Unbind(l), IsOk());
  ASSERT_THAT(mount->Unmount(), IsOk());
}

// After an unclean stop with SOURCE's root dirty: recovery makes the root's
// names unknown (RecoverDirty), so the bind's path walk, the first lookup
// of kSnapshotDirectory, reads it from the disk and records what it finds
// (UpsertInode), with nothing to compare it with: the attributes SnapRAID
// changed are taken without a warning, and the walk that relists the root
// then finds them as cached. Nothing in the log is taken for an out-of-band
// change, and what is served stays right.
TEST(DeploymentDirectoryTest, UncleanStopRereadsTheDirectory) {
  ASSERT_OK_AND_ASSIGN(Layout l,
                       NewDirectoryLayout("unclean", /*snapshots=*/false));
  // No sync point clears the root's mark before the crash: the quiet
  // kernel's periodic writeback is off, and its expiry a day
  // (test/qemu/README.md, "A quiet kernel"), and dcfs's sync points follow
  // them (pinned for a noisy guest too).
  ASSERT_OK_AND_ASSIGN(QuietWriteback quiet, QuietWriteback::Pin());
  {
    // The directory made in a run of its own. Its clean end makes no sync
    // (russ, 2026-12-22), so the mkdir's rows (the root's and the
    // directory's own) stay dirty, and the next start, on the same boot over
    // the same mount, carries them as they are. The crash below touches the
    // root again and makes g, and the bind's look-up finds kIgnoredSubvolume,
    // a new row: so its start recovers those three rows and carries this
    // directory's once more.
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount, StartDaemon(l));
    ASSERT_THAT(Mkdir(l.BindTarget()), IsOk());
    ASSERT_THAT(mount->Unmount(), IsOk());
  }
  {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount, StartDaemon(l));
    ASSERT_THAT(Bind(l), IsOk());
    ASSERT_THAT(ChangeNatively(l), IsOk());
    // A create in SOURCE's root through dcfs marks the root dirty.
    ASSERT_THAT(WriteFile(absl::StrCat(l.cached, "/g"), "g"), IsOk());
    // The kill, then `umount -l`, which detaches the binds with the mount.
    ASSERT_THAT(mount->Crash(), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount, StartDaemon(l));
  ASSERT_THAT(Bind(l), IsOk());
  ASSERT_THAT(ChangeNatively(l), IsOk());
  ASSERT_NO_FATAL_FAILURE(ExpectNativeThroughTheBinds(l));
  ASSERT_NO_FATAL_FAILURE(ExpectRestStaysCached(l));
  ASSERT_NO_FATAL_FAILURE(ExpectRestAsRaw(l));
  ASSERT_THAT(Unbind(l), IsOk());
  ASSERT_THAT(mount->Unmount(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string log, mount->Log());
  EXPECT_THAT(log, HasSubstr("recovery: the last run ended uncleanly"));
  EXPECT_THAT(log, HasSubstr("recovery: probed 3 recovered rows"));
  ExpectNoOutOfBandChange(log);
}

// mountpoints= (dcfs(8) "Binding a raw directory over its name"): both
// names, once each (mount options are split at commas).
std::vector<std::string> MountpointFlags() {
  return {absl::StrCat("mountpoints=", kSnapshotDirectory),
          absl::StrCat("mountpoints=", kIgnoredSubvolume)};
}

// Each mountpoint's first request in the run logged once, at INFO (russ,
// 2026-12-18: "INFO, once per name per run"), however many reached it.
void ExpectOneInfoLinePerMountpoint(std::string_view log) {
  for (std::string_view name : {kSnapshotDirectory, kIgnoredSubvolume}) {
    std::string line = absl::StrCat("reached mountpoint ", name,
                                    " before anything was mounted over it");
    EXPECT_EQ(Occurrences(log, line), 1) << line;
    for (std::string_view at : absl::StrSplit(log, '\n')) {
      if (absl::StrContains(at, line)) {
        EXPECT_THAT(at, StartsWith("I")) << at;
      }
    }
  }
}

// The attributes of a mountpoint `at` whose directory on the backing is `raw`
// (MountpointEntry): its owner, group and mode; the rest an empty directory's,
// two links and its times the epoch.
void ExpectMountpointAttrs(const std::string &at, const std::string &raw) {
  SCOPED_TRACE(at);
  ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstatat(DirFd::Cwd(), at));
  ASSERT_OK_AND_ASSIGN(struct stat want, BackingFstatat(DirFd::Cwd(), raw));
  EXPECT_EQ(st.st_mode, want.st_mode);
  EXPECT_EQ(st.st_nlink, 2);
  EXPECT_EQ(st.st_uid, want.st_uid);
  EXPECT_EQ(st.st_gid, want.st_gid);
  EXPECT_EQ(st.st_size, 0);
  EXPECT_EQ(st.st_mtim.tv_sec, 0);
  EXPECT_EQ(st.st_ctim.tv_sec, 0);
}

// One directory entry as getdents64(2) gives it.
struct Dirent {
  std::string name;
  uint64_t ino = 0;
};

// The next entry `dir` lists, one per getdents64(2) call: the buffer holds
// one entry of a name of up to two bytes (linux_dirent64, getdents(2): its
// header, the name and its NUL, 8-byte aligned).
absl::StatusOr<Dirent> NextDirent(const FileDescriptor &dir) {
  constexpr size_t kAlign = 8;
  constexpr size_t kOneEntry =
      (offsetof(struct dirent64, d_name) + sizeof("..") + kAlign - 1) / kAlign *
      kAlign;
  alignas(struct dirent64) std::array<char, kOneEntry> buffer = {};
  ASSIGN_OR_RETURN(ssize_t n,
                   BackingGetdents64(dir, buffer.data(), buffer.size()));
  if (n <= 0) return absl::NotFoundError("no entry left");
  Dirent entry;
  std::span<const char> bytes(buffer);
  entry.ino = Load<uint64_t>(bytes.subspan(offsetof(struct dirent64, d_ino)));
  std::string_view name(
      bytes.subspan(offsetof(struct dirent64, d_name)).begin(), bytes.end());
  entry.name = std::string(name.substr(0, name.find('\0')));
  return entry;
}

// The changes a missing mount's name refuses (EROFS), at it and below it.
void ExpectChangesRefused(const Layout &l, const std::string &at) {
  auto erofs = [](const absl::Status &status, std::string_view what) {
    EXPECT_EQ(StatusToErrno(status), EROFS) << what << ": " << status;
  };
  // What SnapRAID does to save its content file there.
  erofs(WriteFile(absl::StrCat(at, "/snapraid.content"), "content"),
        "a create inside");
  erofs(Mkdir(absl::StrCat(at, "/new")), "a mkdir inside");
  erofs(syscalls::rmdir(at), "an rmdir of it");
  erofs(syscalls::rename(at, absl::StrCat(l.cached, "/moved")),
        "a rename of it");
  erofs(syscalls::rename(absl::StrCat(l.cached, "/f"), absl::StrCat(at, "/f")),
        "a rename into it");
  constexpr mode_t kOwnerOnly = 0700;
  erofs(syscalls::chmod(at, kOwnerOnly), "a chmod of it");
  erofs(syscalls::symlink("target", absl::StrCat(at, "/link")),
        "a symlink inside");
  erofs(BackingMknodat(DirFd::Cwd(), absl::StrCat(at, "/fifo"),
                       S_IFIFO | kOwnerOnly, 0),
        "a mknod inside");
  erofs(BackingLinkat(DirFd::Cwd(), absl::StrCat(l.cached, "/f"), DirFd::Cwd(),
                      absl::StrCat(at, "/f"), 0),
        "a link into it");
  // RENAME_EXCHANGE (include/uapi/linux/fs.h, Linux v6.18), which
  // include-cleaner attributes to <stdio.h>.
  constexpr unsigned int kRenameExchange = 1U << 1;
  erofs(BackingRenameat2(DirFd::Cwd(), absl::StrCat(l.cached, "/f"),
                         DirFd::Cwd(), at, kRenameExchange),
        "a rename exchanging it");
  constexpr std::array<uint8_t, 1> kValue = {'v'};
  erofs(BackingSetxattr(at, "user.dcfs", kValue, 0), "a setxattr of it");
  erofs(BackingRemovexattr(at, "user.dcfs"), "a removexattr of it");
  erofs(BackingOpenat(DirFd::Cwd(), at, O_TMPFILE | O_WRONLY, kOwnerOnly)
            .status(),
        "an O_TMPFILE in it");
  // An unlink inside finds nothing to remove: the kernel looks the name up
  // first, and the empty directory has none (ENOENT, as any empty
  // directory answers).
  EXPECT_EQ(StatusToErrno(syscalls::unlink(absl::StrCat(at, "/content"))),
            ENOENT);
}

// What a missing mount's name answers to reads: no xattr (ENODATA), not a
// symlink (EINVAL, the kernel's own answer for a directory), and, listed a
// dirent at a time, "." and ".." with the inode numbers a stat of each
// shows. ".." comes from a plain READDIR: the kernel asks for READDIRPLUS
// only at offset 0 (fs/fuse/readdir.c:fuse_use_readdirplus, Linux v6.18,
// with FUSE_READDIRPLUS_AUTO), so a plain READDIR's "." is not reachable.
void ExpectEmptyReads(const Layout &l, const std::string &at) {
  std::array<char, 1> value = {};
  EXPECT_EQ(
      StatusToErrno(BackingGetxattr(at, "user.dcfs", value.data(), value.size())
                        .status()),
      ENODATA);
  EXPECT_EQ(StatusToErrno(syscalls::readlink(at).status()), EINVAL);
  ASSERT_OK_AND_ASSIGN(struct stat self, BackingFstatat(DirFd::Cwd(), at));
  ASSERT_OK_AND_ASSIGN(struct stat parent,
                       BackingFstatat(DirFd::Cwd(), l.cached));
  ASSERT_OK_AND_ASSIGN(FileDescriptor dir,
                       BackingOpenat(DirFd::Cwd(), at, O_RDONLY | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(Dirent dot, NextDirent(dir));
  EXPECT_EQ(dot.name, ".");
  EXPECT_EQ(dot.ino, self.st_ino);
  ASSERT_OK_AND_ASSIGN(Costs made, CostsOf(l, [&]() -> absl::Status {
                         return NextDirent(dir).status();
                       }));
  EXPECT_THAT(made, Contains(Pair("request.READDIR", 1)));
  // Again, for the value: back to just after ".".
  ASSERT_THAT(BackingLseek(dir, 1, SEEK_SET).status(), IsOk());
  ASSERT_OK_AND_ASSIGN(Dirent second, NextDirent(dir));
  EXPECT_EQ(second.name, "..");
  EXPECT_EQ(second.ino, parent.st_ino);
}

// With mountpoints=, cold then warm with the binds as in a pass; then the
// binds are missing at a start: the root lists both names, each an empty
// directory whose owner and mode are the backing's and whose rest stays what it
// is while SnapRAID syncs on the raw path, every change at or below it is
// refused with EROFS, and the first request on each is logged once at INFO;
// nothing below them is listed or held (formal/subvol_pins.tla,
// MountpointsNeverPinned). The binds made again over the same daemon: as in a
// pass.
void MountpointsServeAMissingBindEmpty(std::string_view name, bool snapshots) {
  ASSERT_OK_AND_ASSIGN(Layout l, NewDirectoryLayout(name, snapshots));
  constexpr mode_t kOwnersAlone = 0700;
  constexpr mode_t kGroupReads = 0750;
  ASSERT_THAT(Mkdir(l.Below()), IsOk());
  for (std::string_view of : {kSnapshotDirectory, kIgnoredSubvolume}) {
    std::string raw = absl::StrCat(l.src, "/", of);
    ASSERT_THAT(BackingFchownat(DirFd::Cwd(), raw, 0, kAliceGid, 0), IsOk());
    ASSERT_THAT(syscalls::chmod(raw, kGroupReads), IsOk());
  }
  l.flags = MountpointFlags();
  ASSERT_NO_FATAL_FAILURE(
      RunDirectoryPass(l, SnapshotDirectoryMade::kNativelyBeforeTheFirstStart));
  ASSERT_NO_FATAL_FAILURE(
      RunDirectoryPass(l, SnapshotDirectoryMade::kNativelyBeforeTheFirstStart));
  uint64_t stable = 0;
  uint64_t ignored_tree = 0;
  if (snapshots) {
    ASSERT_OK_AND_ASSIGN(stable, TreeIdOf(absl::StrCat(l.Below(), "/stable")));
    ASSERT_OK_AND_ASSIGN(ignored_tree,
                         TreeIdOf(absl::StrCat(l.src, "/", kIgnoredSubvolume)));
  }
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount, StartDaemon(l));
  EXPECT_THAT(ListDirectory(l.cached),
              IsOkAndHolds(IsSupersetOf({std::string(kSnapshotDirectory),
                                         std::string(kIgnoredSubvolume)})));
  std::string ignored = absl::StrCat(l.cached, "/", kIgnoredSubvolume);
  for (const std::string &at : {l.BindTarget(), ignored}) {
    EXPECT_THAT(ListDirectory(at), IsOkAndHolds(IsEmpty())) << at;
    std::string raw = absl::StrCat(l.src, at.substr(l.cached.size()));
    ASSERT_NO_FATAL_FAILURE(ExpectMountpointAttrs(at, raw));
    ASSERT_NO_FATAL_FAILURE(ExpectChangesRefused(l, at));
    ASSERT_NO_FATAL_FAILURE(ExpectEmptyReads(l, at));
  }
  // SnapRAID syncs on the raw path while the bind is missing, and the owner
  // changes there: dcfs shows the owner's change, and no other.
  ASSERT_THAT(ChangeNatively(l), IsOk());
  ASSERT_THAT(BackingFchownat(DirFd::Cwd(), l.Below(), kAliceUid, kAliceGid, 0),
              IsOk());
  ASSERT_THAT(syscalls::chmod(l.Below(), kOwnersAlone), IsOk());
  ASSERT_NO_FATAL_FAILURE(ExpectMountpointAttrs(l.BindTarget(), l.Below()));
  EXPECT_THAT(ListDirectory(l.BindTarget()), IsOkAndHolds(IsEmpty()));
  if (snapshots) {
    ASSERT_OK_AND_ASSIGN(HeldRoots held, HeldRootsOf(l.pid));
    EXPECT_THAT(held.tree_ids, Not(Contains(stable)));
    EXPECT_THAT(held.tree_ids, Not(Contains(ignored_tree)));
    EXPECT_EQ(held.deleted, 0);
  }
  ASSERT_NO_FATAL_FAILURE(BindAndSync(l));
  if (snapshots) {
    // Nothing held for the snapshots the syncs deleted, nor for the ignored
    // subvolume, whose bind's lookup is a mountpoint's.
    ASSERT_OK_AND_ASSIGN(HeldRoots held, HeldRootsOf(l.pid));
    EXPECT_THAT(held.tree_ids, Not(Contains(ignored_tree)));
    EXPECT_EQ(held.deleted, 0);
  }
  ASSERT_THAT(Unbind(l), IsOk());
  ASSERT_THAT(mount->Unmount(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string log, mount->Log());
  ExpectOneInfoLinePerMountpoint(log);
  ExpectNoOutOfBandChange(log);
  if (snapshots) EXPECT_THAT(DeleteDirectoryLayout(l), IsOk());
}

TEST(DeploymentDirectoryTest, MountpointsServeAMissingBindEmpty) {
  MountpointsServeAMissingBindEmpty("mountpoints", /*snapshots=*/false);
}

TEST(DeploymentSnapshotTest, MountpointsServeAMissingBindEmpty) {
  ASSERT_OK_AND_ASSIGN(bool btrfs, VdbIsBtrfs());
  if (!btrfs) GTEST_SKIP() << "needs btrfs subvolumes";
  MountpointsServeAMissingBindEmpty("mountpoints-snapshots",
                                    /*snapshots=*/true);
}

// Subvolumes that give btrfs's root tree leaves below its root node, which the
// kernel keeps in memory: a lookup that enters a subvolume then always reads
// one after a drop (fs/btrfs/inode.c:fixup_tree_root_location). Without them it
// reads one only while the cleaner has not yet taken the subvolumes that the
// cases before deleted.
class ManySubvolumes {
 public:
  static absl::StatusOr<ManySubvolumes> Create(std::string_view name) {
    ManySubvolumes made(absl::StrCat(TestTmp(), "/", name));
    RETURN_IF_ERROR(Mkdir(made.directory_));
    for (int i = 0; i < kCount; ++i) {
      RETURN_IF_ERROR(MakeSubvolume(made.directory_, absl::StrCat(i)));
    }
    return made;
  }

  absl::Status Delete() const {
    for (int i = 0; i < kCount; ++i) {
      RETURN_IF_ERROR(DeleteSubvolume(directory_, absl::StrCat(i)));
    }
    return syscalls::rmdir(directory_);
  }

 private:
  // A root item is 439 bytes and its header 25, so 36 fill a node of 16 KiB.
  static constexpr int kCount = 40;

  explicit ManySubvolumes(std::string directory)
      : directory_(std::move(directory)) {}

  std::string directory_;
};

// What the disk is read for at a name of mountpoints=, whose attributes are
// the backing's: at a boot, before the bind, the directory that the bind reads
// anyway (systemd asks whether the place is a directory, and whether it is
// empty); with the bind there, nothing: a listing of the root gives the name
// alone, `ls -l` asks the bind, and `mkdir -p` looks the name up again. With
// `snapshots`, kIgnoredSubvolume is a subvolume.
void ANameAsksTheDiskNoMoreThanItsBind(std::string_view layout,
                                       bool snapshots) {
  ASSERT_OK_AND_ASSIGN(Layout l, NewDirectoryLayout(layout, snapshots));
  ASSERT_THAT(Mkdir(l.Below()), IsOk());
  l.flags = MountpointFlags();
  ASSERT_OK_AND_ASSIGN(int64_t magic, VdbMagic());
  ASSERT_OK_AND_ASSIGN(bool btrfs, VdbIsBtrfs());
  // Whether what dropped caches had is surely read again. btrfs keeps its
  // metadata before Linux 6.16 (kernel_facts_btrfs_drop_caches_test), and on
  // xfs the counts vary from run to run.
  ASSERT_OK_AND_ASSIGN(bool drops_btrfs, KernelIsAtLeast(6, 16));
  bool reads_again =
      std::cmp_equal(magic, EXT4_SUPER_MAGIC) || (btrfs && drops_btrfs);
  auto reads_of =
      [](absl::FunctionRef<absl::Status()> fn) -> absl::StatusOr<uint64_t> {
    ASSIGN_OR_RETURN(uint64_t before, CostCgroupReadRequests("vdb"));
    RETURN_IF_ERROR(fn());
    ASSIGN_OR_RETURN(uint64_t after, CostCgroupReadRequests("vdb"));
    return after - before;
  };
  std::vector<std::string> binds = {
      l.BindTarget(), absl::StrCat(l.cached, "/", kIgnoredSubvolume)};
  auto as_systemd = [&]() -> absl::Status {
    for (const std::string &at : binds) {
      RETURN_IF_ERROR(BackingFstatat(DirFd::Cwd(), at).status());
      RETURN_IF_ERROR(ListDirectory(at).status());
    }
    return absl::OkStatus();
  };
  auto list_the_root = [&]() -> absl::Status {
    ASSIGN_OR_RETURN(std::vector<std::string> names, ListDirectory(l.cached));
    for (const std::string &name : names) {
      RETURN_IF_ERROR(
          BackingFstatat(DirFd::Cwd(), absl::StrCat(l.cached, "/", name))
              .status());
    }
    return absl::OkStatus();
  };
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount, StartDaemon(l));
  ASSERT_THAT(list_the_root(), IsOk());

  ASSERT_THAT(DropCachesQuiesced(l.src), IsOk());
  ASSERT_OK_AND_ASSIGN(uint64_t bind_alone, reads_of([&] { return Bind(l); }));
  if (reads_again) EXPECT_GT(bind_alone, 0U) << "the counter sees no read";
  ASSERT_THAT(Unbind(l), IsOk());
  ASSERT_THAT(DropCachesQuiesced(l.src), IsOk());
  ASSERT_OK_AND_ASSIGN(uint64_t with_look, reads_of([&]() -> absl::Status {
                         RETURN_IF_ERROR(as_systemd());
                         return Bind(l);
                       }));
  if (reads_again) EXPECT_EQ(with_look, bind_alone);

  ASSERT_THAT(DropCachesQuiesced(l.src), IsOk());
  EXPECT_THAT(reads_of(list_the_root), IsOkAndHolds(0U));
  ASSERT_THAT(DropCachesQuiesced(l.src), IsOk());
  EXPECT_THAT(reads_of([&]() -> absl::Status {
                for (const std::string &at : binds) {
                  EXPECT_EQ(StatusToErrno(Mkdir(at)), EEXIST) << at;
                }
                return absl::OkStatus();
              }),
              IsOkAndHolds(0U));
  ASSERT_THAT(Unbind(l), IsOk());
  // Without its bind the name's inode is read, and nothing else.
  ASSERT_THAT(DropCachesQuiesced(l.src), IsOk());
  EXPECT_THAT(reads_of([&] { return ListDirectory(l.cached).status(); }),
              IsOkAndHolds(0U));
  ASSERT_OK_AND_ASSIGN(uint64_t first_look, reads_of(as_systemd));
  if (reads_again) EXPECT_GT(first_look, 0U);
  EXPECT_THAT(reads_of(as_systemd), IsOkAndHolds(0U));
  ASSERT_THAT(mount->Unmount(), IsOk());
  if (snapshots) EXPECT_THAT(DeleteDirectoryLayout(l), IsOk());
}

TEST(DeploymentDirectoryTest, ANameAsksTheDiskNoMoreThanItsBind) {
  ANameAsksTheDiskNoMoreThanItsBind("mountpoint-reads", /*snapshots=*/false);
}

TEST(DeploymentSnapshotTest, ANameAsksTheDiskNoMoreThanItsBind) {
  ASSERT_OK_AND_ASSIGN(bool btrfs, VdbIsBtrfs());
  if (!btrfs) GTEST_SKIP() << "needs btrfs subvolumes";
  ASSERT_OK_AND_ASSIGN(ManySubvolumes many,
                       ManySubvolumes::Create("many-subvolumes"));
  ANameAsksTheDiskNoMoreThanItsBind("mountpoint-reads-snapshots",
                                    /*snapshots=*/true);
  EXPECT_THAT(many.Delete(), IsOk());
}

// the `mountpoints=` names must be directories of SOURCE's root, or dcfs
// refuses to start. One made on the backing while dcfs served the root
// without it (MadeNativelyWhileServedIsNotSeen), which the cache has as
// absent, is found again at the start: the cache's answer is known wrong,
// so it is forgotten (ForgetName), and the bind can be made over the name.
TEST(DeploymentDirectoryTest, MountpointsMustExistAndAreFoundAgain) {
  ASSERT_OK_AND_ASSIGN(Layout l, NewDirectoryLayout("mountpoints-found",
                                                    /*snapshots=*/false));
  // The daemon's exit, with its stderr (StartDcfsMount).
  EXPECT_THAT(StartDaemon(l, MountpointFlags()).status().ToString(),
              HasSubstr("must name a directory in SOURCE's root"));
  {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount, StartDaemon(l));
    ASSERT_THAT(ListDirectory(l.cached),
                IsOkAndHolds(Not(Contains(kSnapshotDirectory))));
    ASSERT_THAT(Mkdir(l.Below()), IsOk());
    ASSERT_THAT(mount->Unmount(), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount,
                       StartDaemon(l, MountpointFlags()));
  ASSERT_OK_AND_ASSIGN(std::string log, mount->Log());
  EXPECT_THAT(log, HasSubstr(absl::StrCat(
                       "mountpoints: ", kSnapshotDirectory,
                       " is a directory of SOURCE's root, which the cache had "
                       "as absent")));
  EXPECT_THAT(ListDirectory(l.cached),
              IsOkAndHolds(Contains(kSnapshotDirectory)));
  ASSERT_THAT(Bind(l), IsOk());
  ASSERT_THAT(Unbind(l), IsOk());
  ASSERT_THAT(mount->Unmount(), IsOk());
}

// A cache built without mountpoints= holds rows below kSnapshotDirectory:
// a listing of it with its snapshots' stubs (pinned in that run), a
// directory, and a file written into it through dcfs, its row and its
// directory's dirty when the run is killed. The next start with
// mountpoints= forgets what they say before serving (ForgetSides), logged
// once at INFO with the count; serves the name empty; holds no snapshot, so one
// deleted on the raw path is let go at once; and keeps the dirty rows until
// its sync point's syncfs, which clears them.
TEST(DeploymentSnapshotTest, MountpointsForgetWhatIsCachedBelow) {
  ASSERT_OK_AND_ASSIGN(bool btrfs, VdbIsBtrfs());
  if (!btrfs) GTEST_SKIP() << "needs btrfs subvolumes";
  constexpr std::string_view kForgotten = "cached rows may be below a name";
  ASSERT_OK_AND_ASSIGN(Layout l, NewDirectoryLayout("forget-below",
                                                    /*snapshots=*/true));
  ASSERT_THAT(Mkdir(l.Below()), IsOk());
  ASSERT_THAT(Mkdir(absl::StrCat(l.Below(), "/sub")), IsOk());
  ASSERT_THAT(ChangeNatively(l), IsOk());
  ASSERT_OK_AND_ASSIGN(uint64_t stable,
                       TreeIdOf(absl::StrCat(l.Below(), "/stable")));
  // No sync point clears the crashed run's rows (dcfs's sync points follow
  // the quiet kernel's writeback, pinned for a noisy guest too).
  ASSERT_OK_AND_ASSIGN(QuietWriteback quiet, QuietWriteback::Pin());
  {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount, StartDaemon(l));
    EXPECT_THAT(ListDirectory(l.BindTarget()),
                IsOkAndHolds(UnorderedElementsAre("pending", "stable", "sub")));
    ASSERT_OK_AND_ASSIGN(HeldRoots held, HeldRootsOf(l.pid));
    EXPECT_THAT(held.tree_ids, Contains(stable)) << "the stub is not pinned";
    ASSERT_THAT(
        WriteFile(absl::StrCat(l.BindTarget(), "/sub/content"), "through dcfs"),
        IsOk());
    // And one in SOURCE's root: its recovery resets the root's names, so
    // the next start finds kSnapshotDirectory's row by its backing inode.
    ASSERT_THAT(WriteFile(absl::StrCat(l.cached, "/g"), "g"), IsOk());
    ASSERT_THAT(mount->Crash(), IsOk());
  }
  l.flags = MountpointFlags();
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount, StartDaemon(l));
  ASSERT_OK_AND_ASSIGN(std::string started, mount->Log());
  EXPECT_THAT(started, HasSubstr("recovery: the last run ended uncleanly"));
  EXPECT_EQ(Occurrences(started, kForgotten), 1) << started;
  EXPECT_THAT(ListDirectory(l.BindTarget()), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(
      ExpectContents(absl::StrCat(l.Below(), "/sub/content"), "through dcfs"),
      IsOk());
  // SnapRAID's own tidying on the raw path, then its syncs, which delete
  // `stable`; nothing holds it.
  ASSERT_THAT(syscalls::unlink(absl::StrCat(l.Below(), "/sub/content")),
              IsOk());
  ASSERT_THAT(syscalls::rmdir(absl::StrCat(l.Below(), "/sub")), IsOk());
  ASSERT_THAT(ChangeNatively(l), IsOk());
  ASSERT_OK_AND_ASSIGN(HeldRoots held, HeldRootsOf(l.pid));
  EXPECT_THAT(held.tree_ids, Not(Contains(stable)));
  EXPECT_EQ(held.deleted, 0);
  ASSERT_NO_FATAL_FAILURE(BindAndSync(l));
  ASSERT_THAT(Unbind(l), IsOk());
  {
    // A sync point now, DCFS_IOC_SYNC through g, a file of the mount: the
    // stop makes none (russ, 2026-12-22).
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor g,
        BackingOpenat(DirFd::Cwd(), absl::StrCat(l.cached, "/g"), O_RDONLY));
    ASSERT_THAT(BackingIoctl<kDcfsIocSync>(g).status(), IsOk());
  }
  ASSERT_THAT(mount->Unmount(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string log, mount->Log());
  EXPECT_EQ(Occurrences(log, kForgotten), 1);
  ExpectNoOutOfBandChange(log);
  // Nothing is left below to forget at the next start, and of the crashed
  // run's dirty rows (the start recovered them: `started`), kept through
  // the forgetting, that sync cleared the two directories': the next start,
  // on the same boot over the same mount, carries the two files that run had
  // written, which stay in doubt until a reboot (DirtyNeeds::kFailed), and "f"
  // and "d/x", which this run was the first to find with a name set: a file's
  // mark of that kind waits for a timed sync point.
  EXPECT_THAT(started, HasSubstr("4 dirty entries made unknown"));
  {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> again, StartDaemon(l));
    ASSERT_THAT(again->Unmount(), IsOk());
    ASSERT_OK_AND_ASSIGN(std::string next, again->Log());
    EXPECT_THAT(next, Not(HasSubstr(kForgotten)));
    EXPECT_THAT(next, HasSubstr("the last run ended cleanly; 4 dirty entries "
                                "carried as they are"));
  }
  EXPECT_THAT(DeleteDirectoryLayout(l), IsOk());
}

}  // namespace
}  // namespace dcfs
