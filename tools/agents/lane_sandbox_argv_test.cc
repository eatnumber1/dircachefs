// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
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

// --- The host's root filesystem, read-only: the trimmed lane-containment
// model, docs/plan/notes/lane-containment-model-2026-10-30.md sections 3 and
// 13 ---

// One `--ro-bind / /` shows the host's /usr, /bin, /lib, /etc and the rest;
// the launcher no longer binds a directory or a link of it.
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

// F663: /run is a tmpfs over the host's, so none of its sockets (Docker, the
// D-Bus buses, systemd) is reachable, and only the resolver's stub file that
// /etc/resolv.conf links to is bound back, read-only, after it.
TEST(BuildBwrapArgvTest, RunIsEmptyExceptTheResolversStubFile) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  std::vector<std::string> options = Options(fixture);
  int root = IndexOf(options, "--ro-bind", "/", "/");
  int run = IndexOfPair(options, "--tmpfs", "/run");
  int stub =
      IndexOf(options, "--ro-bind-try", "/run/systemd/resolve/stub-resolv.conf",
              "/run/systemd/resolve/stub-resolv.conf");
  ASSERT_GE(root, 0);
  ASSERT_GE(run, 0);
  ASSERT_GE(stub, 0);
  EXPECT_LT(root, run);
  EXPECT_LT(run, stub);
  for (std::string_view socket :
       {"/run/docker.sock", "/var/run/docker.sock", "/run/dbus",
        "/run/systemd/private", "/run/user"}) {
    EXPECT_EQ(IndexOf(options, "--bind", socket, socket), -1) << socket;
    EXPECT_EQ(IndexOf(options, "--ro-bind", socket, socket), -1) << socket;
  }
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
      EXPECT_GE(static_cast<int>(i), root)
          << options[i] << " " << options[i + 1];
    }
  }
}

TEST(BuildBwrapArgvTest, PathIsTheHostsUsrBinAndBin) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  EXPECT_GE(IndexOf(Options(fixture), "--setenv", "PATH", "/usr/bin:/bin"), 0);
}

// The cgroup v2 files of the host (a lane's Bazel reads them), read-only, when
// the host has them.
TEST(BuildBwrapArgvTest, TheCgroupFilesAreBoundReadOnlyWhenTheHostHasThem) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  EXPECT_GE(IndexOf(Options(fixture), "--ro-bind-try", "/sys/fs/cgroup",
                    "/sys/fs/cgroup"),
            0);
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

// Every command inside has DCFS_IN_LANE_SANDBOX=1, so that a foreman.py run
// inside a lane knows it is (it runs its workers in the sandbox it is in), and
// a caller cannot pass another value: the mark comes after the passed names,
// and bubblewrap applies its --setenv options in order (the last one wins).
TEST(BuildBwrapArgvTest, TheCommandIsMarkedAsInsideALaneSandbox) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  EXPECT_GE(IndexOf(Options(fixture), "--setenv", "DCFS_IN_LANE_SANDBOX", "1"),
            0);
  fixture.config.pass_environment = {"DCFS_IN_LANE_SANDBOX"};
  fixture.config.host_environment = {{"DCFS_IN_LANE_SANDBOX", "0"}};
  std::vector<std::string> options = Options(fixture);
  EXPECT_GT(IndexOf(options, "--setenv", "DCFS_IN_LANE_SANDBOX", "1"),
            IndexOf(options, "--setenv", "DCFS_IN_LANE_SANDBOX", "0"));
}

// A caller that passes PATH gives the command its own PATH instead of
// /usr/bin:/bin (foreman passes the user's, whose CLI directories it binds),
// and PATH is set once.
TEST(BuildBwrapArgvTest, APassedPathReplacesTheDefaultPath) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  fixture.config.pass_environment = {"PATH"};
  fixture.config.host_environment = {{"PATH", "/opt/cli/bin:/usr/bin"}};
  std::vector<std::string> options = Options(fixture);
  EXPECT_GE(IndexOf(options, "--setenv", "PATH", "/opt/cli/bin:/usr/bin"), 0);
  EXPECT_EQ(absl::c_count(options, "PATH"), 1);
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
// Bazel cache: the disk cache of .bazelrc's --disk_cache (read-write), the
// bazelisk download (read-only) and the host's gate slots (read-write), each at
// its own path (docs/plan/notes/lane-containment-model-2026-10-30.md, section
// 13) -----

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
  for (const Extra &extra : kExtras) {
    ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
    ASSERT_OK_AND_ASSIGN(std::string dir, SetExtra(fixture, extra));
    std::vector<std::string> options = Options(fixture);
    EXPECT_GE(IndexOf(options, extra.bind, dir, dir), 0) << extra.name;
    // Not the other mode as well: a read-only directory that is also bound
    // read-write would be writable.
    std::string_view other = extra.bind == "--bind" ? "--ro-bind" : "--bind";
    EXPECT_EQ(IndexOf(options, other, dir, dir), -1) << extra.name;
  }
}

// The gate slots are below /tmp, which --tmpfs /tmp makes empty; the caches are
// below HOME, which --tmpfs HOME makes empty. A bind made before either tmpfs
// is hidden by it, and a lane whose slots are hidden counts its own gate slots
// apart from the host's (F309, the model's private_gate_slots).
TEST(BuildBwrapArgvTest, TheExtraBindsComeAfterTheTmpfsOfTmpAndOfHome) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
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
    EXPECT_GT(bound, tmp) << kExtras[i].name;
    EXPECT_GT(bound, home) << kExtras[i].name;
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

struct DirectoryList {
  std::string_view name;
  std::vector<std::string> Config::*field;
  std::string_view bind;
};

const DirectoryList kDirectoryLists[] = {
    {.name = "ro_dirs", .field = &Config::ro_dirs, .bind = "--ro-bind"},
    {.name = "rw_dirs", .field = &Config::rw_dirs, .bind = "--bind"},
};

TEST(BuildBwrapArgvTest, DirectoryListsDefaultToEmptyAndLeaveArgvUnchanged) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  EXPECT_THAT(fixture.config.ro_dirs, IsEmpty());
  EXPECT_THAT(fixture.config.rw_dirs, IsEmpty());
  std::vector<std::string> before = Options(fixture);
  fixture.config.ro_dirs = {};
  fixture.config.rw_dirs = {};
  EXPECT_EQ(Options(fixture), before);
  EXPECT_EQ(absl::c_count(before, "--bind"), 2);
  EXPECT_EQ(absl::c_count(before, "--ro-bind"), 1);
}

TEST(BuildBwrapArgvTest, DirectoryListsOverlayHomeBeforeLaneAndBeforeSlots) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  Config &config = fixture.config;
  std::string parent = absl::StrCat(fixture.root, "/lanes");
  std::string ro_home = absl::StrCat(config.home, "/.config");
  ASSERT_THAT(syscalls::mkdir(ro_home, 0755), IsOk());
  std::string credential = absl::StrCat(config.home, "/token");
  ASSERT_THAT(MakeFile(credential), IsOk());
  config.credential_files = {credential};
  config.ro_dirs = {parent, ro_home};
  config.rw_dirs = {absl::StrCat(fixture.root, "/sessions"),
                    absl::StrCat(fixture.root, "/output")};
  for (const std::string &dir : config.rw_dirs) {
    ASSERT_THAT(syscalls::mkdir(dir, 0755), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(std::string slots, SetExtra(fixture, kExtras[2]));
  std::vector<std::string> options = Options(fixture);
  int previous = IndexOfPair(options, "--tmpfs", config.home);
  ASSERT_GE(previous, 0);
  for (const std::string &dir : config.ro_dirs) {
    int bound = IndexOf(options, "--ro-bind", dir, dir);
    EXPECT_GT(bound, previous);
    previous = bound;
  }
  int cache =
      IndexOf(options, "--bind", config.bazel_cache, config.bazel_cache);
  int lane = IndexOf(options, "--bind", config.lane, config.lane);
  int token = IndexOf(options, "--ro-bind", credential, credential);
  EXPECT_GT(cache, previous);
  EXPECT_GT(lane, previous);
  EXPECT_GT(token, lane);
  previous = token;
  for (const std::string &dir : config.rw_dirs) {
    int bound = IndexOf(options, "--bind", dir, dir);
    EXPECT_GT(bound, previous);
    previous = bound;
  }
  EXPECT_GT(IndexOf(options, "--bind", slots, slots), previous);
}

TEST(BuildBwrapArgvTest, DirectoryListSourcesAreResolvedAndDestinationsGiven) {
  for (const DirectoryList &list : kDirectoryLists) {
    ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
    // Not the lane: a lane that is a read-only directory is refused.
    std::string target = absl::StrCat(fixture.root, "/target");
    ASSERT_THAT(syscalls::mkdir(target, 0755), IsOk());
    std::string link = absl::StrCat(fixture.root, "/alias");
    ASSERT_THAT(syscalls::symlink(target, link), IsOk());
    fixture.config.*list.field = {link};
    EXPECT_GE(IndexOf(Options(fixture), list.bind, target, link), 0);
  }
}

TEST(BuildBwrapArgvTest, DirectoryListsRefuseEveryInvalidBoundDirectory) {
  for (const DirectoryList &list : kDirectoryLists) {
    ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
    std::string file = absl::StrCat(fixture.root, "/file");
    ASSERT_THAT(MakeFile(file), IsOk());
    std::string link = absl::StrCat(fixture.root, "/home-alias");
    ASSERT_THAT(syscalls::symlink(fixture.config.home, link), IsOk());
    for (const std::string &bad :
         {std::string(), std::string("relative"), std::string("/"),
          std::string("/a//b"), std::string("/a/./b"), std::string("/a/../b"),
          fixture.config.lane + "/", file, fixture.config.home, fixture.root,
          link}) {
      fixture.config.*list.field = {bad};
      EXPECT_THAT(
          BuildBwrapArgv(fixture.config, fixture.command),
          StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr(list.name)))
          << bad;
    }
    fixture.config.*list.field = {fixture.root + "/missing"};
    EXPECT_THAT(BuildBwrapArgv(fixture.config, fixture.command),
                StatusIs(absl::StatusCode::kNotFound, HasSubstr(list.name)));
  }
}

TEST(BuildBwrapArgvTest, DuplicateDirectoriesAndResolvedAliasesAreRefused) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  std::string dir = fixture.config.lane;
  std::string alias = absl::StrCat(fixture.root, "/alias");
  ASSERT_THAT(syscalls::symlink(dir, alias), IsOk());
  for (const std::string &other : {dir, alias}) {
    for (const DirectoryList &list : kDirectoryLists) {
      Config config = fixture.config;
      config.*list.field = {dir, other};
      EXPECT_THAT(BuildBwrapArgv(config, fixture.command),
                  StatusIs(absl::StatusCode::kInvalidArgument,
                           AllOf(HasSubstr(absl::StrCat(list.name, " '")),
                                 HasSubstr("duplicate"))));
    }
    Config config = fixture.config;
    config.ro_dirs = {dir};
    config.rw_dirs = {other};
    EXPECT_THAT(BuildBwrapArgv(config, fixture.command),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         AllOf(HasSubstr("rw_dirs '"), HasSubstr("duplicate"),
                               Not(HasSubstr("--rw_dirs")))));
  }
}

// Deploy note, item 8. The rw_dirs are bound after the ro_dirs, so a
// writable directory in a read-only one would be writable over it, and one
// that holds a read-only one would cover it. The lane is bound between them
// and is writable, so a writable directory in the lane (a run's .review) is
// the one exception.
TEST(BuildBwrapArgvTest, RefusesAWritableDirectoryInOrAboveAReadOnlyOne) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  Config &config = fixture.config;
  std::string data = absl::StrCat(fixture.root, "/data");
  std::string checkout = absl::StrCat(data, "/checkout");
  std::string below = absl::StrCat(checkout, "/out");
  std::string other_lane = absl::StrCat(fixture.root, "/lanes/lane-2");
  for (const std::string &dir : {data, checkout, below, other_lane}) {
    ASSERT_THAT(syscalls::mkdir(dir, 0755), IsOk());
  }
  config.ro_dirs = {checkout, absl::StrCat(fixture.root, "/lanes")};
  for (const std::string &writable : {below, other_lane, data}) {
    config.rw_dirs = {writable};
    EXPECT_THAT(
        BuildBwrapArgv(config, fixture.command),
        StatusIs(absl::StatusCode::kInvalidArgument,
                 AllOf(HasSubstr(absl::StrCat("rw_dirs '", writable, "'")),
                       HasSubstr("read-only"))))
        << writable;
  }
}

TEST(BuildBwrapArgvTest, AWritableDirectoryInTheLaneIsAllowedInAReadOnlyOne) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  Config &config = fixture.config;
  std::string output = absl::StrCat(config.lane, "/.review");
  std::string other_lane = absl::StrCat(fixture.root, "/lanes/lane-2");
  std::string outside_output = absl::StrCat(other_lane, "/.review");
  ASSERT_THAT(syscalls::mkdir(output, 0755), IsOk());
  ASSERT_THAT(syscalls::mkdir(other_lane, 0755), IsOk());
  ASSERT_THAT(syscalls::mkdir(outside_output, 0755), IsOk());
  config.ro_dirs = {absl::StrCat(fixture.root, "/lanes")};

  // Outside the lane: refused because it lies in read-only /lanes.
  config.rw_dirs = {outside_output};
  EXPECT_THAT(
      BuildBwrapArgv(config, fixture.command),
      StatusIs(absl::StatusCode::kInvalidArgument,
               AllOf(HasSubstr(absl::StrCat("rw_dirs '", outside_output, "'")),
                     HasSubstr("read-only"))));

  // In the lane: allowed despite lying in read-only /lanes.
  config.rw_dirs = {output};
  EXPECT_THAT(BuildBwrapArgv(config, fixture.command), IsOk());
  std::vector<std::string> options = Options(fixture);
  EXPECT_GT(IndexOf(options, "--bind", output, output),
            IndexOf(options, "--bind", config.lane, config.lane));
}

// Deploy note, item 14. The lane is bound read-write after
// the ro_dirs, so a lane that is a read-only directory, or holds one, makes it
// writable: a lane equal to the main checkout gets a writable main. Both the
// destinations as named and the directories they lead to are checked. A lane
// that lies in a read-only directory (its lanes/) is the layout, and allowed.
TEST(BuildBwrapArgvTest, RefusesALaneThatIsOrHoldsAReadOnlyDirectory) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  std::string lane = fixture.config.lane;
  std::string inside = absl::StrCat(lane, "/main");
  std::string lane_link = absl::StrCat(fixture.root, "/lane-link");
  std::string inside_link = absl::StrCat(fixture.root, "/main-link");
  // Named in the lane, leading out of it: the lane's bind covers the
  // destination.
  std::string outside = absl::StrCat(fixture.root, "/outside");
  std::string link_in_lane = absl::StrCat(lane, "/outside-link");
  ASSERT_THAT(syscalls::mkdir(inside, 0755), IsOk());
  ASSERT_THAT(syscalls::mkdir(outside, 0755), IsOk());
  ASSERT_THAT(syscalls::symlink(lane, lane_link), IsOk());
  ASSERT_THAT(syscalls::symlink(inside, inside_link), IsOk());
  ASSERT_THAT(syscalls::symlink(outside, link_in_lane), IsOk());
  struct Case {
    std::string lane;
    std::vector<std::string> ro_dirs;
  };
  for (const Case &c : {
           Case{.lane = lane, .ro_dirs = {lane}},
           Case{.lane = lane, .ro_dirs = {inside}},
           Case{.lane = lane_link, .ro_dirs = {lane}},
           Case{.lane = lane_link, .ro_dirs = {inside}},
           Case{.lane = lane, .ro_dirs = {inside_link}},
           Case{.lane = lane, .ro_dirs = {link_in_lane}},
       }) {
    Config config = fixture.config;
    config.lane = c.lane;
    config.ro_dirs = c.ro_dirs;
    EXPECT_THAT(BuildBwrapArgv(config, fixture.command),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         AllOf(HasSubstr(absl::StrCat("lane '", c.lane, "'")),
                               HasSubstr("read-only directory"))))
        << c.lane << " " << c.ro_dirs[0];
  }
  Config config = fixture.config;
  config.ro_dirs = {absl::StrCat(fixture.root, "/lanes")};
  EXPECT_THAT(BuildBwrapArgv(config, fixture.command), IsOk());
}

// The lane named by a link that lies in a read-only directory (its lanes/) but
// leads out of it: a writable directory named below the link is in the lane as
// named, though not as resolved, so it is allowed like one in the lane.
TEST(BuildBwrapArgvTest,
     AWritableDirectoryNamedInALaneLinkIsAllowedInAReadOnlyOne) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  Config &config = fixture.config;
  std::string lanes = absl::StrCat(fixture.root, "/lanes");
  std::string real_lane = absl::StrCat(fixture.root, "/real-lane");
  std::string output = absl::StrCat(real_lane, "/.review");
  std::string lane_link = absl::StrCat(lanes, "/lane-link");
  std::string output_named = absl::StrCat(lane_link, "/.review");
  ASSERT_THAT(syscalls::mkdir(real_lane, 0755), IsOk());
  ASSERT_THAT(syscalls::mkdir(output, 0755), IsOk());
  ASSERT_THAT(syscalls::symlink(real_lane, lane_link), IsOk());
  config.lane = lane_link;
  config.ro_dirs = {lanes};

  config.rw_dirs = {output_named};
  EXPECT_THAT(BuildBwrapArgv(config, fixture.command), IsOk());
  EXPECT_GE(IndexOf(Options(fixture), "--bind", output, output_named), 0);

  // Another directory of lanes/, named by a link of its own, is not the lane.
  std::string other = absl::StrCat(fixture.root, "/other");
  std::string other_link = absl::StrCat(lanes, "/other-link");
  ASSERT_THAT(syscalls::mkdir(other, 0755), IsOk());
  ASSERT_THAT(syscalls::symlink(other, other_link), IsOk());
  config.rw_dirs = {other_link};
  EXPECT_THAT(
      BuildBwrapArgv(config, fixture.command),
      StatusIs(absl::StatusCode::kInvalidArgument,
               AllOf(HasSubstr(absl::StrCat("rw_dirs '", other_link, "'")),
                     HasSubstr("read-only"))));
}

// A link outside every read-only directory that leads outside them too.
TEST(BuildBwrapArgvTest, AWritableLinkAwayFromEveryReadOnlyDirectoryIsAllowed) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  Config &config = fixture.config;
  std::string checkout = absl::StrCat(fixture.root, "/checkout");
  std::string target = absl::StrCat(fixture.root, "/target");
  std::string link = absl::StrCat(fixture.root, "/alias");
  ASSERT_THAT(syscalls::mkdir(checkout, 0755), IsOk());
  ASSERT_THAT(syscalls::mkdir(target, 0755), IsOk());
  ASSERT_THAT(syscalls::symlink(target, link), IsOk());
  config.ro_dirs = {checkout};
  config.rw_dirs = {link};
  EXPECT_THAT(BuildBwrapArgv(config, fixture.command), IsOk());
  EXPECT_GE(IndexOf(Options(fixture), "--bind", target, link), 0);
}

TEST(BuildBwrapArgvTest,
     RefusesSymlinkedWritableDirectoryWhoseDestinationLiesInReadOnlyOne) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  Config &config = fixture.config;
  std::string checkout = absl::StrCat(fixture.root, "/checkout");
  std::string outside = absl::StrCat(fixture.root, "/outside");
  std::string symlink_in_ro = absl::StrCat(checkout, "/link");
  ASSERT_THAT(syscalls::mkdir(checkout, 0755), IsOk());
  ASSERT_THAT(syscalls::mkdir(outside, 0755), IsOk());
  ASSERT_THAT(syscalls::symlink(outside, symlink_in_ro), IsOk());
  config.ro_dirs = {checkout};
  config.rw_dirs = {symlink_in_ro};
  EXPECT_THAT(
      BuildBwrapArgv(config, fixture.command),
      StatusIs(absl::StatusCode::kInvalidArgument,
               AllOf(HasSubstr(absl::StrCat("rw_dirs '", symlink_in_ro, "'")),
                     HasSubstr("read-only"))));
}

TEST(BuildBwrapArgvTest,
     RefusesBazelCacheDiskCacheAndGateSlotsInReadOnlyDirectory) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  Config &config = fixture.config;
  std::string checkout = absl::StrCat(fixture.root, "/checkout");
  std::string cache_in_ro = absl::StrCat(checkout, "/cache");
  ASSERT_THAT(syscalls::mkdir(checkout, 0755), IsOk());
  ASSERT_THAT(syscalls::mkdir(cache_in_ro, 0755), IsOk());
  config.ro_dirs = {checkout};

  Config b_config = config;
  b_config.bazel_cache = cache_in_ro;
  EXPECT_THAT(
      BuildBwrapArgv(b_config, fixture.command),
      StatusIs(absl::StatusCode::kInvalidArgument,
               AllOf(HasSubstr("bazel_cache"), HasSubstr("read-only"))));

  Config d_config = config;
  d_config.disk_cache = cache_in_ro;
  EXPECT_THAT(BuildBwrapArgv(d_config, fixture.command),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       AllOf(HasSubstr("disk_cache"), HasSubstr("read-only"))));

  Config g_config = config;
  g_config.gate_slots = cache_in_ro;
  EXPECT_THAT(BuildBwrapArgv(g_config, fixture.command),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       AllOf(HasSubstr("gate_slots"), HasSubstr("read-only"))));
}

TEST(BuildBwrapArgvTest, RefusesAWritableDirectoryInOrAboveTheSpoolRoot) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  Config &config = fixture.config;
  std::string data = absl::StrCat(fixture.root, "/data");
  std::string spool = absl::StrCat(data, "/spool");
  std::string inside = absl::StrCat(spool, "/answers");
  ASSERT_THAT(syscalls::mkdir(data, 0755), IsOk());
  ASSERT_THAT(syscalls::mkdir(spool, 0755), IsOk());
  ASSERT_THAT(syscalls::mkdir(inside, 0755), IsOk());
  config.spool_root = spool;
  for (const std::string &rw : {spool, inside, data}) {
    config.rw_dirs = {rw};
    EXPECT_THAT(BuildBwrapArgv(config, fixture.command),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         AllOf(HasSubstr(absl::StrCat("rw_dirs '", rw, "'")),
                               HasSubstr("spool"))))
        << rw;
  }
}

// The three directories besides rw_dirs that are bound writable and that must
// not be the spool either.
struct SpoolBound {
  std::string_view name;
  std::string Config::*field;
};

const SpoolBound kSpoolBound[] = {
    {.name = "bazel_cache", .field = &Config::bazel_cache},
    {.name = "disk_cache", .field = &Config::disk_cache},
    {.name = "gate_slots", .field = &Config::gate_slots},
};

TEST(BuildBwrapArgvTest, RefusesASpoolRootThatIsNotCleanAndAbsolute) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  for (std::string_view spool : {"relative/spool", "/a/../spool", "/a//b"}) {
    fixture.config.spool_root = std::string(spool);
    EXPECT_THAT(
        BuildBwrapArgv(fixture.config, fixture.command),
        StatusIs(absl::StatusCode::kInvalidArgument,
                 AllOf(HasSubstr("spool_root"), HasSubstr("clean absolute"))))
        << spool;
  }
}

TEST(BuildBwrapArgvTest, RefusesACacheOrSlotsInOrAboveTheSpoolRoot) {
  for (const SpoolBound &bound : kSpoolBound) {
    ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
    std::string data = absl::StrCat(fixture.root, "/data");
    std::string spool = absl::StrCat(data, "/spool");
    std::string inside = absl::StrCat(spool, "/inner");
    for (const std::string &dir : {data, spool, inside}) {
      ASSERT_THAT(syscalls::mkdir(dir, 0755), IsOk());
    }
    fixture.config.spool_root = spool;
    for (const std::string &dir : {spool, inside, data}) {
      fixture.config.*bound.field = dir;
      EXPECT_THAT(
          BuildBwrapArgv(fixture.config, fixture.command),
          StatusIs(absl::StatusCode::kInvalidArgument,
                   AllOf(HasSubstr(absl::StrCat(bound.name, " '", dir, "'")),
                         HasSubstr("spool"))))
          << bound.name << " " << dir;
    }
  }
}

// The spool root is named through a link, and does not exist, so it is not
// resolved: a writable directory named above it is refused as named.
TEST(BuildBwrapArgvTest, RefusesALinkAboveASpoolRootThatDoesNotExist) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  std::string real = absl::StrCat(fixture.root, "/real");
  std::string link = absl::StrCat(fixture.root, "/link");
  ASSERT_THAT(syscalls::mkdir(real, 0755), IsOk());
  ASSERT_THAT(syscalls::symlink(real, link), IsOk());
  fixture.config.spool_root = absl::StrCat(link, "/spool");
  fixture.config.rw_dirs = {link};
  EXPECT_THAT(BuildBwrapArgv(fixture.config, fixture.command),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       AllOf(HasSubstr(absl::StrCat("rw_dirs '", link, "'")),
                             HasSubstr("spool"))));
}

// The spool root is named through a link that exists: a writable directory
// named below it, which is a link out of the spool, is still named in it.
TEST(BuildBwrapArgvTest, RefusesALinkNamedInASpoolRootNamedByALink) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  std::string real = absl::StrCat(fixture.root, "/real");
  std::string real_spool = absl::StrCat(real, "/spool");
  std::string outside = absl::StrCat(fixture.root, "/outside");
  std::string link = absl::StrCat(fixture.root, "/link");
  std::string named = absl::StrCat(link, "/spool/sub");
  for (const std::string &dir : {real, real_spool, outside}) {
    ASSERT_THAT(syscalls::mkdir(dir, 0755), IsOk());
  }
  ASSERT_THAT(syscalls::symlink(outside, absl::StrCat(real_spool, "/sub")),
              IsOk());
  ASSERT_THAT(syscalls::symlink(real, link), IsOk());
  fixture.config.spool_root = absl::StrCat(link, "/spool");
  fixture.config.rw_dirs = {named};
  EXPECT_THAT(BuildBwrapArgv(fixture.config, fixture.command),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       AllOf(HasSubstr(absl::StrCat("rw_dirs '", named, "'")),
                             HasSubstr("lies in the merge spool"))));
}

TEST(BuildBwrapArgvTest, AllowsWritableDirectoriesAwayFromTheSpoolRoot) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  Config &config = fixture.config;
  config.spool_root = absl::StrCat(fixture.root, "/spool");
  ASSERT_THAT(syscalls::mkdir(config.spool_root, 0755), IsOk());
  // Only the lane and the Bazel cache, no optional directory.
  EXPECT_THAT(BuildBwrapArgv(config, fixture.command), IsOk());
  // The optional directories too, and a root that does not exist.
  for (const Extra &extra : kExtras) {
    ASSERT_THAT(SetExtra(fixture, extra), IsOk());
  }
  EXPECT_THAT(BuildBwrapArgv(config, fixture.command), IsOk());
  config.spool_root = absl::StrCat(fixture.root, "/no-spool");
  EXPECT_THAT(BuildBwrapArgv(config, fixture.command), IsOk());
}

}  // namespace
}  // namespace dcfs::lane_sandbox
