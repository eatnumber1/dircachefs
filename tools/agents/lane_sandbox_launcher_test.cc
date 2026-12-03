// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// lane_sandbox_launcher as a program (lane_sandbox_main.cc): its flags, its
// exit codes, and that it becomes bubblewrap. The bubblewrap here is a shell
// script that prints what it was run with, so these tests need no namespace;
// tools/agents/lane_sandbox_guest_test.cc runs the real one.

#include <fcntl.h>
// include-cleaner looks for setenv(3), unsetenv(3) and the W* macros in
// <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): they are defined there.
#include <stdlib.h>
#include <unistd.h>

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/subprocess.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/agents/lane_sandbox.h"
#include "tools/agents/lane_sandbox_pinned.h"

namespace dcfs::lane_sandbox {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::ElementsAreArray;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::Optional;

// The variable whose entry the test cuts at the '='.
constexpr char kBareName[] = "LANE_SANDBOX_TEST_BARE_ENTRY";
constexpr size_t kBareNameLength = sizeof(kBareName) - 1;

constexpr char kLauncher[] = "/test/data/lane_sandbox_launcher_static";

// The bubblewrap of these tests: it prints its parent's PID and each argument
// (the arguments are what the launcher built), then exits with the status the
// test put in the environment.
constexpr char kFakeBwrap[] = R"sh(#!/bin/sh
printf 'parent=%s\n' "$PPID"
printf 'profile=%s\n' "$LLVM_PROFILE_FILE"
for arg in "$@"; do printf 'arg=%s\n' "$arg"; done
exit "${FAKE_BWRAP_EXIT:-0}"
)sh";

constexpr mode_t kDirectoryMode = 0755;
constexpr mode_t kExecutableMode = 0755;
constexpr mode_t kDataMode = 0644;

// The tree of one test: HOME with the shared cache in it, one lane, the gate
// slots directory (which the launcher refuses to start a lane without) and the
// fake bubblewrap.
//   root/home/.cache/bazel   root/lanes/lane-1   root/slots   root/bwrap
struct World {
  std::string root;
  std::string home;
  std::string lane;
  std::string slots;
  std::string bwrap;
};

// The gate's own directory (tools/agents/bazel_gate.py, LOCK_DIRECTORY), the
// launcher's default of --gate_slots.
constexpr char kDefaultSlots[] = "/tmp/opencode/dcfs-bazel-slots";

absl::Status WriteFile(std::string_view path, std::string_view text,
                       mode_t mode) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   syscalls::open(path, O_WRONLY | O_CREAT | O_TRUNC, mode));
  RETURN_IF_ERROR(backing::Write(fd, text.data(), text.size()).status());
  return backing::Fchmod(fd, mode);
}

// Makes `path` and every directory above it that is missing.
absl::Status MakeDirectories(std::string_view path) {
  std::string made;
  for (std::string_view part : absl::StrSplit(path.substr(1), '/')) {
    absl::StrAppend(&made, "/", part);
    absl::Status status = syscalls::mkdir(made, kDirectoryMode);
    if (!status.ok() && !absl::IsAlreadyExists(status)) return status;
  }
  return absl::OkStatus();
}

absl::StatusOr<World> MakeWorld() {
  ASSIGN_OR_RETURN(std::string root,
                   syscalls::mkdtemp("/tmp/lane_launcher.XXXXXX"));
  World world{.root = root};
  world.home = absl::StrCat(root, "/home");
  world.lane = absl::StrCat(root, "/lanes/lane-1");
  world.slots = absl::StrCat(root, "/slots");
  world.bwrap = absl::StrCat(root, "/bwrap");
  RETURN_IF_ERROR(MakeDirectories(absl::StrCat(world.home, "/.cache/bazel")));
  RETURN_IF_ERROR(MakeDirectories(world.lane));
  RETURN_IF_ERROR(MakeDirectories(world.slots));
  RETURN_IF_ERROR(WriteFile(world.bwrap, kFakeBwrap, kExecutableMode));
  return world;
}

// What the launcher did: the run, and the lines the fake printed.
struct Launched {
  ProgramRun run;
  std::vector<std::string> args;  // bubblewrap's arguments (argv[1:])
  std::string parent;             // the PID bubblewrap had as its parent
  std::string profile;            // LLVM_PROFILE_FILE as bubblewrap had it
};

// Where `bazel coverage` has the guest collect the launcher's profile
// (test/qemu/README.md "Coverage"): the entries of an environment block (what
// /proc/PID/environ holds, NUL-terminated NAME=VALUE) that a launcher run has
// to be given again, since `env -i` would drop them.
std::vector<std::string> ProfileEntries(std::string_view block) {
  std::vector<std::string> entries;
  for (std::string_view entry :
       absl::StrSplit(block, '\0', absl::SkipEmpty())) {
    if (absl::StartsWith(entry, "LLVM_PROFILE_FILE=")) {
      entries.emplace_back(entry);
    }
  }
  return entries;
}

// This process's own, read from /proc/self/environ rather than getenv, which
// style_checks refuses (char_pointer_string and concurrency-mt-unsafe).
absl::StatusOr<std::vector<std::string>> ProfileEnvironment() {
  ASSIGN_OR_RETURN(FileDescriptor environ_fd,
                   syscalls::open("/proc/self/environ", O_RDONLY));
  ASSIGN_OR_RETURN(std::string own, ReadAll(environ_fd));
  return ProfileEntries(own);
}

// Runs the launcher with exactly `profile` and `environment` (NAME=VALUE) and
// `flags`, then `command` after `--`. `env -i` is the way to give a child only
// that.
absl::StatusOr<Launched> LaunchWithProfile(
    const std::vector<std::string> &profile,
    const std::vector<std::string> &environment,
    const std::vector<std::string> &flags,
    const std::vector<std::string> &command) {
  std::vector<std::string> argv = {"env", "-i"};
  argv.insert(argv.end(), profile.begin(), profile.end());
  argv.insert(argv.end(), environment.begin(), environment.end());
  argv.emplace_back(kLauncher);
  argv.insert(argv.end(), flags.begin(), flags.end());
  argv.emplace_back("--");
  argv.insert(argv.end(), command.begin(), command.end());
  Launched launched;
  ASSIGN_OR_RETURN(launched.run,
                   RunProgram("/bin/env", argv, Capture::kOutput));
  for (std::string_view line : absl::StrSplit(launched.run.output, '\n')) {
    if (absl::ConsumePrefix(&line, "arg=")) {
      launched.args.emplace_back(line);
    } else if (absl::ConsumePrefix(&line, "parent=")) {
      launched.parent = std::string(line);
    } else if (absl::ConsumePrefix(&line, "profile=")) {
      launched.profile = std::string(line);
    }
  }
  return launched;
}

// LaunchWithProfile, given this process's own profile variable.
absl::StatusOr<Launched> Launch(const std::vector<std::string> &environment,
                                const std::vector<std::string> &flags,
                                const std::vector<std::string> &command) {
  ASSIGN_OR_RETURN(std::vector<std::string> profile, ProfileEnvironment());
  return LaunchWithProfile(profile, environment, flags, command);
}

// The flags every test passes: the lane, the fake bubblewrap and a gate slots
// directory that exists (the guest has no /tmp/opencode/dcfs-bazel-slots).
std::vector<std::string> BaseFlags(const World &world) {
  return {absl::StrCat("--lane=", world.lane),
          absl::StrCat("--bwrap=", world.bwrap),
          absl::StrCat("--gate_slots=", world.slots)};
}

std::vector<std::string> Command() { return {"/usr/bin/env", "true"}; }

// The arguments bubblewrap should get for `config` and Command().
std::vector<std::string> ExpectedArgs(const Config &config) {
  absl::StatusOr<std::vector<std::string>> argv =
      BuildBwrapArgv(config, Command());
  EXPECT_THAT(argv, IsOk());
  if (!argv.ok()) return {};
  return {argv->begin() + 1, argv->end()};
}

Config ConfigOf(const World &world) {
  Config config;
  config.home = world.home;
  config.lane = world.lane;
  config.bazel_cache = absl::StrCat(world.home, "/.cache/bazel");
  config.gate_slots = world.slots;
  return config;
}

bool Ran(const Launched &launched) { return !launched.parent.empty(); }

// The exit code of a finished run, or nothing when a signal ended it: a
// matcher on it shows the value where EXPECT_TRUE(WIFEXITED(...)) shows
// "false".
std::optional<int> ExitCode(int wait_status) {
  if (!WIFEXITED(wait_status)) return std::nullopt;
  return WEXITSTATUS(wait_status);
}

// Whether bubblewrap was told `--setenv name value`.
bool HasSetenv(const std::vector<std::string> &args, std::string_view name,
               std::string_view value) {
  for (size_t i = 0; i + 2 < args.size(); ++i) {
    if (args[i] == "--setenv" && args[i + 1] == name && args[i + 2] == value) {
      return true;
    }
  }
  return false;
}

// The coverage forwarding (qemu_cc_test.bzl `cov_objects`): without the
// variable the launcher's profile has no file to go to and `bazel coverage`
// reports no line of lane_sandbox_main.cc.
TEST(LaneSandboxLauncherTest, OnlyTheProfileVariableIsTakenFromTheEnvironment) {
  constexpr char kBlock[] =
      "HOME=/h\0LLVM_PROFILE_FILE=/cov/x-%p\0NOT_LLVM_PROFILE_FILE=1\0"
      "PATH=/bin";
  EXPECT_THAT(ProfileEntries(std::string_view(kBlock, sizeof(kBlock))),
              ElementsAre("LLVM_PROFILE_FILE=/cov/x-%p"));
  EXPECT_THAT(ProfileEntries(""), IsEmpty());
}

// A profile path the guest does not collect: a path below /cov would be
// collected, and a launcher that execs bubblewrap leaves its (empty) file
// there, which cov-lcov.sh refuses as an unreadable profile.
constexpr char kUncollected[] = "/nonexistent/launcher-%p.profraw";

TEST(LaneSandboxLauncherTest, TheProfileVariableReachesBubblewrap) {
  ASSERT_OK_AND_ASSIGN(World world, MakeWorld());
  ASSERT_OK_AND_ASSIGN(
      Launched launched,
      LaunchWithProfile({absl::StrCat("LLVM_PROFILE_FILE=", kUncollected)},
                        {absl::StrCat("HOME=", world.home)}, BaseFlags(world),
                        Command()));
  EXPECT_EQ(launched.profile, kUncollected) << launched.run.output;
  // Given none, the launcher has none: nothing else supplies it.
  ASSERT_OK_AND_ASSIGN(
      Launched without,
      LaunchWithProfile({}, {absl::StrCat("HOME=", world.home)},
                        BaseFlags(world), Command()));
  EXPECT_EQ(without.profile, "") << without.run.output;
}

// Launch itself: under `bazel coverage` the test has the variable and the
// launcher must get the same value; otherwise both have none.
TEST(LaneSandboxLauncherTest,
     LaunchGivesTheLauncherTheTestsOwnProfileVariable) {
  ASSERT_OK_AND_ASSIGN(World world, MakeWorld());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> own, ProfileEnvironment());
  ASSERT_OK_AND_ASSIGN(
      Launched launched,
      Launch({absl::StrCat("HOME=", world.home)}, BaseFlags(world), Command()));
  std::string expected;
  if (!own.empty()) {
    expected =
        own.front().substr(std::string_view("LLVM_PROFILE_FILE=").size());
  }
  EXPECT_EQ(launched.profile, expected) << launched.run.output;
}

TEST(LaneSandboxLauncherTest, TheLauncherBecomesBubblewrapWithTheBuiltArgv) {
  ASSERT_OK_AND_ASSIGN(World world, MakeWorld());
  ASSERT_OK_AND_ASSIGN(
      Launched launched,
      Launch({absl::StrCat("HOME=", world.home)}, BaseFlags(world), Command()));
  EXPECT_THAT(ExitCode(launched.run.wait_status), Optional(0))
      << launched.run.output;
  EXPECT_THAT(launched.args, ElementsAreArray(ExpectedArgs(ConfigOf(world))));
  // No process stands between the test and bubblewrap: env execs the launcher,
  // the launcher execs bubblewrap, and the PID is the one RunProgram forked.
  EXPECT_EQ(launched.parent, absl::StrCat(syscalls::getpid()));
}

TEST(LaneSandboxLauncherTest, TheExitStatusIsBubblewrapsOwn) {
  ASSERT_OK_AND_ASSIGN(World world, MakeWorld());
  ASSERT_OK_AND_ASSIGN(
      Launched launched,
      Launch({absl::StrCat("HOME=", world.home), "FAKE_BWRAP_EXIT=7"},
             BaseFlags(world), Command()));
  EXPECT_THAT(ExitCode(launched.run.wait_status), Optional(7))
      << launched.run.output;
}

TEST(LaneSandboxLauncherTest, TheHomeAndCacheFlagsBeatTheEnvironmentAndGuess) {
  ASSERT_OK_AND_ASSIGN(World world, MakeWorld());
  std::string other_home = absl::StrCat(world.root, "/other-home");
  std::string cache = absl::StrCat(world.root, "/shared-cache");
  ASSERT_THAT(MakeDirectories(other_home), IsOk());
  ASSERT_THAT(MakeDirectories(cache), IsOk());
  std::vector<std::string> flags = BaseFlags(world);
  flags.emplace_back(absl::StrCat("--home=", other_home));
  flags.emplace_back(absl::StrCat("--bazel_cache=", cache));
  // HOME names nothing: if the launcher used it the run would be refused.
  ASSERT_OK_AND_ASSIGN(Launched launched,
                       Launch({"HOME=/nonexistent"}, flags, Command()));
  ASSERT_TRUE(Ran(launched)) << launched.run.output;
  Config config = ConfigOf(world);
  config.home = other_home;
  config.bazel_cache = cache;
  EXPECT_THAT(launched.args, ElementsAreArray(ExpectedArgs(config)));
}

TEST(LaneSandboxLauncherTest, CredentialFilesAndPassedNamesAreForwarded) {
  ASSERT_OK_AND_ASSIGN(World world, MakeWorld());
  std::string netrc = absl::StrCat(world.home, "/.netrc");
  std::string token = absl::StrCat(world.home, "/.token");
  ASSERT_THAT(WriteFile(netrc, "", kDataMode), IsOk());
  ASSERT_THAT(WriteFile(token, "", kDataMode), IsOk());
  std::vector<std::string> flags = BaseFlags(world);
  flags.emplace_back(absl::StrCat("--credential_files=", netrc, ",", token));
  flags.emplace_back("--pass_env=FIRST,SECOND");
  ASSERT_OK_AND_ASSIGN(
      Launched launched,
      Launch({absl::StrCat("HOME=", world.home), "FIRST=1", "SECOND=two"},
             flags, Command()));
  ASSERT_TRUE(Ran(launched)) << launched.run.output;
  Config config = ConfigOf(world);
  config.credential_files = {netrc, token};
  config.pass_environment = {"FIRST", "SECOND"};
  config.host_environment = {{"FIRST", "1"}, {"SECOND", "two"}};
  EXPECT_THAT(launched.args, ElementsAreArray(ExpectedArgs(config)));
  // The independent check: the value travels as `--setenv NAME VALUE`, three
  // arguments in a row, so a library that dropped the entries from both
  // sides of the comparison above is still caught.
  EXPECT_TRUE(HasSetenv(launched.args, "FIRST", "1")) << "FIRST not set";
  EXPECT_TRUE(HasSetenv(launched.args, "SECOND", "two")) << "SECOND not set";
}

TEST(LaneSandboxLauncherTest, ARefusalRunsNothingAndExits125) {
  ASSERT_OK_AND_ASSIGN(World world, MakeWorld());
  std::vector<std::string> flags = BaseFlags(world);
  flags[0] = absl::StrCat("--lane=", world.root, "/lanes/missing");
  ASSERT_OK_AND_ASSIGN(
      Launched launched,
      Launch({absl::StrCat("HOME=", world.home)}, flags, Command()));
  EXPECT_THAT(ExitCode(launched.run.wait_status), Optional(125))
      << launched.run.output;
  EXPECT_THAT(launched.run.output, HasSubstr("refused"));
  EXPECT_THAT(launched.run.output, HasSubstr("does not exist"));
  EXPECT_THAT(launched.parent, IsEmpty());
}

TEST(LaneSandboxLauncherTest, WithoutAHomeFlagOrVariableTheRunIsRefused) {
  ASSERT_OK_AND_ASSIGN(World world, MakeWorld());
  ASSERT_OK_AND_ASSIGN(Launched launched,
                       Launch({}, BaseFlags(world), Command()));
  EXPECT_THAT(ExitCode(launched.run.wait_status), Optional(125))
      << launched.run.output;
  EXPECT_THAT(launched.run.output, HasSubstr("refused"));
  EXPECT_THAT(launched.run.output, HasSubstr("clean absolute path"));
  EXPECT_THAT(launched.parent, IsEmpty());
}

TEST(LaneSandboxLauncherTest, ALaneOrACommandMissingIsAUsageErrorExitTwo) {
  ASSERT_OK_AND_ASSIGN(World world, MakeWorld());
  std::vector<std::string> environment = {absl::StrCat("HOME=", world.home)};
  ASSERT_OK_AND_ASSIGN(
      Launched no_lane,
      Launch(environment, {absl::StrCat("--bwrap=", world.bwrap)}, Command()));
  EXPECT_THAT(ExitCode(no_lane.run.wait_status), Optional(2));
  EXPECT_THAT(no_lane.run.output,
              HasSubstr("lane_sandbox_launcher --lane=DIR"));
  EXPECT_THAT(no_lane.parent, IsEmpty());
  ASSERT_OK_AND_ASSIGN(Launched no_command,
                       Launch(environment, BaseFlags(world), {}));
  EXPECT_THAT(ExitCode(no_command.run.wait_status), Optional(2));
  EXPECT_THAT(no_command.parent, IsEmpty());
}

// The lane runs on the host's root filesystem and on nothing else: there is no
// image to name, so `--rootfs` is a flag the launcher does not have.
TEST(LaneSandboxLauncherTest, ThereIsNoRootfsFlag) {
  ASSERT_OK_AND_ASSIGN(World world, MakeWorld());
  std::vector<std::string> flags = BaseFlags(world);
  flags.push_back(absl::StrCat("--rootfs=", world.root, "/lanes"));
  ASSERT_OK_AND_ASSIGN(
      Launched launched,
      Launch({absl::StrCat("HOME=", world.home)}, flags, Command()));
  // abseil's parser, not a refusal of ours (125): the flag is unknown.
  EXPECT_THAT(ExitCode(launched.run.wait_status), Optional(1))
      << launched.run.output;
  EXPECT_THAT(launched.run.output,
              HasSubstr("Unknown command line flag 'rootfs'"));
  EXPECT_THAT(launched.parent, IsEmpty());
}

TEST(LaneSandboxLauncherTest, ABubblewrapThatIsNotAnExecutableFileIsRefused) {
  ASSERT_OK_AND_ASSIGN(World world, MakeWorld());
  std::string plain = absl::StrCat(world.root, "/plain");
  ASSERT_THAT(WriteFile(plain, "#!/bin/sh\n", kDataMode), IsOk());
  // Each way not to be an executable file, with the words of its refusal
  // (lane_sandbox.cc Exec): a relative name, a missing file, a directory and
  // a regular file without the execute bit.
  struct {
    std::string bwrap;
    std::string message;
  } cases[] = {
      {.bwrap = "bwrap", .message = "must be a clean absolute path"},
      {.bwrap = absl::StrCat(world.root, "/missing"),
       .message = "(the bwrap to run)"},
      {.bwrap = absl::StrCat(world.root, "/lanes"),
       .message = "is not an executable file"},
      {.bwrap = plain, .message = "is not an executable file"},
  };
  for (const auto &[bwrap, message] : cases) {
    SCOPED_TRACE(bwrap);
    ASSERT_OK_AND_ASSIGN(
        Launched launched,
        Launch({absl::StrCat("HOME=", world.home)},
               {absl::StrCat("--lane=", world.lane), "--bwrap=" + bwrap,
                absl::StrCat("--gate_slots=", world.slots)},
               Command()));
    EXPECT_THAT(ExitCode(launched.run.wait_status), Optional(125))
        << launched.run.output;
    EXPECT_THAT(launched.run.output, HasSubstr(message));
    EXPECT_THAT(launched.run.output, HasSubstr(bwrap));
    EXPECT_THAT(launched.parent, IsEmpty());
  }
}

TEST(LaneSandboxLauncherTest, TheDevicesFlagListsTheDevicesToBind) {
  ASSERT_OK_AND_ASSIGN(World world, MakeWorld());
  std::vector<std::string> flags = BaseFlags(world);
  flags.emplace_back("--devices=/dev/null,/dev/zero");
  ASSERT_OK_AND_ASSIGN(
      Launched launched,
      Launch({absl::StrCat("HOME=", world.home)}, flags, Command()));
  Config config = ConfigOf(world);
  config.devices = {"/dev/null", "/dev/zero"};
  EXPECT_THAT(launched.args, ElementsAreArray(ExpectedArgs(config)))
      << launched.run.output;
  EXPECT_THAT(launched.args, Contains("--dev-bind"));
  // A device that is not there is the caller's error, not a quiet skip.
  flags.back() = "--devices=/dev/lane_launcher_no_such_device";
  ASSERT_OK_AND_ASSIGN(
      Launched refused,
      Launch({absl::StrCat("HOME=", world.home)}, flags, Command()));
  EXPECT_THAT(ExitCode(refused.run.wait_status), Optional(125))
      << refused.run.output;
  EXPECT_THAT(refused.parent, IsEmpty());
  EXPECT_THAT(refused.run.output, HasSubstr("device"));
}

TEST(LaneSandboxLauncherTest, WithoutTheFlagTheRunfilesHoldTheBubblewrap) {
  ASSERT_OK_AND_ASSIGN(World world, MakeWorld());
  std::vector<std::string> flags = {absl::StrCat("--lane=", world.lane),
                                    absl::StrCat("--gate_slots=", world.slots)};
  // No runfiles at all, as in a guest: nothing to run.
  ASSERT_OK_AND_ASSIGN(
      Launched none,
      Launch({absl::StrCat("HOME=", world.home)}, flags, Command()));
  EXPECT_THAT(ExitCode(none.run.wait_status), Optional(125)) << none.run.output;
  EXPECT_THAT(none.run.output, HasSubstr("bwrap"));
  EXPECT_THAT(none.parent, IsEmpty());
  // A runfiles tree that has the pinned bubblewrap at its runfiles path.
  std::string runfiles = absl::StrCat(world.root, "/runfiles");
  std::string pinned = absl::StrCat(runfiles, "/", PinnedBwrapRlocation());
  ASSERT_THAT(MakeDirectories(pinned.substr(0, pinned.rfind('/'))), IsOk());
  ASSERT_THAT(syscalls::symlink(world.bwrap, pinned), IsOk());
  ASSERT_OK_AND_ASSIGN(Launched found,
                       Launch({absl::StrCat("HOME=", world.home),
                               absl::StrCat("RUNFILES_DIR=", runfiles)},
                              flags, Command()));
  EXPECT_TRUE(Ran(found)) << found.run.output;
  EXPECT_THAT(found.args, ElementsAreArray(ExpectedArgs(ConfigOf(world))));
}

// --- The gate slots directory: the launcher starts no lane without it
// ---------
//
// A lane started without the host's slots has a /tmp of its own, so its Bazel
// gate counts slots apart from the host's and nothing says so (F309, the
// model's private_gate_slots). A check that did not run gives no answer
// (docs/rules/process/fail-no-answer.md), so the launcher gives none: it
// refuses, and there is no flag that turns the refusal off.

// The refusal: exit 125, the command not run, and a message that names the
// flag, the directory and the rule.
void ExpectSlotsRefused(const Launched &launched, std::string_view directory) {
  EXPECT_THAT(ExitCode(launched.run.wait_status), Optional(125))
      << launched.run.output;
  EXPECT_THAT(launched.run.output, HasSubstr("refused"));
  EXPECT_THAT(launched.run.output, HasSubstr("--gate_slots"));
  EXPECT_THAT(launched.run.output, HasSubstr(directory));
  EXPECT_THAT(launched.run.output,
              HasSubstr("docs/rules/process/fail-no-answer.md"));
  EXPECT_THAT(launched.parent, IsEmpty());
}

TEST(LaneSandboxLauncherTest, AMissingDefaultGateSlotsDirectoryIsRefused) {
  ASSERT_OK_AND_ASSIGN(World world, MakeWorld());
  // A guest has none: if this fails the guest changed, not the launcher.
  ASSERT_FALSE(syscalls::stat(kDefaultSlots).ok());
  std::vector<std::string> flags = BaseFlags(world);
  flags.pop_back();
  ASSERT_OK_AND_ASSIGN(
      Launched launched,
      Launch({absl::StrCat("HOME=", world.home)}, flags, Command()));
  ExpectSlotsRefused(launched, kDefaultSlots);
}

TEST(LaneSandboxLauncherTest, AMissingExplicitGateSlotsDirectoryIsRefused) {
  ASSERT_OK_AND_ASSIGN(World world, MakeWorld());
  std::string missing = absl::StrCat(world.root, "/no-slots");
  std::vector<std::string> flags = BaseFlags(world);
  flags.back() = absl::StrCat("--gate_slots=", missing);
  ASSERT_OK_AND_ASSIGN(
      Launched launched,
      Launch({absl::StrCat("HOME=", world.home)}, flags, Command()));
  ExpectSlotsRefused(launched, missing);
}

// No "none": the word is a path like any other, and not a directory.
TEST(LaneSandboxLauncherTest, ThereIsNoWayToTurnTheGateSlotsRefusalOff) {
  ASSERT_OK_AND_ASSIGN(World world, MakeWorld());
  std::string file = absl::StrCat(world.root, "/a-file");
  ASSERT_THAT(WriteFile(file, "", kDataMode), IsOk());
  for (const std::string &value : {std::string("none"), std::string("off"),
                                   std::string("/dev/null"), file}) {
    SCOPED_TRACE(value);
    std::vector<std::string> flags = BaseFlags(world);
    flags.back() = absl::StrCat("--gate_slots=", value);
    ASSERT_OK_AND_ASSIGN(
        Launched launched,
        Launch({absl::StrCat("HOME=", world.home)}, flags, Command()));
    ExpectSlotsRefused(launched, value);
  }
}

// After the usage check, so that a missing flag is still a usage error.
TEST(LaneSandboxLauncherTest, AMissingLaneIsStillAUsageErrorNotARefusal) {
  ASSERT_OK_AND_ASSIGN(World world, MakeWorld());
  ASSERT_OK_AND_ASSIGN(
      Launched launched,
      Launch({absl::StrCat("HOME=", world.home)},
             {absl::StrCat("--bwrap=", world.bwrap),
              absl::StrCat("--gate_slots=", world.root, "/no-slots")},
             Command()));
  EXPECT_THAT(ExitCode(launched.run.wait_status), Optional(2))
      << launched.run.output;
}

TEST(LaneSandboxLauncherTest, TheDefaultGateSlotsDirectoryIsBoundWhenItExists) {
  ASSERT_OK_AND_ASSIGN(World world, MakeWorld());
  ASSERT_THAT(MakeDirectories(kDefaultSlots), IsOk());
  absl::Cleanup remove = [] {
    (void)syscalls::rmdir(kDefaultSlots);
    (void)syscalls::rmdir("/tmp/opencode");
  };
  std::vector<std::string> flags = BaseFlags(world);
  flags.pop_back();
  ASSERT_OK_AND_ASSIGN(
      Launched launched,
      Launch({absl::StrCat("HOME=", world.home)}, flags, Command()));
  ASSERT_TRUE(Ran(launched)) << launched.run.output;
  Config config = ConfigOf(world);
  config.gate_slots = kDefaultSlots;
  EXPECT_THAT(launched.args, ElementsAreArray(ExpectedArgs(config)));
  // The independent check: bound read-write at its own path.
  EXPECT_THAT(launched.args, Contains("--bind"));
  bool bound = false;
  for (size_t i = 0; i + 2 < launched.args.size(); ++i) {
    bound = bound || (launched.args[i] == "--bind" &&
                      launched.args[i + 1] == kDefaultSlots &&
                      launched.args[i + 2] == kDefaultSlots);
  }
  EXPECT_TRUE(bound) << launched.run.output;
}

TEST(LaneSandboxLauncherTest, TheGateSlotsFlagBeatsTheDefault) {
  ASSERT_OK_AND_ASSIGN(World world, MakeWorld());
  ASSERT_OK_AND_ASSIGN(
      Launched launched,
      Launch({absl::StrCat("HOME=", world.home)}, BaseFlags(world), Command()));
  ASSERT_TRUE(Ran(launched)) << launched.run.output;
  EXPECT_THAT(launched.args, ElementsAreArray(ExpectedArgs(ConfigOf(world))));
  EXPECT_THAT(launched.args, Contains(world.slots));
  EXPECT_THAT(launched.args, Not(Contains(kDefaultSlots)));
}

// --- The disk cache and the bazelisk download: bound if they are there ------
//
// The disk cache is performance only and the download is no interference
// hazard, so a lane without either starts: they are bound when they exist
// (docs/plan/notes/lane-sandbox-2026-10-27.md, section 10).

TEST(LaneSandboxLauncherTest,
     TheCachesOfHomeAreBoundByDefaultOnlyWhenTheyExist) {
  ASSERT_OK_AND_ASSIGN(World world, MakeWorld());
  std::string disk = absl::StrCat(world.home, "/.cache/bazel-disk-cache");
  std::string bazelisk = absl::StrCat(world.home, "/.cache/bazelisk");
  std::vector<std::string> environment = {absl::StrCat("HOME=", world.home)};
  ASSERT_OK_AND_ASSIGN(Launched without,
                       Launch(environment, BaseFlags(world), Command()));
  ASSERT_TRUE(Ran(without)) << without.run.output;
  EXPECT_THAT(without.args, ElementsAreArray(ExpectedArgs(ConfigOf(world))));
  EXPECT_THAT(without.args, Not(Contains(disk)));
  EXPECT_THAT(without.args, Not(Contains(bazelisk)));

  ASSERT_THAT(MakeDirectories(disk), IsOk());
  ASSERT_THAT(MakeDirectories(bazelisk), IsOk());
  ASSERT_OK_AND_ASSIGN(Launched with,
                       Launch(environment, BaseFlags(world), Command()));
  ASSERT_TRUE(Ran(with)) << with.run.output;
  Config config = ConfigOf(world);
  config.disk_cache = disk;
  config.bazelisk_cache = bazelisk;
  EXPECT_THAT(with.args, ElementsAreArray(ExpectedArgs(config)));
  EXPECT_THAT(with.args, Contains(disk));
  EXPECT_THAT(with.args, Contains(bazelisk));
}

TEST(LaneSandboxLauncherTest, TheCacheFlagsBeatTheDefaultsAndAreNotOptional) {
  ASSERT_OK_AND_ASSIGN(World world, MakeWorld());
  std::string disk = absl::StrCat(world.root, "/other-disk");
  std::string bazelisk = absl::StrCat(world.root, "/other-bazelisk");
  ASSERT_THAT(MakeDirectories(disk), IsOk());
  ASSERT_THAT(MakeDirectories(bazelisk), IsOk());
  std::vector<std::string> flags = BaseFlags(world);
  flags.push_back(absl::StrCat("--disk_cache=", disk));
  flags.push_back(absl::StrCat("--bazelisk_cache=", bazelisk));
  ASSERT_OK_AND_ASSIGN(
      Launched launched,
      Launch({absl::StrCat("HOME=", world.home)}, flags, Command()));
  ASSERT_TRUE(Ran(launched)) << launched.run.output;
  Config config = ConfigOf(world);
  config.disk_cache = disk;
  config.bazelisk_cache = bazelisk;
  EXPECT_THAT(launched.args, ElementsAreArray(ExpectedArgs(config)));
  // A directory the caller names and that is not there is the caller's error,
  // not a quiet skip (only the default is optional).
  for (std::string_view flag : {"--disk_cache=", "--bazelisk_cache="}) {
    SCOPED_TRACE(flag);
    std::vector<std::string> bad = BaseFlags(world);
    bad.push_back(absl::StrCat(flag, world.root, "/missing"));
    ASSERT_OK_AND_ASSIGN(
        Launched refused,
        Launch({absl::StrCat("HOME=", world.home)}, bad, Command()));
    EXPECT_THAT(ExitCode(refused.run.wait_status), Optional(125))
        << refused.run.output;
    EXPECT_THAT(refused.run.output, HasSubstr("does not exist"));
    EXPECT_THAT(refused.parent, IsEmpty());
  }
}

// An envp entry without an '=' is not a variable: execve(2) puts no such rule
// on envp (it says the entries are "key=value" strings by convention), and
// env(1) cannot make one. So the test sets a variable and cuts its entry in
// `environ` at the '=', then starts the launcher, which inherits `environ`
// (execv passes it on), and puts the '=' back.
TEST(LaneSandboxLauncherTest, AnEnvironmentEntryWithoutAnEqualsIsNotAVariable) {
  ASSERT_OK_AND_ASSIGN(World world, MakeWorld());
  // NOLINTBEGIN(concurrency-mt-unsafe): the test has one thread.
  ASSERT_EQ(setenv(kBareName, "value", 1), 0);
  size_t cut = 0;
  while (environ[cut] != nullptr &&
         !absl::StartsWith(environ[cut], absl::StrCat(kBareName, "="))) {
    ++cut;
  }
  ASSERT_NE(environ[cut], nullptr);
  environ[cut][kBareNameLength] = '\0';
  std::vector<std::string> argv = {"lane_sandbox_launcher"};
  std::vector<std::string> flags = BaseFlags(world);
  argv.insert(argv.end(), flags.begin(), flags.end());
  argv.push_back(absl::StrCat("--home=", world.home));
  argv.push_back(absl::StrCat("--pass_env=", kBareName));
  argv.emplace_back("--");
  std::vector<std::string> command = Command();
  argv.insert(argv.end(), command.begin(), command.end());
  absl::StatusOr<ProgramRun> run =
      RunProgram(kLauncher, argv, Capture::kOutput);
  environ[cut][kBareNameLength] = '=';
  ASSERT_EQ(unsetenv(kBareName), 0);
  // NOLINTEND(concurrency-mt-unsafe)
  ASSERT_OK_AND_ASSIGN(ProgramRun result, std::move(run));
  // The entry is not in the launcher's environment, so passing it is refused;
  // were it read as NAME=NAME the fake bubblewrap would have run.
  EXPECT_THAT(ExitCode(result.wait_status), Optional(125)) << result.output;
  EXPECT_THAT(result.output, HasSubstr(absl::StrCat("'", kBareName, "'")));
  EXPECT_THAT(result.output, Not(HasSubstr("parent=")));
}

// Exec is called in this process, which it does not leave when it fails: the
// refusals and the error of an execv that the kernel refuses.
TEST(LaneSandboxLauncherTest, ExecReturnsTheReasonItDidNotBecomeBubblewrap) {
  ASSERT_OK_AND_ASSIGN(World world, MakeWorld());
  Config config = ConfigOf(world);
  config.bwrap = world.bwrap;
  EXPECT_THAT(Exec(config, {}), StatusIs(absl::StatusCode::kInvalidArgument,
                                         HasSubstr("command")));
  config.bwrap = "bwrap";
  EXPECT_THAT(Exec(config, Command()),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("bwrap")));
  config.bwrap = absl::StrCat(world.root, "/missing");
  EXPECT_THAT(Exec(config, Command()),
              StatusIs(absl::StatusCode::kNotFound, HasSubstr(config.bwrap)));
  // Executable by mode, but not a program: the kernel's ENOEXEC.
  std::string garbage = absl::StrCat(world.root, "/garbage");
  ASSERT_THAT(WriteFile(garbage, "not a program", kExecutableMode), IsOk());
  config.bwrap = garbage;
  EXPECT_THAT(
      Exec(config, Command()),
      StatusIs(absl::StatusCode::kUnknown, HasSubstr("Exec format error")));
}

// A stat that fails for a reason other than a missing file keeps its status:
// a path below a regular file is ENOTDIR, which is not "not found".
TEST(LaneSandboxLauncherTest, ExecKeepsTheStatusOfAStatThatFailed) {
  ASSERT_OK_AND_ASSIGN(World world, MakeWorld());
  Config config = ConfigOf(world);
  config.bwrap = absl::StrCat(world.bwrap, "/below-a-file");
  absl::Status stat_status = syscalls::stat(config.bwrap).status();
  ASSERT_FALSE(stat_status.ok());
  ASSERT_NE(stat_status.code(), absl::StatusCode::kNotFound);
  EXPECT_THAT(Exec(config, Command()),
              StatusIs(stat_status.code(), HasSubstr(config.bwrap)));
}

TEST(LaneSandboxLauncherTest, DirectoryListsReachBubblewrapInOverlayOrder) {
  ASSERT_OK_AND_ASSIGN(World world, MakeWorld());
  std::string parent = world.root + "/lanes";
  std::string output = world.home + "/output";
  std::string sessions = world.home + "/sessions";
  std::string token = world.home + "/token";
  ASSERT_THAT(MakeDirectories(output), IsOk());
  ASSERT_THAT(MakeDirectories(sessions), IsOk());
  ASSERT_THAT(WriteFile(token, "", kDataMode), IsOk());
  std::vector<std::string> flags = BaseFlags(world);
  flags.push_back("--ro_dirs=" + parent);
  flags.push_back("--rw_dirs=" + output + "," + sessions);
  flags.push_back("--credential_files=" + token);
  ASSERT_OK_AND_ASSIGN(
      Launched launched,
      Launch({absl::StrCat("HOME=", world.home)}, flags, Command()));
  EXPECT_THAT(ExitCode(launched.run.wait_status), Optional(0))
      << launched.run.output;
  // Independent of BuildBwrapArgv: the relevant mounts occur in this order.
  std::vector<std::string> mounts;
  for (size_t i = 0; i + 2 < launched.args.size(); ++i) {
    if (launched.args[i] == "--bind" || launched.args[i] == "--ro-bind") {
      mounts.push_back(absl::StrCat(launched.args[i], " ", launched.args[i + 1],
                                    " ", launched.args[i + 2]));
    }
  }
  EXPECT_THAT(mounts,
              ElementsAre("--ro-bind / /", "--ro-bind " + parent + " " + parent,
                          "--bind " + world.home + "/.cache/bazel " +
                              world.home + "/.cache/bazel",
                          "--bind " + world.lane + " " + world.lane,
                          "--ro-bind " + token + " " + token,
                          "--bind " + output + " " + output,
                          "--bind " + sessions + " " + sessions,
                          "--bind " + world.slots + " " + world.slots));
}

TEST(LaneSandboxLauncherTest,
     InvalidDirectoryListsRefuseWithoutRunningCommand) {
  ASSERT_OK_AND_ASSIGN(World world, MakeWorld());
  for (std::string_view flag : {"--ro_dirs=", "--rw_dirs="}) {
    for (const std::string &bad :
         {std::string("relative"), world.home, world.root + "/missing",
          world.bwrap, world.lane + ",", "," + world.lane,
          world.lane + ",," + world.slots, world.lane + "," + world.lane}) {
      std::vector<std::string> flags = BaseFlags(world);
      flags.push_back(absl::StrCat(flag, bad));
      ASSERT_OK_AND_ASSIGN(
          Launched launched,
          Launch({absl::StrCat("HOME=", world.home)}, flags, Command()));
      EXPECT_THAT(ExitCode(launched.run.wait_status), Optional(125))
          << launched.run.output;
      EXPECT_THAT(launched.run.output,
                  HasSubstr(flag.substr(2, flag.size() - 3)));
      EXPECT_THAT(launched.parent, IsEmpty());
    }
  }
}

TEST(LaneSandboxLauncherTest, OverlappingDirectoryListsRefuse) {
  ASSERT_OK_AND_ASSIGN(World world, MakeWorld());
  std::vector<std::string> flags = BaseFlags(world);
  flags.push_back("--ro_dirs=" + world.lane);
  flags.push_back("--rw_dirs=" + world.lane);
  ASSERT_OK_AND_ASSIGN(
      Launched overlap,
      Launch({absl::StrCat("HOME=", world.home)}, flags, Command()));
  EXPECT_THAT(ExitCode(overlap.run.wait_status), Optional(125))
      << overlap.run.output;
  EXPECT_THAT(overlap.run.output,
              AllOf(HasSubstr("rw_dirs '"), HasSubstr("duplicate")));
  EXPECT_THAT(overlap.parent, IsEmpty());
}

// Deploy note, item 8: a writable directory in a read-only one (another
// lane below the read-only lanes/, main's files) is refused, and nothing runs.
TEST(LaneSandboxLauncherTest,
     AWritableDirectoryInAReadOnlyOneRefusesUnlessInTheLane) {
  ASSERT_OK_AND_ASSIGN(World world, MakeWorld());
  std::string other_lane = world.root + "/lanes/lane-2";
  std::string output = world.lane + "/.review";
  ASSERT_THAT(MakeDirectories(other_lane), IsOk());
  ASSERT_THAT(MakeDirectories(output), IsOk());
  std::vector<std::string> flags = BaseFlags(world);
  flags.push_back("--ro_dirs=" + world.root + "/lanes");
  std::vector<std::string> refused = flags;
  refused.push_back("--rw_dirs=" + other_lane);
  ASSERT_OK_AND_ASSIGN(
      Launched launched,
      Launch({absl::StrCat("HOME=", world.home)}, refused, Command()));
  EXPECT_THAT(ExitCode(launched.run.wait_status), Optional(125))
      << launched.run.output;
  EXPECT_THAT(launched.run.output,
              AllOf(HasSubstr("rw_dirs '"), HasSubstr("read-only")));
  EXPECT_THAT(launched.parent, IsEmpty());
  std::vector<std::string> allowed = flags;
  allowed.push_back("--rw_dirs=" + output);
  ASSERT_OK_AND_ASSIGN(
      Launched in_lane,
      Launch({absl::StrCat("HOME=", world.home)}, allowed, Command()));
  EXPECT_THAT(ExitCode(in_lane.run.wait_status), Optional(0))
      << in_lane.run.output;
}

// A caller with many flags (foreman, an agent's shell) writes them one per line
// and names the file: abseil's --flagfile (absl/flags/parse.cc,
// ReadFromFlagfile: a line is a flag, a '#' line or an empty one is skipped,
// and "--" is refused), so the command alone goes on the command line.
TEST(LaneSandboxLauncherTest, AFlagsFileGivesTheFlagsOnePerLine) {
  ASSERT_OK_AND_ASSIGN(World world, MakeWorld());
  std::string netrc = absl::StrCat(world.home, "/.netrc");
  ASSERT_THAT(WriteFile(netrc, "", kDataMode), IsOk());
  std::string lines = "# the launcher's flags\n\n";
  std::vector<std::string> flags = BaseFlags(world);
  flags.emplace_back(absl::StrCat("--credential_files=", netrc));
  flags.emplace_back("--pass_env=FIRST");
  for (const std::string &flag : flags) absl::StrAppend(&lines, flag, "\n");
  std::string file = absl::StrCat(world.root, "/flags");
  ASSERT_THAT(WriteFile(file, lines, kDataMode), IsOk());
  ASSERT_OK_AND_ASSIGN(Launched launched,
                       Launch({absl::StrCat("HOME=", world.home), "FIRST=1"},
                              {absl::StrCat("--flagfile=", file)}, Command()));
  EXPECT_THAT(ExitCode(launched.run.wait_status), Optional(0))
      << launched.run.output;
  Config config = ConfigOf(world);
  config.credential_files = {netrc};
  config.pass_environment = {"FIRST"};
  config.host_environment = {{"FIRST", "1"}};
  EXPECT_THAT(launched.args, ElementsAreArray(ExpectedArgs(config)));
  EXPECT_TRUE(HasSetenv(launched.args, "FIRST", "1")) << "FIRST not set";

  // The command cannot hide in the file: a "--" line is abseil's usage error,
  // exit 1, and nothing runs; so is a file that is not there.
  std::string with_command = absl::StrCat(world.root, "/with-command");
  ASSERT_THAT(WriteFile(with_command, absl::StrCat(lines, "--\n/bin/true\n"),
                        kDataMode),
              IsOk());
  for (const std::string &bad :
       {with_command, absl::StrCat(world.root, "/missing")}) {
    ASSERT_OK_AND_ASSIGN(Launched refused,
                         Launch({absl::StrCat("HOME=", world.home)},
                                {absl::StrCat("--flagfile=", bad)}, Command()));
    EXPECT_THAT(ExitCode(refused.run.wait_status), Optional(1))
        << bad << ": " << refused.run.output;
    EXPECT_THAT(refused.parent, IsEmpty()) << bad;
  }

  // The usage names the way, so a caller finds it without reading abseil.
  ASSERT_OK_AND_ASSIGN(
      Launched usage,
      Launch({absl::StrCat("HOME=", world.home)},
             {absl::StrCat("--bwrap=", world.bwrap)}, Command()));
  EXPECT_THAT(ExitCode(usage.run.wait_status), Optional(2));
  EXPECT_THAT(usage.run.output, HasSubstr("--flagfile=FILE reads flags"));
}

}  // namespace
}  // namespace dcfs::lane_sandbox
