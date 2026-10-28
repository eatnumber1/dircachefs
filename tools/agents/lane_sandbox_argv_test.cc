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
  EXPECT_GE(IndexOf(options, "--ro-bind", "/usr", "/usr"), 0);
  // Nothing of HOME is bound but the cache and what was asked for.
  EXPECT_EQ(IndexOf(options, "--bind", config.home, config.home), -1);
  EXPECT_EQ(IndexOf(options, "--ro-bind", config.home, config.home), -1);
}

TEST(BuildBwrapArgvTest, DevKvmIsBoundWhenTheHostHasIt) {
  ASSERT_OK_AND_ASSIGN(Fixture fixture, MakeFixture());
  std::vector<std::string> options = Options(fixture);
  // `-try`: a host without /dev/kvm (the QEMU guests of this repository have
  // none) still gets a sandbox; the strict `--dev-bind` makes bubblewrap exit
  // with "Can't find source path /dev/kvm" (bubblewrap.c, the source of a
  // bind mount must exist).
  EXPECT_GE(IndexOf(options, "--dev-bind-try", "/dev/kvm", "/dev/kvm"), 0);
  EXPECT_THAT(options, Not(Contains("--dev-bind")));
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

}  // namespace
}  // namespace dcfs::lane_sandbox
