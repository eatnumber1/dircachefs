// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// SnapRAID v15.2 beside dcfs, in the layout of russ's file server (row F1613,
// docs/plan/followups/F1613.tsv; ~/snapraid-btrfs-and-dcfs.md). Per data
// disk: a btrfs of its own at a raw path, dcfs serving it at another path
// with dcfs.mountpoints=.snapraid and dcfs.mountpoints=snapraid-ignore,
// `.snapraid` an ordinary directory made through the dcfs path before the
// binds, `snapraid-ignore` a subvolume holding the disk's content file, and
// binds of the two raw names over their names in the dcfs mount. The parity
// is on a disk of its own. SnapRAID's `sync`, `scrub`, `diff` and `status`
// run with a config naming the raw paths and the `snapshot` option (it makes
// `stable`, `pending` and `scan` in `<raw>/.snapraid/` and reads from them);
// `touch` and `fix` run with a config naming the dcfs paths (a FUSE path is
// no btrfs, so SnapRAID makes no snapshot there), both with the same content
// files and parity. After each step what dcfs serves is what the raw tree
// has, and dcfs has not listed or pinned anything under `.snapraid`.

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/flat_hash_set.h"
#include "absl/hash/hash.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/subprocess.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "dcfs/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/deployment_checks.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::ElementsAreArray;
using ::testing::Not;

// Where qemu_cc_test's `snapraid` puts it.
constexpr std::string_view kSnapraid = "/usr/bin/snapraid";

// The two names of a disk's root that the administrator binds, as on russ's
// disks.
constexpr std::string_view kSnapshotDirectory = ".snapraid";
constexpr std::string_view kIgnoredSubvolume = "snapraid-ignore";

// The parity's disk, mounted here; the second data disk is mounted at
// kSecondRaw. The first data disk is vdb, which guest/init mounts at
// TestTmp().
constexpr std::string_view kParityDevice = "/dev/dcfs-scsi/sdb";
constexpr std::string_view kParityType = "ext4";
constexpr std::string_view kParityDir = "/mnt/parity";
constexpr std::string_view kSecondDevice = "/dev/dcfs-scsi/sda";
constexpr std::string_view kSecondType = "btrfs";
constexpr std::string_view kSecondRaw = "/mnt/raw2";

// The sizes of the files made: past SnapRAID's block (256 KiB) for most.
constexpr size_t kDocBytes = 700000;
constexpr size_t kMovieBytes = 1300000;
constexpr size_t kSubBytes = 300000;
constexpr size_t kSmallMovieBytes = 100000;

constexpr std::string_view kRawConfig = "/tmp/snapraid-raw.conf";
constexpr std::string_view kDcfsConfig = "/tmp/snapraid-dcfs.conf";

// chosen: a time of 2023, not "now", so that a file's mtime does not move
// with the guest's clock.
constexpr time_t kMtimeSeconds = 1700000000;

// A data disk: its raw path, the dcfs path over it and the daemon serving it.
struct Disk {
  std::string name;    // SnapRAID's name for it: d1, d2
  std::string raw;     // where its btrfs is mounted, without a trailing slash
  std::string cached;  // the dcfs mount
  std::string db;
  std::string counters;              // of the daemon running now
  std::unique_ptr<DcfsMount> mount;  // the daemon running now
  pid_t pid = 0;
  int generation = 0;  // daemons started on this disk so far
  // The tree ids of the subvolumes dcfs must never hold: the ignored one and
  // every snapshot SnapRAID has made in kSnapshotDirectory.
  absl::flat_hash_set<uint64_t> never_held;
  // The snapshots in kSnapshotDirectory at the last look.
  absl::flat_hash_set<uint64_t> snapshots;
  // The devices of every subvolume dcfs must never hold a descriptor on: the
  // ignored one and every snapshot seen (each subvolume has a device of its
  // own, so a descriptor on a file inside one shows it).
  absl::flat_hash_set<dev_t> never_held_devices;

  std::string RawIn(std::string_view name) const {
    return absl::StrCat(raw, "/", name);
  }
  std::string CachedIn(std::string_view name) const {
    return absl::StrCat(cached, "/", name);
  }
  DaemonCounters Counters() const {
    return {.counters = counters, .mount = cached, .pid = pid};
  }
};

// What a SnapRAID run printed and how it exited.
struct Result {
  int exit_code = 0;
  std::string output;
};

// The multiplier and increment of the Numerical Recipes LCG, and the shift
// that takes its high byte (its low bits repeat quickly).
constexpr uint32_t kLcgMultiplier = 1664525;
constexpr uint32_t kLcgIncrement = 1013904223;
constexpr int kLcgShift = 24;

// `size` bytes that depend on `seed`, not repeating within a block.
std::string Pattern(size_t size, uint32_t seed) {
  std::string out(size, '\0');
  uint32_t x = seed;
  for (char &c : out) {
    x = (x * kLcgMultiplier) + kLcgIncrement;
    c = static_cast<char>(x >> kLcgShift);
  }
  return out;
}

absl::Status SetMtime(std::string_view path, time_t seconds,
                      int64_t nanoseconds) {
  struct timespec times[2] = {{.tv_sec = 0, .tv_nsec = UTIME_OMIT},
                              {.tv_sec = seconds, .tv_nsec = nanoseconds}};
  return BackingUtimensat(DirFd::Cwd(), path, times, AT_SYMLINK_NOFOLLOW);
}

absl::Status SetXattr(std::string_view path, std::string_view name,
                      std::string_view value) {
  return BackingSetxattr(
      path, name,
      std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(value.data()),
                               value.size()),
      0);
}

// The extended attributes of `path` (not of a symlink's target), one
// "name=value" each, in the order listxattr gives them.
absl::StatusOr<std::string> XattrsOf(std::string_view path) {
  ASSIGN_OR_RETURN(size_t list_bytes, BackingListxattr(path, nullptr, 0));
  std::string names(list_bytes, '\0');
  ASSIGN_OR_RETURN(list_bytes,
                   BackingListxattr(path, names.data(), names.size()));
  names.resize(list_bytes);
  std::string out;
  size_t at = 0;
  while (at < names.size()) {
    std::string name(names.c_str() + at);
    at += name.size() + 1;
    ASSIGN_OR_RETURN(size_t value_bytes,
                     BackingGetxattr(path, name, nullptr, 0));
    std::string value(value_bytes, '\0');
    ASSIGN_OR_RETURN(value_bytes,
                     BackingGetxattr(path, name, value.data(), value.size()));
    value.resize(value_bytes);
    absl::StrAppend(&out, name, "=", value, ";");
  }
  return out;
}

// The line for the object at `path` named `rel` (see Describe).
absl::StatusOr<std::string> DescribeOne(std::string_view path,
                                        std::string_view rel, struct stat &st) {
  // chosen: the longest target a symlink can have (limits.h PATH_MAX).
  constexpr size_t kLinkTargetBytes = 4096;
  ASSIGN_OR_RETURN(st, BackingFstatat(DirFd::Cwd(), path, AT_SYMLINK_NOFOLLOW));
  std::string line = absl::StrCat(
      rel.empty() ? "." : rel, " mode=", absl::Hex(st.st_mode),
      " uid=", st.st_uid, " gid=", st.st_gid, " nlink=", st.st_nlink,
      " size=", st.st_size, " ino=", st.st_ino, " mtime=", st.st_mtim.tv_sec,
      ".", st.st_mtim.tv_nsec);
  if (S_ISREG(st.st_mode)) {
    ASSIGN_OR_RETURN(std::string contents, ReadFileToString(path));
    absl::StrAppend(&line, " contents=", contents.size(), ":",
                    absl::HashOf(contents));
  } else if (S_ISLNK(st.st_mode)) {
    std::string target(kLinkTargetBytes, '\0');
    ASSIGN_OR_RETURN(size_t n, BackingReadlinkat(DirFd::Cwd(), path,
                                                 target.data(), target.size()));
    absl::StrAppend(&line, " target=", target.substr(0, n));
  }
  if (!S_ISLNK(st.st_mode)) {
    ASSIGN_OR_RETURN(std::string xattrs, XattrsOf(path));
    absl::StrAppend(&line, " xattrs=", xattrs);
  }
  return line;
}

// One line for the tree at `root` and one for each object below it, but the
// names in `skip` of the root: what a user of the tree sees of each (type and
// mode, owner, links, size, inode number, modification time to the
// nanosecond, a regular file's contents, a symlink's target, the extended
// attributes of the others). The access time is left out: reads change it on
// the raw side without dcfs's knowing, as relatime does. A directory's
// entries come after it, in the order of a depth-first walk that takes names
// last to first.
absl::StatusOr<std::vector<std::string>> Describe(
    std::string_view root, std::span<const std::string_view> skip) {
  std::vector<std::string> lines;
  std::vector<std::string> pending = {""};
  while (!pending.empty()) {
    std::string rel = std::move(pending.back());
    pending.pop_back();
    std::string path =
        rel.empty() ? std::string(root) : absl::StrCat(root, "/", rel);
    struct stat st = {};
    ASSIGN_OR_RETURN(std::string line, DescribeOne(path, rel, st));
    lines.push_back(std::move(line));
    if (!S_ISDIR(st.st_mode)) continue;
    ASSIGN_OR_RETURN(std::vector<std::string> names, ListDirectory(path));
    for (const std::string &name : std::views::reverse(names)) {
      if (rel.empty() && absl::c_linear_search(skip, name)) continue;
      pending.push_back(rel.empty() ? name : absl::StrCat(rel, "/", name));
    }
  }
  return lines;
}

class SnapraidLayoutTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_THAT(Mkdir(kParityDir), IsOk());
    ASSERT_THAT(Mkdir(kSecondRaw), IsOk());
    ASSERT_THAT(BackingMount(std::string(kParityDevice).c_str(), kParityDir,
                             std::string(kParityType).c_str(), 0, nullptr),
                IsOk());
    ASSERT_THAT(BackingMount(std::string(kSecondDevice).c_str(), kSecondRaw,
                             std::string(kSecondType).c_str(), 0, nullptr),
                IsOk());
    ASSERT_THAT(NewDisk("d1", TestTmp()), IsOk());
    ASSERT_THAT(NewDisk("d2", std::string(kSecondRaw)), IsOk());
    ASSERT_THAT(WriteConfigs(), IsOk());
    // The barrier of a reading is costlier the first time it is used.
    for (const auto &disk : disks_) {
      ASSERT_THAT(
          CostsOf(disk->Counters(), []() { return absl::OkStatus(); }).status(),
          IsOk());
    }
  }

  // The disk at `raw` and the dcfs mount over it, up with the binds made as
  // fstab would: `.snapraid` an ordinary directory made through the first
  // run's dcfs path, the ignored subvolume natively (dcfs serves a subvolume
  // as a stub that refuses a change), then a second run with the names in
  // dcfs.mountpoints, which needs them to be there, and the binds.
  absl::Status NewDisk(std::string_view name, std::string raw) {
    auto disk = std::make_unique<Disk>();
    disk->name = std::string(name);
    disk->raw = std::move(raw);
    disk->cached = absl::StrCat("/mnt/", name, ".cached");
    disk->db = absl::StrCat("/tmp/", name, "-cache/db");
    RETURN_IF_ERROR(Mkdir(disk->cached));
    RETURN_IF_ERROR(MakeDirectory(absl::StrCat("/tmp/", name, "-cache")));
    RETURN_IF_ERROR(MakeSubvolume(disk->raw, kIgnoredSubvolume));
    ASSIGN_OR_RETURN(uint64_t ignored,
                     TreeIdOf(disk->RawIn(kIgnoredSubvolume)));
    disk->never_held.insert(ignored);
    RETURN_IF_ERROR(StartDaemon(*disk, /*mountpoints=*/false));
    RETURN_IF_ERROR(Mkdir(disk->CachedIn(kSnapshotDirectory)));
    RETURN_IF_ERROR(StopDaemon(*disk));
    RETURN_IF_ERROR(StartDaemon(*disk, /*mountpoints=*/true));
    RETURN_IF_ERROR(Bind(*disk));
    disks_.push_back(std::move(disk));
    return absl::OkStatus();
  }

  static absl::Status StartDaemon(Disk &disk, bool mountpoints) {
    ++disk.generation;
    // A counters file of its own for each daemon: a new daemon's counts start
    // at 0.
    disk.counters =
        absl::StrCat("/tmp/", disk.name, "-counters-", disk.generation);
    RETURN_IF_ERROR(CountInto(disk.counters));
    // v=1: the line for each subvolume served as an empty stub on a cold
    // listing, which the checks look for.
    std::vector<std::string> flags = {"stderrthreshold=0", "v=1"};
    if (mountpoints) {
      flags.push_back(absl::StrCat("mountpoints=", kSnapshotDirectory));
      flags.push_back(absl::StrCat("mountpoints=", kIgnoredSubvolume));
    }
    ASSIGN_OR_RETURN(disk.mount, DcfsMount::Start({.source = disk.raw,
                                                   .mountpoint = disk.cached,
                                                   .cache_db = disk.db,
                                                   .flags = std::move(flags)}));
    ASSIGN_OR_RETURN(disk.pid, disk.mount->Running());
    return absl::OkStatus();
  }

  // The orderly end of the daemon: the binds first.
  static absl::Status StopDaemon(Disk &disk, bool bound = false) {
    if (bound) RETURN_IF_ERROR(Unbind(disk));
    RETURN_IF_ERROR(disk.mount->Unmount());
    ASSIGN_OR_RETURN(std::string log, disk.mount->Log());
    ExpectNoOutOfBandChange(log);
    disk.mount.reset();
    return absl::OkStatus();
  }

  // The two fstab binds of russ's disks.
  static absl::Status Bind(const Disk &disk) {
    for (std::string_view name : {kSnapshotDirectory, kIgnoredSubvolume}) {
      RETURN_IF_ERROR(BackingMount(disk.RawIn(name).c_str(),
                                   disk.CachedIn(name), nullptr, MS_BIND,
                                   nullptr));
    }
    return absl::OkStatus();
  }

  static absl::Status Unbind(const Disk &disk) {
    for (std::string_view name : {kSnapshotDirectory, kIgnoredSubvolume}) {
      RETURN_IF_ERROR(BackingUmount2(disk.CachedIn(name), 0));
    }
    return absl::OkStatus();
  }

  // The same content files and parity in both: only the data lines differ,
  // the raw path or the dcfs path. SnapRAID matches a file by its path below
  // the data root.
  absl::Status WriteConfigs() {
    for (auto [config, use_dcfs] :
         {std::pair(kRawConfig, false), std::pair(kDcfsConfig, true)}) {
      std::string text =
          absl::StrCat("parity ", kParityDir, "/snapraid.parity\n");
      for (const auto &disk : disks_) {
        absl::StrAppend(&text, "content ", disk->RawIn(kIgnoredSubvolume),
                        "/snapraid.content\n");
      }
      for (const auto &disk : disks_) {
        absl::StrAppend(&text, "data ", disk->name, " ",
                        use_dcfs ? disk->cached : disk->raw, "/\n");
      }
      absl::StrAppend(&text, "exclude /", kIgnoredSubvolume, "/\nsnapshot\n");
      RETURN_IF_ERROR(WriteFile(config, text));
    }
    return absl::OkStatus();
  }

  static absl::StatusOr<Result> RunSnapraid(
      std::string_view config, const std::vector<std::string> &args) {
    std::vector<std::string> argv = {std::string(kSnapraid), "-c",
                                     std::string(config)};
    argv.insert(argv.end(), args.begin(), args.end());
    ASSIGN_OR_RETURN(ProgramRun run,
                     RunProgram(kSnapraid, argv, Capture::kOutput));
    if (!WIFEXITED(run.wait_status)) {
      return absl::InternalError(
          absl::StrCat(kSnapraid, ": ", DescribeWaitStatus(run.wait_status)));
    }
    return Result{.exit_code = WEXITSTATUS(run.wait_status),
                  .output = run.output};
  }

  // Whether the costs of a window include a request the daemon answered. Its
  // own calls on the backing (the sync point's, which flushes what the files
  // made through dcfs left dirty) come when they come, so they are not read.
  static bool RequestsIn(const Costs &costs) {
    return absl::c_any_of(costs, [](const auto &cost) {
      // A FORGET (or BATCH_FORGET) is the kernel letting go of a nodeid under
      // memory pressure, whenever it reclaims; a raw run names nothing in the
      // dcfs mount, so it does not send one.
      return cost.first != kBackingCalls &&
             !absl::StrContains(absl::AsciiStrToLower(cost.first), "forget");
    });
  }

  // SnapRAID with the raw config, which reaches dcfs through no path: not one
  // request to either daemon, a bind or no bind. The counters (the barrier
  // dcfs answers before and after) say so.
  absl::StatusOr<Result> RunRaw(const std::vector<std::string> &args) {
    // A release of a descriptor the setup closed may still be on its way,
    // and would count in the window.
    for (const auto &disk : disks_) {
      RETURN_IF_ERROR(WaitForReleases(disk->Counters()));
    }
    std::optional<Result> result;
    ASSIGN_OR_RETURN(
        Costs outer, CostsOf(disks_[0]->Counters(), [&]() -> absl::Status {
          ASSIGN_OR_RETURN(
              Costs inner,
              CostsOf(disks_[1]->Counters(), [&]() -> absl::Status {
                ASSIGN_OR_RETURN(Result run, RunSnapraid(kRawConfig, args));
                result.emplace(std::move(run));
                return absl::OkStatus();
              }));
          if (RequestsIn(inner)) {
            return absl::InternalError(absl::StrCat(
                "a raw run reached dcfs of d2: ",
                absl::StrJoin(inner, ", ", absl::PairFormatter("="))));
          }
          return absl::OkStatus();
        }));
    if (RequestsIn(outer)) {
      return absl::InternalError(
          absl::StrCat("a raw run reached dcfs of d1: ",
                       absl::StrJoin(outer, ", ", absl::PairFormatter("="))));
    }
    if (!result.has_value()) return absl::InternalError("SnapRAID did not run");
    return *std::move(result);
  }

  static absl::StatusOr<Result> RunThroughDcfs(
      const std::vector<std::string> &args) {
    return RunSnapraid(kDcfsConfig, args);
  }

  // A raw run that must exit `want`, whose output the failure shows.
  void ExpectRaw(const std::vector<std::string> &args, int want) {
    SCOPED_TRACE(absl::StrJoin(args, " "));
    absl::StatusOr<Result> run = RunRaw(args);
    ASSERT_THAT(run.status(), IsOk());
    EXPECT_EQ(run->exit_code, want) << run->output;
    last_output_ = run->output;
  }

  void ExpectThroughDcfs(const std::vector<std::string> &args, int want) {
    SCOPED_TRACE(absl::StrJoin(args, " "));
    absl::StatusOr<Result> run = RunThroughDcfs(args);
    ASSERT_THAT(run.status(), IsOk());
    EXPECT_EQ(run->exit_code, want) << run->output;
    last_output_ = run->output;
  }

  // The tree ids of the entries of the disk's raw kSnapshotDirectory, each a
  // subvolume.
  static absl::StatusOr<absl::flat_hash_set<uint64_t>> SnapshotsOf(Disk &disk) {
    ASSIGN_OR_RETURN(std::vector<std::string> names,
                     ListDirectory(disk.RawIn(kSnapshotDirectory)));
    absl::flat_hash_set<uint64_t> ids;
    // Rebuilt each time: a device number of a deleted snapshot may be
    // given to a later mount.
    disk.never_held_devices.clear();
    ASSIGN_OR_RETURN(
        struct stat ignored,
        BackingFstatat(DirFd::Cwd(), disk.RawIn(kIgnoredSubvolume)));
    disk.never_held_devices.insert(ignored.st_dev);
    for (const std::string &name : names) {
      ASSIGN_OR_RETURN(
          uint64_t id,
          TreeIdOf(absl::StrCat(disk.RawIn(kSnapshotDirectory), "/", name)));
      ids.insert(id);
      ASSIGN_OR_RETURN(
          struct stat st,
          BackingFstatat(
              DirFd::Cwd(),
              absl::StrCat(disk.RawIn(kSnapshotDirectory), "/", name)));
      disk.never_held_devices.insert(st.st_dev);
    }
    return ids;
  }

  // What dcfs serves is what the raw tree has, below the two bound names, and
  // those names show the raw directories' own entries (the binds).
  void ExpectDcfsServesWhatRawHas(std::string_view when) {
    SCOPED_TRACE(when);
    for (const auto &disk : disks_) {
      SCOPED_TRACE(disk->name);
      std::string_view skip[] = {kSnapshotDirectory, kIgnoredSubvolume};
      ASSERT_OK_AND_ASSIGN(std::vector<std::string> raw,
                           Describe(disk->raw, skip));
      ASSERT_OK_AND_ASSIGN(std::vector<std::string> served,
                           Describe(disk->cached, skip));
      EXPECT_THAT(served, ElementsAreArray(raw));
      for (std::string_view name : skip) {
        ASSERT_OK_AND_ASSIGN(std::vector<std::string> raw_names,
                             ListDirectory(disk->RawIn(name)));
        EXPECT_THAT(ListDirectory(disk->CachedIn(name)),
                    ::absl_testing::IsOkAndHolds(ElementsAreArray(raw_names)))
            << name;
      }
    }
  }

  // Whether a link `target` has the component `name`: after a "/", then a
  // "/", a space (the " (deleted)" of a link) or its end.
  static bool NamesPath(std::string_view target, std::string_view name) {
    std::string component = absl::StrCat("/", name);
    for (size_t at = target.find(component); at != std::string_view::npos;
         at = target.find(component, at + 1)) {
      size_t end = at + component.size();
      if (end == target.size() || target[end] == '/' || target[end] == ' ') {
        return true;
      }
    }
    return false;
  }

  // A descriptor of the daemon on something below the root of a snapshot or
  // of the ignored subvolume (the device of a subvolume is its own), or whose
  // link names `.snapraid`: its link, or "" if there is none.
  static absl::StatusOr<std::string> DescriptorInside(const Disk &disk) {
    std::string fds = absl::StrCat("/proc/", disk.pid, "/fd");
    ASSIGN_OR_RETURN(std::vector<std::string> names, ListDirectory(fds));
    for (const std::string &fd : names) {
      std::string link = absl::StrCat(fds, "/", fd);
      absl::StatusOr<struct stat> st = BackingFstatat(DirFd::Cwd(), link);
      // A descriptor dcfs closes during the walk is skipped.
      if (!st.ok() && StatusToErrno(st.status()) == ENOENT) continue;
      RETURN_IF_ERROR(st.status());
      absl::StatusOr<std::string> target = syscalls::readlink(link);
      if (!target.ok() && StatusToErrno(target.status()) == ENOENT) continue;
      RETURN_IF_ERROR(target.status());
      if (disk.never_held_devices.contains(st->st_dev) ||
          NamesPath(*target, kSnapshotDirectory) ||
          NamesPath(*target, kIgnoredSubvolume)) {
        return absl::StrCat(link, " -> ", *target);
      }
    }
    return std::string();
  }

  // dcfs has pinned no subvolume of kSnapshotDirectory or the ignored one,
  // nor a deleted root, and its log says it saw no change behind its back
  // and no stub of those names. Also records the snapshots there are now, so
  // that a later check covers them, and returns the ones SnapRAID has deleted
  // since the last call.
  absl::StatusOr<size_t> ExpectDcfsHoldsNothingOfSnapraid(
      std::string_view when) {
    SCOPED_TRACE(when);
    size_t deleted = 0;
    for (const auto &disk : disks_) {
      SCOPED_TRACE(disk->name);
      ASSIGN_OR_RETURN(absl::flat_hash_set<uint64_t> now, SnapshotsOf(*disk));
      for (uint64_t id : disk->snapshots) {
        if (!now.contains(id)) ++deleted;
      }
      disk->snapshots = now;
      disk->never_held.insert(now.begin(), now.end());
      ASSIGN_OR_RETURN(HeldRoots held, HeldRootsOf(disk->pid));
      for (uint64_t id : held.tree_ids) {
        EXPECT_FALSE(disk->never_held.contains(id))
            << "dcfs holds subvolume " << id;
      }
      EXPECT_EQ(held.deleted, 0) << "dcfs holds a deleted subvolume";
      ASSIGN_OR_RETURN(std::string inside, DescriptorInside(*disk));
      EXPECT_EQ(inside, "") << "dcfs holds a descriptor inside a snapshot";
      ASSIGN_OR_RETURN(std::string log, disk->mount->Log());
      ExpectNoOutOfBandChange(log);
      for (std::string_view name :
           {kIgnoredSubvolume, std::string_view("stable"),
            std::string_view("pending"), std::string_view("scan")}) {
        // The lines dcfs logs for a stub (metadata_cache.cc, backing.cc:
        // "boundary stub <id> (<name> in directory ...") and for a boundary
        // it finds ("boundary <name> under inode ...").
        EXPECT_THAT(log, Not(::testing::HasSubstr(
                             absl::StrCat("boundary ", name, " under inode"))));
        EXPECT_THAT(log, Not(::testing::HasSubstr(
                             absl::StrCat("(", name, " in directory"))));
      }
    }
    return deleted;
  }

  std::vector<std::unique_ptr<Disk>> disks_;
  std::string last_output_;
};

// Creates a file through the dcfs path with `contents` and the modification
// time of kMtimeSeconds and `nanoseconds` (0 for the ones SnapRAID's `touch`
// is to change).
absl::Status Make(std::string_view path, std::string_view contents,
                  int64_t nanoseconds) {
  RETURN_IF_ERROR(WriteFile(path, contents));
  return SetMtime(path, kMtimeSeconds, nanoseconds);
}

absl::StatusOr<struct stat> Stat(std::string_view path) {
  return BackingFstatat(DirFd::Cwd(), path, AT_SYMLINK_NOFOLLOW);
}

TEST_F(SnapraidLayoutTest, RunsAsOnTheFileServer) {
  Disk &d1 = *disks_[0];
  Disk &d2 = *disks_[1];
  std::string a_contents = Pattern(kDocBytes, 1);
  std::string m1_contents = Pattern(kMovieBytes, 2);

  // Files through the dcfs paths: a hard link, a symlink, an empty file, a
  // directory, extended attributes, and times with nanoseconds 0 (to touch)
  // and not.
  ASSERT_THAT(Mkdir(d1.CachedIn("docs")), IsOk());
  ASSERT_THAT(Mkdir(d1.CachedIn("docs/sub")), IsOk());
  ASSERT_THAT(Make(d1.CachedIn("docs/a.txt"), a_contents, 0), IsOk());
  ASSERT_THAT(BackingLinkat(DirFd::Cwd(), d1.CachedIn("docs/a.txt"),
                            DirFd::Cwd(), d1.CachedIn("docs/a.link"), 0),
              IsOk());
  ASSERT_THAT(Make(d1.CachedIn("docs/b.txt"), "hello\n", 0), IsOk());
  ASSERT_THAT(
      SetXattr(d1.CachedIn("docs/b.txt"), "user.shatag.ts", "1700000000"),
      IsOk());
  ASSERT_THAT(Make(d1.CachedIn("docs/empty"), "", 0), IsOk());
  ASSERT_THAT(Make(d1.CachedIn("docs/sub/c.bin"), Pattern(kSubBytes, 3), 7),
              IsOk());
  ASSERT_THAT(BackingSymlinkat("a.txt", DirFd::Cwd(), d1.CachedIn("docs/sym")),
              IsOk());
  ASSERT_THAT(Mkdir(d2.CachedIn("movies")), IsOk());
  ASSERT_THAT(Make(d2.CachedIn("movies/m1.bin"), m1_contents, 0), IsOk());
  ASSERT_THAT(SetXattr(d2.CachedIn("movies/m1.bin"), "user.shatag.ts", "1"),
              IsOk());
  ASSERT_THAT(
      Make(d2.CachedIn("movies/m2.bin"), Pattern(kSmallMovieBytes, 4), 555),
      IsOk());
  ASSERT_NO_FATAL_FAILURE(ExpectDcfsServesWhatRawHas("made"));

  // Two syncs on the raw paths: the snapshots rotate stable, pending, scan,
  // and the second deletes the first's.
  ASSERT_NO_FATAL_FAILURE(ExpectRaw({"sync"}, 0));
  // The raw config made its snapshots, of both disks.
  for (const auto &disk : disks_) {
    EXPECT_THAT(last_output_,
                ::testing::HasSubstr(absl::StrCat("Creating disk ", disk->name,
                                                  " scan snapshot")));
  }
  ASSERT_NO_FATAL_FAILURE(ExpectDcfsServesWhatRawHas("first sync"));
  ASSERT_OK_AND_ASSIGN(size_t deleted,
                       ExpectDcfsHoldsNothingOfSnapraid("first sync"));
  EXPECT_EQ(deleted, 0u);
  ASSERT_THAT(Make(d1.CachedIn("docs/late.txt"), "late\n", 999), IsOk());
  ASSERT_NO_FATAL_FAILURE(ExpectRaw({"sync"}, 0));
  ASSERT_NO_FATAL_FAILURE(ExpectDcfsServesWhatRawHas("second sync"));
  ASSERT_OK_AND_ASSIGN(deleted,
                       ExpectDcfsHoldsNothingOfSnapraid("second sync"));
  EXPECT_GE(deleted, 1u) << "the second sync deleted no snapshot";
  ASSERT_NO_FATAL_FAILURE(ExpectRaw({"status"}, 0));
  ASSERT_NO_FATAL_FAILURE(ExpectRaw({"diff"}, 0));

  // touch through the dcfs paths: files whose nanoseconds were 0 get the
  // same new ones on both views, and a diff on the raw paths sees no change.
  std::vector<std::pair<Disk *, std::string>> zeros = {{&d1, "docs/a.txt"},
                                                       {&d1, "docs/b.txt"},
                                                       {&d1, "docs/empty"},
                                                       {&d2, "movies/m1.bin"}};
  for (const auto &[disk, rel] : zeros) {
    ASSERT_OK_AND_ASSIGN(struct stat before, Stat(disk->CachedIn(rel)));
    ASSERT_EQ(before.st_mtim.tv_nsec, 0) << rel;
  }
  ASSERT_NO_FATAL_FAILURE(ExpectThroughDcfs({"touch"}, 0));
  // A FUSE path is no btrfs: SnapRAID made and used no snapshot there.
  EXPECT_THAT(last_output_, Not(::testing::HasSubstr("snapshot")));
  for (const auto &[disk, rel] : zeros) {
    ASSERT_OK_AND_ASSIGN(struct stat served, Stat(disk->CachedIn(rel)));
    ASSERT_OK_AND_ASSIGN(struct stat raw, Stat(disk->RawIn(rel)));
    EXPECT_NE(raw.st_mtim.tv_nsec, 0) << rel << " was not touched";
    EXPECT_EQ(served.st_mtim.tv_sec, raw.st_mtim.tv_sec) << rel;
    EXPECT_EQ(served.st_mtim.tv_nsec, raw.st_mtim.tv_nsec) << rel;
  }
  ASSERT_NO_FATAL_FAILURE(ExpectDcfsServesWhatRawHas("touch"));
  ASSERT_OK_AND_ASSIGN(deleted, ExpectDcfsHoldsNothingOfSnapraid("touch"));
  EXPECT_EQ(deleted, 0u) << "touch changed the snapshots";
  ASSERT_NO_FATAL_FAILURE(ExpectRaw({"diff"}, 0));

  // A file and a hard link to it deleted through dcfs: fix -m on the dcfs
  // paths restores them, with the same contents, times and link count.
  ASSERT_OK_AND_ASSIGN(struct stat a_before, Stat(d1.CachedIn("docs/a.txt")));
  ASSERT_EQ(a_before.st_nlink, 2u);
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), d1.CachedIn("docs/a.txt"), 0),
              IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), d1.CachedIn("docs/a.link"), 0),
              IsOk());
  ASSERT_NO_FATAL_FAILURE(ExpectDcfsServesWhatRawHas("deleted"));
  ASSERT_NO_FATAL_FAILURE(ExpectThroughDcfs({"fix", "-m"}, 0));
  EXPECT_THAT(last_output_, Not(::testing::HasSubstr("snapshot")));
  {
    for (std::string_view where :
         {std::string_view(d1.raw), std::string_view(d1.cached)}) {
      SCOPED_TRACE(where);
      for (std::string_view rel : {"docs/a.txt", "docs/a.link"}) {
        ASSERT_OK_AND_ASSIGN(std::string got,
                             ReadFileToString(absl::StrCat(where, "/", rel)));
        EXPECT_EQ(got, a_contents) << rel;
        ASSERT_OK_AND_ASSIGN(struct stat st,
                             Stat(absl::StrCat(where, "/", rel)));
        EXPECT_EQ(st.st_nlink, 2u) << rel;
        EXPECT_EQ(st.st_mtim.tv_sec, a_before.st_mtim.tv_sec) << rel;
        EXPECT_EQ(st.st_mtim.tv_nsec, a_before.st_mtim.tv_nsec) << rel;
      }
      ASSERT_OK_AND_ASSIGN(struct stat a,
                           Stat(absl::StrCat(where, "/docs/a.txt")));
      ASSERT_OK_AND_ASSIGN(struct stat link,
                           Stat(absl::StrCat(where, "/docs/a.link")));
      EXPECT_EQ(a.st_ino, link.st_ino) << "the link is not the same file";
    }
  }
  ASSERT_NO_FATAL_FAILURE(ExpectDcfsServesWhatRawHas("fix"));
  ASSERT_OK_AND_ASSIGN(deleted, ExpectDcfsHoldsNothingOfSnapraid("fix"));
  EXPECT_EQ(deleted, 0u) << "fix changed the snapshots";
  ASSERT_NO_FATAL_FAILURE(ExpectRaw({"diff"}, 0));

  // scrub on the raw paths, from the snapshots.
  ASSERT_NO_FATAL_FAILURE(ExpectRaw({"scrub", "-p", "full"}, 0));
  ASSERT_NO_FATAL_FAILURE(ExpectDcfsServesWhatRawHas("scrub"));
  ASSERT_OK_AND_ASSIGN(deleted, ExpectDcfsHoldsNothingOfSnapraid("scrub"));

  // One more sync: the rotation deletes a snapshot natively and dcfs, which
  // never held it, holds nothing of it, with no restart.
  ASSERT_NO_FATAL_FAILURE(ExpectRaw({"sync"}, 0));
  ASSERT_OK_AND_ASSIGN(deleted, ExpectDcfsHoldsNothingOfSnapraid("third sync"));
  EXPECT_GE(deleted, 1u) << "the third sync deleted no snapshot";
  ASSERT_NO_FATAL_FAILURE(ExpectDcfsServesWhatRawHas("third sync"));
  ASSERT_NO_FATAL_FAILURE(ExpectRaw({"diff"}, 0));

  // A clean restart of both daemons, the binds first; then a diff.
  for (const auto &disk : disks_) {
    ASSERT_THAT(StopDaemon(*disk, /*bound=*/true), IsOk());
    ASSERT_THAT(StartDaemon(*disk, /*mountpoints=*/true), IsOk());
    ASSERT_OK_AND_ASSIGN(std::string log, disk->mount->Log());
    EXPECT_THAT(log,
                ::testing::HasSubstr("recovery: the last run ended cleanly"));
    ASSERT_THAT(Bind(*disk), IsOk());
  }
  ASSERT_NO_FATAL_FAILURE(ExpectDcfsServesWhatRawHas("restart"));
  ASSERT_NO_FATAL_FAILURE(ExpectRaw({"diff"}, 0));
  ASSERT_OK_AND_ASSIGN(deleted, ExpectDcfsHoldsNothingOfSnapraid("restart"));
  for (const auto &disk : disks_) {
    ASSERT_THAT(StopDaemon(*disk, /*bound=*/true), IsOk());
  }
}

}  // namespace
}  // namespace dcfs
