// SPDX-License-Identifier: MIT
// BuildBwrapArgv: the argv bubblewrap is given for a Config, and the Configs
// it refuses. Nothing here starts bubblewrap or needs a namespace; the guest
// is for the fixture directories and symbolic links (the checks resolve
// symbolic links, so the fixtures have to have some), and for coverage.

#include <fcntl.h>
#include <sys/stat.h>

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/agents/lane_sandbox.h"

namespace dcfs::lane_sandbox {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::IsSupersetOf;
using ::testing::Not;

// The directories a Config names, in a temporary tree (TotW #122: the setup is
// the one function MakeFixture, and each test reads the pieces it uses off the
// result). The tree is not removed: the test runs in a QEMU guest, whose /tmp
// goes with the guest.
//   root/home                      HOME
//   root/home/.cache/bazel         the shared cache
//   root/lanes/lane-1              the lane
struct Fixture {
  std::string root;
  Config config;
  std::vector<std::string> command = {"/usr/bin/env", "true"};
};

absl::Status MakeFile(std::string_view path) {
  return syscalls::open(path, O_WRONLY | O_CREAT | O_CLOEXEC, S_IRUSR | S_IWUSR)
      .status();
}

absl::StatusOr<Fixture> MakeFixture() {
  // The real path of the tree, so that no component of it is a link the test
  // did not make.
  ASSIGN_OR_RETURN(std::string made,
                   syscalls::mkdtemp("/tmp/lane_argv.XXXXXX"));
  ASSIGN_OR_RETURN(std::string root, syscalls::realpath(made));
  Fixture fixture;
  fixture.root = root;
  fixture.config.bwrap = "/pinned/bwrap.static";
  fixture.config.home = absl::StrCat(root, "/home");
  fixture.config.lane = absl::StrCat(root, "/lanes/lane-1");
  fixture.config.bazel_cache =
      absl::StrCat(fixture.config.home, "/.cache/bazel");
  for (const std::string &dir :
       {fixture.config.home, absl::StrCat(root, "/lanes"), fixture.config.lane,
        absl::StrCat(fixture.config.home, "/.cache"),
        fixture.config.bazel_cache}) {
    RETURN_IF_ERROR(syscalls::mkdir(dir, 0755));
  }
  return fixture;
}

// The options of the argv: everything before the `--` that ends bubblewrap's.
std::vector<std::string> Options(const Fixture &fixture) {
  absl::StatusOr<std::vector<std::string>> argv =
      BuildBwrapArgv(fixture.config, fixture.command);
  EXPECT_THAT(argv, IsOk());
  if (!argv.ok()) return {};
  return {argv->begin(), absl::c_find(*argv, "--")};
}

// The index of `flag source dest` in `options`, or -1.
int IndexOf(const std::vector<std::string> &options, std::string_view flag,
            std::string_view source, std::string_view dest) {
  for (size_t i = 0; i + 2 < options.size(); ++i) {
    if (options[i] == flag && options[i + 1] == source &&
        options[i + 2] == dest) {
      return static_cast<int>(i);
    }
  }
  return -1;
}

// The index of `flag path` in `options`, or -1.
int IndexOfPair(const std::vector<std::string> &options, std::string_view flag,
                std::string_view path) {
  for (size_t i = 0; i + 1 < options.size(); ++i) {
    if (options[i] == flag && options[i + 1] == path) {
      return static_cast<int>(i);
    }
  }
  return -1;
}

TEST(BuildBwrapArgvTest, TheCommandFollowsTheSeparatorAndBwrapIsArgvZero) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> argv,
                       BuildBwrapArgv(fixture.config, fixture.command));
  EXPECT_EQ(argv.front(), "bwrap");
  ASSERT_GE(argv.size(), 3);
  EXPECT_THAT(std::vector<std::string>(argv.end() - 3, argv.end()),
              ElementsAre("--", "/usr/bin/env", "true"));
}

TEST(BuildBwrapArgvTest, TheNamespacesAndTheDeathPactAreStrictAndHostNet) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  std::vector<std::string> options = Options(fixture);
  EXPECT_THAT(options, IsSupersetOf({"--unshare-user", "--unshare-pid",
                                     "--die-with-parent", "--new-session",
                                     "--clearenv"}));
  // `-try` would carry on without a namespace the kernel refused.
  EXPECT_THAT(options, Not(Contains("--unshare-user-try")));
  // Host networking: no network namespace.
  EXPECT_THAT(options, Not(Contains("--unshare-net")));
  EXPECT_THAT(options, Not(Contains("--unshare-all")));
}

TEST(BuildBwrapArgvTest, LaneAndSharedCacheAreBoundWritableAtTheirOwnPaths) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  const Config &config = fixture.config;
  std::vector<std::string> options = Options(fixture);
  EXPECT_GE(IndexOf(options, "--bind", config.lane, config.lane), 0);
  EXPECT_GE(IndexOf(options, "--bind", config.bazel_cache, config.bazel_cache),
            0);
  // Nothing of HOME is bound but the cache and what was asked for.
  EXPECT_EQ(IndexOf(options, "--bind", config.home, config.home), -1);
  EXPECT_EQ(IndexOf(options, "--ro-bind", config.home, config.home), -1);
}

// --- The host's root filesystem, read-only (no --rootfs): the trimmed
// lane-containment model, docs/plan/notes/lane-containment-model-2026-10-30.md
// sections 3 and 13, S2-l ---

// One `--ro-bind / /` shows the host's /usr, /bin, /lib, /etc and the rest,
// with its submounts (bwrap.xml of bubblewrap 0.12.0 on --bind: a bind mount
// is recursive); the launcher no longer binds a directory or a link of it.
TEST(BuildBwrapArgvTest, TheHostRootIsBoundReadOnlyAndNothingOfItBoundApart) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  std::vector<std::string> options = Options(fixture);
  EXPECT_GE(IndexOf(options, "--ro-bind", "/", "/"), 0);
  // Never read-write: the host's root is not the lane's to write.
  EXPECT_EQ(IndexOf(options, "--bind", "/", "/"), -1);
  EXPECT_EQ(IndexOf(options, "--ro-bind-try", "/", "/"), -1);
  for (std::string_view name :
       {"/usr", "/bin", "/sbin", "/lib", "/lib64", "/etc/ssl",
        "/etc/ld.so.cache", "/etc/alternatives", "/etc/ca-certificates",
        "/etc/resolv.conf", "/etc/passwd"}) {
    EXPECT_EQ(IndexOf(options, "--ro-bind", name, name), -1) << name;
    EXPECT_EQ(IndexOf(options, "--ro-bind-try", name, name), -1) << name;
    EXPECT_EQ(IndexOfPair(options, "--symlink", name), -1) << name;
  }
  EXPECT_THAT(options, Not(Contains("--symlink")));
  EXPECT_EQ(IndexOfPair(options, "--tmpfs", "/etc"), -1);
}

// Root first, then /proc and /dev, the private /tmp, then HOME's tmpfs before
// anything is bound into it.
TEST(BuildBwrapArgvTest, TheMountsAreRootProcDevTmpHomeThenTheBindsInHome) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  const Config &config = fixture.config;
  std::vector<std::string> options = Options(fixture);
  int root = IndexOf(options, "--ro-bind", "/", "/");
  int proc = IndexOfPair(options, "--proc", "/proc");
  int dev = IndexOfPair(options, "--dev", "/dev");
  int tmp = IndexOfPair(options, "--tmpfs", "/tmp");
  int home = IndexOfPair(options, "--tmpfs", config.home);
  int cache =
      IndexOf(options, "--bind", config.bazel_cache, config.bazel_cache);
  int lane = IndexOf(options, "--bind", config.lane, config.lane);
  for (int index : {root, proc, dev, tmp, home, cache, lane}) {
    ASSERT_GE(index, 0);
  }
  EXPECT_LT(root, proc);
  EXPECT_LT(root, dev);
  EXPECT_LT(proc, tmp);
  EXPECT_LT(dev, tmp);
  EXPECT_LT(tmp, home);
  EXPECT_LT(home, cache);
  EXPECT_LT(home, lane);
  // Every other mount comes after the root: it would be hidden by it.
  for (size_t i = 0; i < options.size(); ++i) {
    if (options[i] == "--ro-bind" || options[i] == "--bind" ||
        options[i] == "--ro-bind-try" || options[i] == "--tmpfs" ||
        options[i] == "--proc" || options[i] == "--dev") {
      EXPECT_GE(static_cast<int>(i), root) << options[i] << " " << options[i + 1];
    }
  }
}

TEST(BuildBwrapArgvTest, PathIsTheHostsUsrBinAndBin) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  EXPECT_GE(IndexOf(Options(fixture), "--setenv", "PATH", "/usr/bin:/bin"), 0);
}

// The cgroup v2 files of the host (a lane's Bazel reads them; docs/plan/notes/
// rootfs-design-2026-10-28.md), read-only, when the host has them.
TEST(BuildBwrapArgvTest, TheCgroupFilesAreBoundReadOnlyWhenTheHostHasThem) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  EXPECT_GE(IndexOf(Options(fixture), "--ro-bind-try", "/sys/fs/cgroup",
                    "/sys/fs/cgroup"),
            0);
}

// --- --rootfs: docs/plan/notes/lane-rootfs-wiring-2026-10-28.md, section 3 ---

// A rootfs below HOME (where ~/.cache/dcfs/lane-rootfs is), shaped like the
// lane set: not usr-merged, so /bin is a directory and /lib64 may be a link,
// and holding the names the launcher mounts onto (proc sys dev tmp home run)
// and a file at the root, none of which is bound from it.
//   usr bin lib sbin var opt srv   directories
//   lib64 -> lib                   a link
//   etc/alternatives -> /usr/lib   a link
//   etc/os-release etc/passwd      files (passwd is also a host file)
//   etc/ssl                        a directory
//   etc/localtime -> /usr/zi       a link that is also a host file
absl::StatusOr<std::string> MakeRootfs(const Fixture &fixture) {
  std::string rootfs = absl::StrCat(fixture.config.home, "/.cache/dcfs/rootfs");
  for (const std::string &dir :
       {absl::StrCat(fixture.config.home, "/.cache/dcfs"), rootfs}) {
    RETURN_IF_ERROR(syscalls::mkdir(dir, 0755));
  }
  for (std::string_view name :
       {"usr", "bin", "lib", "sbin", "var", "opt", "srv", "proc", "sys", "dev",
        "tmp", "home", "run", "etc", "etc/ssl"}) {
    RETURN_IF_ERROR(syscalls::mkdir(absl::StrCat(rootfs, "/", name), 0755));
  }
  RETURN_IF_ERROR(syscalls::symlink("lib", absl::StrCat(rootfs, "/lib64")));
  RETURN_IF_ERROR(MakeFile(absl::StrCat(rootfs, "/stray")));
  RETURN_IF_ERROR(MakeFile(absl::StrCat(rootfs, "/etc/os-release")));
  RETURN_IF_ERROR(MakeFile(absl::StrCat(rootfs, "/etc/passwd")));
  RETURN_IF_ERROR(
      syscalls::symlink("/usr/lib", absl::StrCat(rootfs, "/etc/alternatives")));
  RETURN_IF_ERROR(
      syscalls::symlink("/usr/zi", absl::StrCat(rootfs, "/etc/localtime")));
  return rootfs;
}

TEST(BuildBwrapArgvTest, WithARootfsUsrIsTheRootfsAndNotTheHosts) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  ASSERT_OK_AND_ASSIGN(fixture.config.rootfs, MakeRootfs(fixture));
  std::vector<std::string> options = Options(fixture);
  EXPECT_GE(IndexOf(options, "--ro-bind",
                    absl::StrCat(fixture.config.rootfs, "/usr"), "/usr"),
            0);
  EXPECT_EQ(IndexOf(options, "--ro-bind", "/usr", "/usr"), -1);
  EXPECT_EQ(IndexOfPair(options, "--symlink", "usr/bin"), -1);
}

TEST(BuildBwrapArgvTest, ARootfsDirectoryIsBoundAndALinkIsRecreated) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  ASSERT_OK_AND_ASSIGN(fixture.config.rootfs, MakeRootfs(fixture));
  std::vector<std::string> options = Options(fixture);
  for (std::string_view name : {"bin", "lib", "sbin", "var", "opt", "srv"}) {
    EXPECT_GE(IndexOf(options, "--ro-bind",
                      absl::StrCat(fixture.config.rootfs, "/", name),
                      absl::StrCat("/", name)),
              0)
        << name;
  }
  // The link keeps its target as the image has it, relative here.
  EXPECT_GE(IndexOf(options, "--symlink", "lib", "/lib64"), 0);
}

// The launcher mounts onto these (/proc, /dev, /tmp, the HOME tmpfs, the
// cgroup files, the lane), and a destination the image lacks cannot be made
// under a read-only bind; /etc is a tmpfs of its own.
TEST(BuildBwrapArgvTest, NamesTheLauncherMountsOntoAreNotBoundFromTheRootfs) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  ASSERT_OK_AND_ASSIGN(fixture.config.rootfs, MakeRootfs(fixture));
  std::vector<std::string> options = Options(fixture);
  for (std::string_view name :
       {"proc", "sys", "dev", "tmp", "home", "run", "etc", "stray"}) {
    EXPECT_EQ(IndexOf(options, "--ro-bind",
                      absl::StrCat(fixture.config.rootfs, "/", name),
                      absl::StrCat("/", name)),
              -1)
        << name;
  }
  EXPECT_EQ(IndexOfPair(options, "--symlink", "stray"), -1);
  // Made as before.
  EXPECT_GE(IndexOfPair(options, "--proc", "/proc"), 0);
  EXPECT_GE(IndexOfPair(options, "--dev", "/dev"), 0);
  EXPECT_GE(IndexOfPair(options, "--tmpfs", "/tmp"), 0);
  EXPECT_GE(
      IndexOf(options, "--ro-bind-try", "/sys/fs/cgroup", "/sys/fs/cgroup"), 0);
}

// A tmpfs /etc first (a bind onto a read-only /etc could not make its mount
// point), then the image's entries in it, then the host files over them.
TEST(BuildBwrapArgvTest, EtcIsATmpfsWithTheImagesEntriesThenTheHostsFiles) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  ASSERT_OK_AND_ASSIGN(fixture.config.rootfs, MakeRootfs(fixture));
  std::string etc = absl::StrCat(fixture.config.rootfs, "/etc");
  std::vector<std::string> options = Options(fixture);
  int tmpfs = IndexOfPair(options, "--tmpfs", "/etc");
  int release = IndexOf(options, "--ro-bind", absl::StrCat(etc, "/os-release"),
                        "/etc/os-release");
  int ssl =
      IndexOf(options, "--ro-bind", absl::StrCat(etc, "/ssl"), "/etc/ssl");
  int image_passwd = IndexOf(options, "--ro-bind", absl::StrCat(etc, "/passwd"),
                             "/etc/passwd");
  int alternatives =
      IndexOf(options, "--symlink", "/usr/lib", "/etc/alternatives");
  ASSERT_GE(tmpfs, 0);
  for (int entry : {release, ssl, image_passwd, alternatives}) {
    EXPECT_GT(entry, tmpfs);
  }
  for (std::string_view name : {"resolv.conf", "hosts", "nsswitch.conf",
                                "localtime", "passwd", "group"}) {
    std::string path = absl::StrCat("/etc/", name);
    int host = IndexOf(options, "--ro-bind-try", path, path);
    ASSERT_GE(host, 0) << name;
    // After every one of the image's entries, so it is bound over.
    for (int entry : {release, ssl, image_passwd, alternatives}) {
      EXPECT_GT(host, entry) << name;
    }
  }
}

// /etc/localtime is a link in the image, and the host's file is bound over
// it: a bind cannot be laid over the link bubblewrap made, so the image's
// entry for a name the host supplies is not made.
TEST(BuildBwrapArgvTest, AnImageLinkTheHostSuppliesIsNotMadeBeforeTheBind) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  ASSERT_OK_AND_ASSIGN(fixture.config.rootfs, MakeRootfs(fixture));
  std::vector<std::string> options = Options(fixture);
  EXPECT_EQ(IndexOf(options, "--symlink", "/usr/zi", "/etc/localtime"), -1);
}

TEST(BuildBwrapArgvTest, WithARootfsTheHostsSoftwareFilesOfEtcAreNotBound) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  ASSERT_OK_AND_ASSIGN(fixture.config.rootfs, MakeRootfs(fixture));
  std::vector<std::string> options = Options(fixture);
  for (std::string_view name : {"/etc/ld.so.cache", "/etc/alternatives",
                                "/etc/ssl", "/etc/ca-certificates"}) {
    EXPECT_EQ(IndexOf(options, "--ro-bind-try", name, name), -1) << name;
  }
}

// The rootfs mode stays as it was until the extractor goes (S3): the host's root
// is not bound under an image.
TEST(BuildBwrapArgvTest, WithARootfsTheHostRootIsNotBound) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  ASSERT_OK_AND_ASSIGN(fixture.config.rootfs, MakeRootfs(fixture));
  std::vector<std::string> options = Options(fixture);
  EXPECT_EQ(IndexOf(options, "--ro-bind", "/", "/"), -1);
  EXPECT_EQ(IndexOf(options, "--bind", "/", "/"), -1);
}

// The rootfs is below HOME, and a tmpfs mounted on HOME first would hide it.
TEST(BuildBwrapArgvTest, TheRootfsBindsComeBeforeTheTmpfsOfHome) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  ASSERT_OK_AND_ASSIGN(fixture.config.rootfs, MakeRootfs(fixture));
  std::vector<std::string> options = Options(fixture);
  int tmpfs = IndexOfPair(options, "--tmpfs", fixture.config.home);
  ASSERT_GE(tmpfs, 0);
  int usr = IndexOf(options, "--ro-bind",
                    absl::StrCat(fixture.config.rootfs, "/usr"), "/usr");
  int bin = IndexOf(options, "--ro-bind",
                    absl::StrCat(fixture.config.rootfs, "/bin"), "/bin");
  int etc = IndexOfPair(options, "--tmpfs", "/etc");
  int link = IndexOf(options, "--symlink", "lib", "/lib64");
  for (int index : {usr, bin, etc, link}) {
    ASSERT_GE(index, 0);
    EXPECT_LT(index, tmpfs);
  }
}

TEST(BuildBwrapArgvTest, PathStaysUsrBinAndBinWithARootfs) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  ASSERT_OK_AND_ASSIGN(fixture.config.rootfs, MakeRootfs(fixture));
  EXPECT_GE(IndexOf(Options(fixture), "--setenv", "PATH", "/usr/bin:/bin"), 0);
}

TEST(BuildBwrapArgvTest, RefusesARootfsThatIsHomeOrAboveIt) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  std::string to_root = absl::StrCat(fixture.root, "/rootfs-link");
  ASSERT_THAT(syscalls::symlink(fixture.root, to_root), IsOk());
  for (const std::string &rootfs :
       {fixture.config.home, fixture.root, to_root}) {
    fixture.config.rootfs = rootfs;
    EXPECT_THAT(BuildBwrapArgv(fixture.config, fixture.command),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         AllOf(HasSubstr("rootfs"), HasSubstr("home"))))
        << rootfs;
  }
}

TEST(BuildBwrapArgvTest, RefusesARootfsThatIsNotAnExistingDirectory) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  fixture.config.rootfs = absl::StrCat(fixture.root, "/lanes/missing");
  EXPECT_THAT(BuildBwrapArgv(fixture.config, fixture.command),
              StatusIs(absl::StatusCode::kNotFound, HasSubstr("rootfs")));
  std::string file = absl::StrCat(fixture.root, "/lanes/file");
  ASSERT_THAT(MakeFile(file), IsOk());
  fixture.config.rootfs = file;
  EXPECT_THAT(BuildBwrapArgv(fixture.config, fixture.command),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       AllOf(HasSubstr("rootfs"), HasSubstr("directory"))));
  fixture.config.rootfs = "relative/rootfs";
  EXPECT_THAT(BuildBwrapArgv(fixture.config, fixture.command),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("clean absolute path")));
}

// Without a /usr there is nothing to run: the directory is not a rootfs.
TEST(BuildBwrapArgvTest, RefusesARootfsWithoutAUsrDirectory) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  fixture.config.rootfs = absl::StrCat(fixture.root, "/lanes");
  EXPECT_THAT(BuildBwrapArgv(fixture.config, fixture.command),
              StatusIs(absl::StatusCode::kNotFound, HasSubstr("usr")));
}

// The rootfs is the only source of what the sandbox shows: a usr that is a
// link leading out of it would bind a host directory at /usr (the deciding
// review of the --rootfs slice;
// docs/plan/notes/lane-rootfs-wiring-2026-10-28.md section 6 lists what the
// host may supply, and /usr is not in it).
TEST(BuildBwrapArgvTest, RefusesARootfsWhoseUsrLeadsOutsideIt) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  ASSERT_OK_AND_ASSIGN(fixture.config.rootfs, MakeRootfs(fixture));
  std::string usr = absl::StrCat(fixture.config.rootfs, "/usr");
  ASSERT_THAT(syscalls::rmdir(usr), IsOk());
  ASSERT_THAT(syscalls::symlink(absl::StrCat(fixture.root, "/lanes"), usr),
              IsOk());
  EXPECT_THAT(BuildBwrapArgv(fixture.config, fixture.command),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       AllOf(HasSubstr("usr"), HasSubstr("outside"))));
}

// A link inside the rootfs is the rootfs's own business, and still shown.
TEST(BuildBwrapArgvTest, ARootfsWhoseUsrIsALinkWithinItIsBoundFromThere) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  ASSERT_OK_AND_ASSIGN(fixture.config.rootfs, MakeRootfs(fixture));
  std::string usr = absl::StrCat(fixture.config.rootfs, "/usr");
  std::string real = absl::StrCat(fixture.config.rootfs, "/usr.real");
  ASSERT_THAT(syscalls::rmdir(usr), IsOk());
  ASSERT_THAT(syscalls::mkdir(real, 0755), IsOk());
  ASSERT_THAT(syscalls::symlink("usr.real", usr), IsOk());
  std::vector<std::string> options = Options(fixture);
  EXPECT_GE(IndexOf(options, "--ro-bind", real, "/usr"), 0);
}

// --- --json_status_fd: bwrap.xml of bubblewrap 0.12.0, "--json-status-fd" ---

// Any inherited descriptor will do (3 or more); the text is what follows the
// option.
constexpr int kStatusFd = 7;

TEST(BuildBwrapArgvTest, TheJsonStatusDescriptorIsPassedToBubblewrap) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  EXPECT_EQ(IndexOfPair(Options(fixture), "--json-status-fd", "7"), -1);
  fixture.config.json_status_fd = kStatusFd;
  EXPECT_GE(IndexOfPair(Options(fixture), "--json-status-fd", "7"), 0);
  ASSERT_OK_AND_ASSIGN(fixture.config.rootfs, MakeRootfs(fixture));
  EXPECT_GE(IndexOfPair(Options(fixture), "--json-status-fd", "7"), 0);
}

// 0, 1 and 2 are the command's own input and output, and a negative number
// is no descriptor.
constexpr int kNoDescriptor = -1;

TEST(BuildBwrapArgvTest,
     RefusesAJsonStatusDescriptorThatIsStandardIoOrNegative) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  for (int fd : {kNoDescriptor, 0, 1, 2}) {
    fixture.config.json_status_fd = fd;
    EXPECT_THAT(BuildBwrapArgv(fixture.config, fixture.command),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         HasSubstr("json_status_fd")))
        << fd;
  }
}

// The devices of the sandbox are bubblewrap's own minimal /dev and the ones the
// caller lists: no device is named by the code (a KVM guest's /dev/kvm is
// listed by whoever wants it, like any other).
TEST(BuildBwrapArgvTest, NoDeviceIsBoundUnlessItIsListed) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  std::vector<std::string> options = Options(fixture);
  EXPECT_GE(IndexOfPair(options, "--dev", "/dev"), 0);
  EXPECT_THAT(options, Not(Contains("--dev-bind")));
  EXPECT_THAT(options, Not(Contains("--dev-bind-try")));
  EXPECT_THAT(options, Not(Contains("/dev/kvm")));
}

TEST(BuildBwrapArgvTest, AListedDeviceIsBoundAfterTheMinimalDev) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  fixture.config.devices = {"/dev/null", "/dev/zero"};
  std::vector<std::string> options = Options(fixture);
  int dev = IndexOfPair(options, "--dev", "/dev");
  int null = IndexOf(options, "--dev-bind", "/dev/null", "/dev/null");
  int zero = IndexOf(options, "--dev-bind", "/dev/zero", "/dev/zero");
  ASSERT_GE(dev, 0);
  // The strict `--dev-bind`: a listed device that is not there is an error
  // for the caller, who asked for it (bwrap.xml of bubblewrap 0.12.0:
  // "--dev-bind-try ... ignores non-existent SRC").
  EXPECT_GT(null, dev);
  EXPECT_GT(zero, null);
  EXPECT_THAT(options, Not(Contains("--dev-bind-try")));
}

TEST(BuildBwrapArgvTest, RefusesADeviceThatDoesNotExist) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  fixture.config.devices = {"/dev/lane_argv_no_such_device"};
  EXPECT_THAT(BuildBwrapArgv(fixture.config, fixture.command),
              StatusIs(absl::StatusCode::kNotFound, HasSubstr("device")));
}

TEST(BuildBwrapArgvTest, RefusesADeviceThatIsNotACharacterDevice) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  // A regular file and a directory, both below /dev (the guest's /dev is
  // writable, and the test is root there).
  std::string file = absl::StrCat("/dev/lane_argv_file.", syscalls::getpid());
  std::string dir = absl::StrCat("/dev/lane_argv_dir.", syscalls::getpid());
  ASSERT_THAT(MakeFile(file), IsOk());
  absl::Cleanup remove_file = [&] { (void)syscalls::unlink(file); };
  ASSERT_THAT(syscalls::mkdir(dir, 0755), IsOk());
  absl::Cleanup remove_dir = [&] { (void)syscalls::rmdir(dir); };
  for (const std::string &path : {file, dir}) {
    fixture.config.devices = {path};
    EXPECT_THAT(BuildBwrapArgv(fixture.config, fixture.command),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         HasSubstr("not a character device")))
        << path;
  }
}

TEST(BuildBwrapArgvTest, RefusesADevicePathThatIsUncleanOrOutsideDev) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  for (const std::string &path :
       {std::string("dev/null"), std::string("/dev//null"),
        std::string("/dev/../dev/null")}) {
    fixture.config.devices = {path};
    EXPECT_THAT(BuildBwrapArgv(fixture.config, fixture.command),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         HasSubstr("clean absolute path")))
        << path;
  }
  // Clean, and a character device, but not below /dev: it would be bound
  // where the sandbox's /dev is not.
  ASSERT_THAT(syscalls::symlink("/dev/null", absl::StrCat(fixture.root, "/n")),
              IsOk());
  fixture.config.devices = {absl::StrCat(fixture.root, "/n")};
  EXPECT_THAT(BuildBwrapArgv(fixture.config, fixture.command),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("/dev/")));
}

TEST(BuildBwrapArgvTest, HomeIsAnEmptyTmpfsBeforeAnythingIsBoundInIt) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  const Config &config = fixture.config;
  std::vector<std::string> options = Options(fixture);
  int tmpfs = IndexOfPair(options, "--tmpfs", config.home);
  int cache =
      IndexOf(options, "--bind", config.bazel_cache, config.bazel_cache);
  int lane = IndexOf(options, "--bind", config.lane, config.lane);
  ASSERT_GE(tmpfs, 0);
  ASSERT_GE(cache, 0);
  ASSERT_GE(lane, 0);
  EXPECT_LT(tmpfs, cache);
  EXPECT_LT(tmpfs, lane);
}

TEST(BuildBwrapArgvTest, ACredentialFileIsBoundReadOnlyOnlyWhenConfigured) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  std::string file = absl::StrCat(fixture.config.home, "/.credentials.json");
  ASSERT_THAT(MakeFile(file), IsOk());
  EXPECT_THAT(Options(fixture), Not(Contains(file)));
  fixture.config.credential_files = {file};
  std::vector<std::string> options = Options(fixture);
  int bound = IndexOf(options, "--ro-bind", file, file);
  ASSERT_GE(bound, 0);
  // After the tmpfs of HOME, or it would be hidden by it.
  EXPECT_GT(bound, IndexOfPair(options, "--tmpfs", fixture.config.home));
}

TEST(BuildBwrapArgvTest, TheEnvironmentIsHomeAPathAndTheNamesAskedFor) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  fixture.config.pass_environment = {"WANTED"};
  fixture.config.host_environment = {{"WANTED", "yes"}, {"UNWANTED", "no"}};
  std::vector<std::string> options = Options(fixture);
  EXPECT_GE(IndexOf(options, "--setenv", "WANTED", "yes"), 0);
  EXPECT_GE(IndexOf(options, "--setenv", "HOME", fixture.config.home), 0);
  EXPECT_GE(IndexOf(options, "--setenv", "PATH", "/usr/bin:/bin"), 0);
  EXPECT_THAT(options, Not(Contains("UNWANTED")));
  EXPECT_THAT(options, Not(Contains("no")));
}

// pass_environment is for values that are not secret: a value is one element
// of bubblewrap's argv, so any process that can read the monitor's
// /proc/PID/cmdline reads it, which is every local user unless /proc is
// mounted with hidepid=1 or more (proc(5): the default is hidepid=0, everybody
// may access all /proc/PID directories). This test is the documentation of
// that limit; a credential goes in as a file bound read-only, never as a
// variable.
TEST(BuildBwrapArgvTest, APassedValueIsInTheArgvSoItMustNotBeASecret) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  fixture.config.pass_environment = {"TOKEN_LIKE"};
  fixture.config.host_environment = {{"TOKEN_LIKE", "value-seen-in-cmdline"}};
  EXPECT_THAT(Options(fixture), Contains("value-seen-in-cmdline"));
}

TEST(BuildBwrapArgvTest, RefusesAnEnvironmentNameTheCallerLacks) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  fixture.config.pass_environment = {"MISSING"};
  EXPECT_THAT(BuildBwrapArgv(fixture.config, fixture.command),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       AllOf(HasSubstr("MISSING"), HasSubstr("is not set"))));
}

TEST(BuildBwrapArgvTest, RefusesAnEnvironmentNameThatIsEmptyOrHasAnEquals) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  fixture.config.host_environment = {{"", "x"}, {"A=B", "x"}};
  for (const std::string &name : {std::string(), std::string("A=B")}) {
    fixture.config.pass_environment = {name};
    // The name is refused for what it is, not as one the caller lacks: it
    // could not be set (bwrap.xml, --setenv VAR VALUE; environ(7): NAME=VALUE).
    EXPECT_THAT(BuildBwrapArgv(fixture.config, fixture.command),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         AllOf(HasSubstr("not a valid environment variable"),
                               Not(HasSubstr("is not set")))))
        << "name '" << name << "'";
  }
}

TEST(BuildBwrapArgvTest, RefusesNoCommand) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  EXPECT_THAT(
      BuildBwrapArgv(fixture.config, {}),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("command")));
}

TEST(BuildBwrapArgvTest, RefusesAPathThatIsNotCleanAndAbsolute) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  for (const std::string &bad :
       {std::string("lanes/lane-1"), std::string("/a/../b"),
        std::string("/a/./b"), std::string("/a//b"), std::string("/a/b/"),
        std::string("/"), std::string()}) {
    Config config = fixture.config;
    config.lane = bad;
    EXPECT_THAT(BuildBwrapArgv(config, fixture.command),
                StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("lane")))
        << "lane '" << bad << "'";
  }
}

TEST(BuildBwrapArgvTest, RefusesAHomeThatIsNotAnExistingDirectory) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  Config config = fixture.config;
  config.home = absl::StrCat(fixture.root, "/no_such_home");
  EXPECT_THAT(BuildBwrapArgv(config, fixture.command),
              StatusIs(absl::StatusCode::kNotFound, HasSubstr("home")));
  config.home = "relative/home";
  EXPECT_THAT(BuildBwrapArgv(config, fixture.command),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("home")));
}

TEST(BuildBwrapArgvTest, RefusesALaneThatWouldShowHome) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  for (const std::string &lane : {fixture.config.home, fixture.root}) {
    Config config = fixture.config;
    config.lane = lane;
    EXPECT_THAT(BuildBwrapArgv(config, fixture.command),
                StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("home")))
        << "lane " << lane;
  }
}

TEST(BuildBwrapArgvTest, RefusesACacheThatWouldShowHome) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  fixture.config.bazel_cache = fixture.root;
  EXPECT_THAT(BuildBwrapArgv(fixture.config, fixture.command),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("home")));
}

TEST(BuildBwrapArgvTest, RefusesALaneOrCacheThatIsNotADirectory) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  Config config = fixture.config;
  config.lane = absl::StrCat(fixture.root, "/lanes/missing");
  EXPECT_THAT(BuildBwrapArgv(config, fixture.command),
              StatusIs(absl::StatusCode::kNotFound, HasSubstr("lane")));
  config = fixture.config;
  config.bazel_cache = absl::StrCat(fixture.root, "/home/.cache/missing");
  EXPECT_THAT(BuildBwrapArgv(config, fixture.command),
              StatusIs(absl::StatusCode::kNotFound, HasSubstr("cache")));
  std::string file = absl::StrCat(fixture.root, "/lanes/file");
  ASSERT_THAT(MakeFile(file), IsOk());
  config = fixture.config;
  config.lane = file;
  EXPECT_THAT(
      BuildBwrapArgv(config, fixture.command),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("directory")));
}

TEST(BuildBwrapArgvTest, RefusesACredentialThatIsNotAnExistingFileBelowHome) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  std::string outside = absl::StrCat(fixture.root, "/outside");
  ASSERT_THAT(MakeFile(outside), IsOk());
  for (const std::string &bad :
       {std::string("credentials.json"), absl::StrCat(fixture.root, "/missing"),
        fixture.config.home, outside,
        absl::StrCat(fixture.config.home, "/missing")}) {
    Config config = fixture.config;
    config.credential_files = {bad};
    EXPECT_THAT(BuildBwrapArgv(config, fixture.command),
                StatusIs(testing::AnyOf(absl::StatusCode::kInvalidArgument,
                                        absl::StatusCode::kNotFound),
                         HasSubstr("credential")))
        << "credential '" << bad << "'";
  }
}

// --- Symbolic links: bubblewrap follows the source of a bind, so the checks
// must look at where the path leads, not at how it is spelled. ---------------

TEST(BuildBwrapArgvTest, RefusesALaneThatIsALinkToHomeOrAboveIt) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  std::string to_home = absl::StrCat(fixture.root, "/lanes/to-home");
  std::string to_root = absl::StrCat(fixture.root, "/lanes/to-root");
  ASSERT_THAT(syscalls::symlink(fixture.config.home, to_home), IsOk());
  ASSERT_THAT(syscalls::symlink(fixture.root, to_root), IsOk());
  for (const std::string &lane : {to_home, to_root}) {
    Config config = fixture.config;
    config.lane = lane;
    EXPECT_THAT(BuildBwrapArgv(config, fixture.command),
                StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("home")))
        << "lane " << lane;
  }
}

TEST(BuildBwrapArgvTest, RefusesACacheThatIsALinkToHomeOrAboveIt) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  std::string link = absl::StrCat(fixture.config.home, "/.cache/up");
  ASSERT_THAT(syscalls::symlink(fixture.root, link), IsOk());
  fixture.config.bazel_cache = link;
  EXPECT_THAT(BuildBwrapArgv(fixture.config, fixture.command),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("home")));
}

TEST(BuildBwrapArgvTest, RefusesALaneThatIsHomeUnderAnotherName) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  // HOME is given through a link, and the lane by the real name: lexically
  // two different paths, one directory.
  std::string home_link = absl::StrCat(fixture.root, "/home-link");
  ASSERT_THAT(syscalls::symlink(fixture.config.home, home_link), IsOk());
  Config config = fixture.config;
  config.lane = fixture.config.home;
  config.home = home_link;
  EXPECT_THAT(BuildBwrapArgv(config, fixture.command),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("home")));
}

TEST(BuildBwrapArgvTest, RefusesACredentialThatIsADirectory) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  std::string directory = absl::StrCat(fixture.config.home, "/.ssh");
  ASSERT_THAT(syscalls::mkdir(directory, 0755), IsOk());
  fixture.config.credential_files = {directory};
  EXPECT_THAT(BuildBwrapArgv(fixture.config, fixture.command),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("not a regular file")));
}

// A lane whose name is the beginning of HOME's, "/root/hom" for "/root/home",
// is not above HOME: containing is by directory, not by characters.
TEST(BuildBwrapArgvTest, ALaneThatOnlyBeginsLikeHomeIsAccepted) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  std::string sibling = absl::StrCat(fixture.root, "/hom");
  ASSERT_THAT(syscalls::mkdir(sibling, 0755), IsOk());
  fixture.config.lane = sibling;
  std::vector<std::string> options = Options(fixture);
  EXPECT_NE(IndexOf(options, "--bind", sibling, sibling), -1);
}

TEST(BuildBwrapArgvTest, ALaneThatIsALinkIsBoundByWhereItLeadsAtItsOwnPath) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  std::string link = absl::StrCat(fixture.root, "/lanes/lane-link");
  ASSERT_THAT(syscalls::symlink(fixture.config.lane, link), IsOk());
  fixture.config.lane = link;
  std::vector<std::string> options = Options(fixture);
  // The source is the real directory, so that a link swapped in later is not
  // followed by bubblewrap; the destination is the path the command is told
  // to work in.
  std::string real = absl::StrCat(fixture.root, "/lanes/lane-1");
  EXPECT_GE(IndexOf(options, "--bind", real, link), 0);
  EXPECT_THAT(options, Contains("--chdir"));
  EXPECT_THAT(options, Contains(link));
}

TEST(BuildBwrapArgvTest, RefusesACredentialLinkLeadingOutOfHome) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  std::string outside = absl::StrCat(fixture.root, "/outside");
  ASSERT_THAT(MakeFile(outside), IsOk());
  std::string link = absl::StrCat(fixture.config.home, "/.netrc");
  ASSERT_THAT(syscalls::symlink(outside, link), IsOk());
  // A link to a directory outside HOME, with the file below it by a name that
  // is below HOME.
  std::string dir = absl::StrCat(fixture.root, "/elsewhere");
  ASSERT_THAT(syscalls::mkdir(dir, 0755), IsOk());
  ASSERT_THAT(MakeFile(absl::StrCat(dir, "/token")), IsOk());
  std::string dir_link = absl::StrCat(fixture.config.home, "/dir-link");
  ASSERT_THAT(syscalls::symlink(dir, dir_link), IsOk());
  for (const std::string &bad : {link, absl::StrCat(dir_link, "/token")}) {
    Config config = fixture.config;
    config.credential_files = {bad};
    EXPECT_THAT(
        BuildBwrapArgv(config, fixture.command),
        StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("credential")))
        << "credential " << bad;
  }
}

TEST(BuildBwrapArgvTest, ACredentialLinkWithinHomeIsBoundByTheFileItLeadsTo) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  std::string target = absl::StrCat(fixture.config.home, "/.real-token");
  std::string link = absl::StrCat(fixture.config.home, "/.token");
  ASSERT_THAT(MakeFile(target), IsOk());
  ASSERT_THAT(syscalls::symlink(target, link), IsOk());
  fixture.config.credential_files = {link};
  std::vector<std::string> options = Options(fixture);
  EXPECT_GE(IndexOf(options, "--ro-bind", target, link), 0);
}

// --- The declared binds of the containment model besides the lane and the
// Bazel cache: the disk cache of .bazelrc:35 (read-write), the bazelisk
// download (read-only) and the host's gate slots (read-write), each at its own
// path (docs/plan/notes/lane-containment-model-2026-10-30.md, section 13) -----

// One of the three directories a Config may name besides the Bazel cache: the
// Config field (which is also the flag and the word in a refusal) and the bind
// the model declares for it.
struct Extra {
  std::string_view name;
  std::string Config::*field;
  std::string_view bind;
};

const Extra kExtras[] = {
    {.name = "disk_cache", .field = &Config::disk_cache, .bind = "--bind"},
    {.name = "bazelisk_cache",
     .field = &Config::bazelisk_cache,
     .bind = "--ro-bind"},
    {.name = "gate_slots", .field = &Config::gate_slots, .bind = "--bind"},
};

// A directory for `extra`, made, and set in the fixture's Config.
absl::StatusOr<std::string> SetExtra(Fixture &fixture, const Extra &extra) {
  std::string dir = absl::StrCat(fixture.root, "/", extra.name);
  RETURN_IF_ERROR(syscalls::mkdir(dir, 0755));
  fixture.config.*extra.field = dir;
  return dir;
}

TEST(BuildBwrapArgvTest, NoneOfTheExtraDirectoriesIsBoundUnlessConfigured) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  std::vector<std::string> options = Options(fixture);
  // The two read-write binds there have always been: the Bazel cache and the
  // lane.
  EXPECT_EQ(absl::c_count(options, "--bind"), 2);
  for (const Extra &extra : kExtras) {
    EXPECT_THAT(options, Not(Contains(HasSubstr(extra.name)))) << extra.name;
  }
}

// The Config's defaults are empty: the launcher program fills them in
// (lane_sandbox_launcher_test), and the library binds what it is given.
TEST(BuildBwrapArgvTest, TheExtraDirectoriesAreEmptyInADefaultConfig) {
  Config config;
  for (const Extra &extra : kExtras) {
    EXPECT_THAT(config.*extra.field, IsEmpty()) << extra.name;
  }
}

TEST(BuildBwrapArgvTest, EachExtraDirectoryIsBoundAtItsOwnPathWithItsMode) {
  for (bool with_rootfs : {false, true}) {
    for (const Extra &extra : kExtras) {
      ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
      if (with_rootfs) {
        ASSERT_OK_AND_ASSIGN(fixture.config.rootfs, MakeRootfs(fixture));
      }
      ASSERT_OK_AND_ASSIGN(std::string dir, SetExtra(fixture, extra));
      std::vector<std::string> options = Options(fixture);
      EXPECT_GE(IndexOf(options, extra.bind, dir, dir), 0)
          << extra.name << " rootfs=" << with_rootfs;
      // Not the other mode as well: a read-only directory that is also bound
      // read-write would be writable.
      std::string_view other = extra.bind == "--bind" ? "--ro-bind" : "--bind";
      EXPECT_EQ(IndexOf(options, other, dir, dir), -1)
          << extra.name << " rootfs=" << with_rootfs;
    }
  }
}

// The gate slots are below /tmp, which --tmpfs /tmp makes empty; the caches are
// below HOME, which --tmpfs HOME makes empty. A bind made before either tmpfs
// is hidden by it, and a lane whose slots are hidden counts its own gate slots
// apart from the host's (F309, the model's private_gate_slots).
TEST(BuildBwrapArgvTest, TheExtraBindsComeAfterTheTmpfsOfTmpAndOfHome) {
  for (bool with_rootfs : {false, true}) {
    ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
    if (with_rootfs) {
      ASSERT_OK_AND_ASSIGN(fixture.config.rootfs, MakeRootfs(fixture));
    }
    std::vector<std::string> dirs;
    for (const Extra &extra : kExtras) {
      ASSERT_OK_AND_ASSIGN(std::string dir, SetExtra(fixture, extra));
      dirs.push_back(dir);
    }
    std::vector<std::string> options = Options(fixture);
    int tmp = IndexOfPair(options, "--tmpfs", "/tmp");
    int home = IndexOfPair(options, "--tmpfs", fixture.config.home);
    ASSERT_GE(tmp, 0);
    ASSERT_GE(home, 0);
    for (size_t i = 0; i < dirs.size(); ++i) {
      int bound = IndexOf(options, kExtras[i].bind, dirs[i], dirs[i]);
      EXPECT_GT(bound, tmp) << kExtras[i].name << " rootfs=" << with_rootfs;
      EXPECT_GT(bound, home) << kExtras[i].name << " rootfs=" << with_rootfs;
    }
  }
}

TEST(BuildBwrapArgvTest, RefusesAnExtraDirectoryThatWouldShowHome) {
  for (const Extra &extra : kExtras) {
    ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
    // HOME itself, and the directory above it.
    for (const std::string &dir : {fixture.config.home, fixture.root}) {
      fixture.config.*extra.field = dir;
      EXPECT_THAT(BuildBwrapArgv(fixture.config, fixture.command),
                  StatusIs(absl::StatusCode::kInvalidArgument,
                           AllOf(HasSubstr(extra.name), HasSubstr("home"))))
          << extra.name << " " << dir;
    }
  }
}

TEST(BuildBwrapArgvTest, RefusesAnExtraDirectoryThatIsNotAnExistingDirectory) {
  for (const Extra &extra : kExtras) {
    ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
    fixture.config.*extra.field = absl::StrCat(fixture.root, "/missing");
    EXPECT_THAT(BuildBwrapArgv(fixture.config, fixture.command),
                StatusIs(absl::StatusCode::kNotFound, HasSubstr(extra.name)))
        << extra.name;
    std::string file = absl::StrCat(fixture.root, "/a-file");
    ASSERT_THAT(MakeFile(file), IsOk());
    fixture.config.*extra.field = file;
    EXPECT_THAT(BuildBwrapArgv(fixture.config, fixture.command),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         AllOf(HasSubstr(extra.name), HasSubstr("directory"))))
        << extra.name;
    fixture.config.*extra.field = "relative/dir";
    EXPECT_THAT(
        BuildBwrapArgv(fixture.config, fixture.command),
        StatusIs(absl::StatusCode::kInvalidArgument,
                 AllOf(HasSubstr(extra.name), HasSubstr("clean absolute"))))
        << extra.name;
  }
}

// A link is followed as bubblewrap follows it: the source is where it leads,
// the destination the path the command is told (as for the lane).
TEST(BuildBwrapArgvTest, AnExtraDirectoryThatIsALinkIsBoundByWhereItLeads) {
  for (const Extra &extra : kExtras) {
    ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
    ASSERT_OK_AND_ASSIGN(std::string real, SetExtra(fixture, extra));
    std::string link = absl::StrCat(fixture.root, "/link-to-", extra.name);
    ASSERT_THAT(syscalls::symlink(real, link), IsOk());
    fixture.config.*extra.field = link;
    EXPECT_GE(IndexOf(Options(fixture), extra.bind, real, link), 0)
        << extra.name;
  }
}

}  // namespace
}  // namespace dcfs::lane_sandbox
