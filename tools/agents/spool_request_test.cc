// SPDX-License-Identifier: MIT
// spool_request as a program (spool_request_main.cc): its flags, its exit
// codes, and that it submits a request and waits for the answer. The runner is
// faked: a thread that watches incoming/ and answers the request, the way the
// real one will (plan note section 8a). The binary is the static one, run in a
// guest like the other command tests of this directory.

#include <fcntl.h>
// include-cleaner looks for POLLIN in <sys/poll.h>.
// NOLINTBEGIN(modernize-deprecated-headers): poll.h / sys/poll.h defines
// POLLIN.
#include <poll.h>
#include <sys/inotify.h>
#include <sys/poll.h>
#include <sys/wait.h>
// NOLINTEND(modernize-deprecated-headers)

#include <atomic>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/subprocess.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/agents/atomic_file.h"
#include "tools/agents/inotify_drain.h"
#include "tools/agents/spool.pb.h"
#include "tools/agents/spool_protocol.h"

namespace dcfs::spool {
namespace {

using ::absl_testing::IsOk;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::Optional;
using ::testing::SizeIs;

// The static binary the test runs, at its runfiles path in the guest.
constexpr char kBinary[] = "/test/data/spool_request_static";

constexpr mode_t kFileMode = 0644;
constexpr mode_t kDirMode = 0755;

// The tree of one test: the spool (root) with its two directories.
struct World {
  std::string root;
  std::string spool;     // the spool directory, the --spool flag
  std::string incoming;  // the requests, incoming/ID.json
  std::string answers;   // the answers, answers/ID.json
};

absl::StatusOr<World> MakeWorld() {
  ASSIGN_OR_RETURN(std::string root,
                   syscalls::mkdtemp("/tmp/spool_request.XXXXXX"));
  World world{.root = root, .spool = root};
  world.incoming = absl::StrCat(root, "/incoming");
  world.answers = absl::StrCat(root, "/answers");
  RETURN_IF_ERROR(syscalls::mkdir(world.incoming, kDirMode));
  RETURN_IF_ERROR(syscalls::mkdir(world.answers, kDirMode));
  return world;
}

// The flags every test passes: the spool, and a check of lane 1's branch b.
std::vector<std::string> Flags(const World &world) {
  return {absl::StrCat("--spool=", world.spool), "--kind=check", "--lane=1",
          "--branch=b"};
}

// What `bazel coverage` has the guest collect the binary's profile
// (test/qemu/README.md "Coverage"): the entries of an environment block (what
// /proc/PID/environ holds, NUL-terminated NAME=VALUE) that a run has to be
// given again, since `env -i` would drop them.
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

// Runs the binary with exactly `profile` and `environment` (NAME=VALUE) and
// `flags`. `env -i` is the way to give a child only that.
absl::StatusOr<ProgramRun> LaunchWithProfile(
    const std::vector<std::string> &profile,
    const std::vector<std::string> &environment,
    const std::vector<std::string> &flags, Capture capture) {
  std::vector<std::string> argv = {"env", "-i"};
  argv.insert(argv.end(), profile.begin(), profile.end());
  argv.insert(argv.end(), environment.begin(), environment.end());
  argv.emplace_back(kBinary);
  argv.insert(argv.end(), flags.begin(), flags.end());
  return RunProgram("/bin/env", argv, capture);
}

// LaunchWithProfile, given this process's own profile variable. `capture` is
// what of the child's output the run returns: the answer is printed on its
// standard output and the usage on its standard error.
absl::StatusOr<ProgramRun> Launch(const std::vector<std::string> &environment,
                                  const std::vector<std::string> &flags,
                                  Capture capture = Capture::kOutput) {
  ASSIGN_OR_RETURN(std::vector<std::string> profile, ProfileEnvironment());
  return LaunchWithProfile(profile, environment, flags, capture);
}

// The run of Launch with the child's standard error in `stderr_path` (a file
// the caller made), so that a test can read it while the child runs; the run
// returns the standard output. The shell only redirects and execs.
absl::StatusOr<ProgramRun> LaunchWithStderrIn(
    std::string_view stderr_path, const std::vector<std::string> &flags) {
  ASSIGN_OR_RETURN(std::vector<std::string> profile, ProfileEnvironment());
  std::vector<std::string> argv = {
      "sh", "-c", R"(err=$1; shift; exec env -i "$@" 2>"$err")", "sh",
      std::string(stderr_path)};
  argv.insert(argv.end(), profile.begin(), profile.end());
  argv.emplace_back(kBinary);
  argv.insert(argv.end(), flags.begin(), flags.end());
  return RunProgram("/bin/sh", argv, Capture::kStdout);
}

// The exit code of a finished run, or nothing when a signal ended it: a
// matcher on it shows the value where EXPECT_TRUE(WIFEXITED(...)) shows
// "false".
std::optional<int> ExitCode(int wait_status) {
  if (!WIFEXITED(wait_status)) return std::nullopt;
  return WEXITSTATUS(wait_status);
}

// The fake runner: it watches incoming/ for the request, answers it under the
// same file name in answers/, and stops. The watch is set before the first
// check, so a request that lands in between is seen by the check or by the
// event, not lost (the child may submit before the runner's watch exists).
//
// `before_answer` runs with the request's id before the answer is written: a
// test that looks at the child while it waits for the answer.
absl::Status RunOnceBeforeAnswering(
    const World &world, std::string_view verdict, std::string_view reason,
    std::string_view output_tail, std::atomic<bool> &answered,
    absl::FunctionRef<absl::Status(std::string_view)> before_answer) {
  ASSIGN_OR_RETURN(FileDescriptor inotify, syscalls::inotify_init1(0));
  RETURN_IF_ERROR(syscalls::inotify_add_watch(inotify, world.incoming,
                                              IN_MOVED_TO | IN_CREATE)
                      .status());
  while (true) {
    // The request, if it is there: the one *.json in incoming/.
    ASSIGN_OR_RETURN(std::vector<std::string> names,
                     testonly::ListDirectory(world.incoming));
    std::string request_name;
    for (const std::string &name : names) {
      if (absl::EndsWith(name, ".json")) request_name = name;
    }
    if (!request_name.empty()) {
      ASSIGN_OR_RETURN(std::string json,
                       agents::ReadFileContents(
                           absl::StrCat(world.incoming, "/", request_name)));
      ASSIGN_OR_RETURN(SpoolRequest request, ParseRequest(json));
      std::string id = request.id();
      RETURN_IF_ERROR(before_answer(id));
      SpoolAnswer answer;
      answer.set_id(id);
      answer.set_verdict(verdict);
      answer.set_reason(reason);
      answer.set_output_tail(output_tail);
      ASSIGN_OR_RETURN(std::string answer_json, AnswerJson(answer));
      RETURN_IF_ERROR(agents::WriteFileAtomically(world.answers, id + ".json",
                                                  answer_json, kFileMode));
      answered.store(true);
      return absl::OkStatus();
    }
    // No request yet: wait for one, then look again.
    RETURN_IF_ERROR(syscalls::poll(inotify, POLLIN, -1).status());
    RETURN_IF_ERROR(agents::DrainInotify(inotify));
  }
}

// RunOnceBeforeAnswering with nothing to do before the answer.
absl::Status RunOnce(const World &world, std::string_view verdict,
                     std::string_view reason, std::string_view output_tail,
                     std::atomic<bool> &answered) {
  return RunOnceBeforeAnswering(
      world, verdict, reason, output_tail, answered,
      [](std::string_view) { return absl::OkStatus(); });
}

// A granted answer is printed and the exit is 0: the reason is empty (omitted)
// and the output tail is the only line.
TEST(SpoolRequestTest, AGrantedAnswerIsPrintedAndTheExitIsZero) {
  ASSERT_OK_AND_ASSIGN(World world, MakeWorld());
  std::atomic<bool> answered{false};
  absl::Status runner_status;
  auto *status_out = &runner_status;
  std::thread runner([world, status_out, &answered] {
    *status_out = RunOnce(world, "granted", "", "merged into main", answered);
  });
  absl::Cleanup join_runner([&runner] {
    if (runner.joinable()) runner.join();
  });
  ASSERT_OK_AND_ASSIGN(ProgramRun run,
                       Launch({}, Flags(world), Capture::kStdout));
  EXPECT_THAT(ExitCode(run.wait_status), Optional(0)) << run.output;
  EXPECT_EQ(run.output, "merged into main\n");
  runner.join();
  EXPECT_TRUE(answered.load());
  EXPECT_THAT(runner_status, IsOk());
}

// A refused answer is printed and the exit is 1: the reason and the output
// tail are on their own lines, the reason first.
TEST(SpoolRequestTest, ARefusedAnswerIsPrintedAndTheExitIsOne) {
  ASSERT_OK_AND_ASSIGN(World world, MakeWorld());
  std::atomic<bool> answered{false};
  absl::Status runner_status;
  auto *status_out = &runner_status;
  std::thread runner([world, status_out, &answered] {
    *status_out = RunOnce(world, "refused", "lane-1 is not a clone",
                          "fatal: not a git repository", answered);
  });
  absl::Cleanup join_runner([&runner] {
    if (runner.joinable()) runner.join();
  });
  ASSERT_OK_AND_ASSIGN(ProgramRun run,
                       Launch({}, Flags(world), Capture::kStdout));
  EXPECT_THAT(ExitCode(run.wait_status), Optional(1)) << run.output;
  EXPECT_EQ(run.output, "lane-1 is not a clone\nfatal: not a git repository\n");
  runner.join();
  EXPECT_TRUE(answered.load());
  EXPECT_THAT(runner_status, IsOk());
}

// Waits until the file at `path` is not empty and returns what it holds: the
// watch is set before the first read, so a write in between is seen by the read
// or by the event, not lost.
absl::StatusOr<std::string> WaitForContents(const std::string &path) {
  ASSIGN_OR_RETURN(FileDescriptor inotify, syscalls::inotify_init1(0));
  RETURN_IF_ERROR(
      syscalls::inotify_add_watch(inotify, path, IN_MODIFY).status());
  while (true) {
    ASSIGN_OR_RETURN(std::string contents, agents::ReadFileContents(path));
    if (!contents.empty()) return contents;
    RETURN_IF_ERROR(syscalls::poll(inotify, POLLIN, -1).status());
    RETURN_IF_ERROR(agents::DrainInotify(inotify));
  }
}

// The command prints the id it submitted on its standard error, and does it
// before it waits for the answer: a requester that is killed during the wait
// (the environment case of design note section 6) can still ask for its
// answer by that id. The fake runner holds its answer until the child's
// standard error has the id, so a command that printed it only after the wait
// would never get its answer and the test would hang (the child waits for the
// runner, the runner for the child). The id is the stem of the request's file
// name.
TEST(SpoolRequestTest, TheSubmittedIdIsPrintedOnStderrBeforeTheWait) {
  ASSERT_OK_AND_ASSIGN(World world, MakeWorld());
  std::string stderr_path = absl::StrCat(world.root, "/stderr.txt");
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor created,
      syscalls::open(stderr_path, O_WRONLY | O_CREAT, kFileMode));
  ASSERT_THAT(created.Close(), IsOk());

  std::atomic<bool> answered{false};
  absl::Status runner_status;
  auto *status_out = &runner_status;
  // What the runner saw: the request's id and the child's standard error when
  // the id was there.
  struct Seen {
    std::string id;
    std::string stderr_text;
  };
  Seen seen;
  auto *seen_out = &seen;
  std::thread runner([world, status_out, seen_out, stderr_path, &answered] {
    *status_out = RunOnceBeforeAnswering(
        world, "granted", "", "ok", answered,
        [seen_out, stderr_path](std::string_view id) -> absl::Status {
          seen_out->id = id;
          ASSIGN_OR_RETURN(seen_out->stderr_text, WaitForContents(stderr_path));
          return absl::OkStatus();
        });
  });
  absl::Cleanup join_runner([&runner] {
    if (runner.joinable()) runner.join();
  });

  ASSERT_OK_AND_ASSIGN(ProgramRun run,
                       LaunchWithStderrIn(stderr_path, Flags(world)));
  // The child is gone, whatever it printed: a line appended now wakes a runner
  // that the child never gave its id (a failure of the command), and comes
  // after the runner's read when the command did print it.
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor appender,
      syscalls::open(stderr_path, O_WRONLY | O_APPEND, kFileMode));
  ASSERT_THAT(backing::Write(appender, "child gone\n", 11), IsOk());
  runner.join();

  EXPECT_THAT(ExitCode(run.wait_status), Optional(0)) << run.output;
  EXPECT_EQ(run.output, "ok\n");
  EXPECT_THAT(runner_status, IsOk());
  ASSERT_THAT(seen.id, Not(IsEmpty()));
  EXPECT_EQ(seen.stderr_text,
            absl::StrCat("spool_request: submitted ", seen.id, "\n"));
  EXPECT_TRUE(answered.load());
}

// A missing required flag is a usage error: the child prints the usage and
// exits 2 before it touches the spool, so no runner is started.
TEST(SpoolRequestTest, AMissingRequiredFlagIsAUsageError) {
  ASSERT_OK_AND_ASSIGN(World world, MakeWorld());
  std::vector<std::string> all = Flags(world);
  for (size_t missing = 0; missing < all.size(); ++missing) {
    std::vector<std::string> flags;
    for (size_t i = 0; i < all.size(); ++i) {
      if (i != missing) flags.push_back(all[i]);
    }
    ASSERT_OK_AND_ASSIGN(ProgramRun run, Launch({}, flags));
    EXPECT_THAT(ExitCode(run.wait_status), Optional(2))
        << "missing " << all[missing] << ": " << run.output;
    EXPECT_THAT(run.output, HasSubstr("spool_request --spool=DIR"));
  }
}

// A flag the command does not have, a flag with no value and a positional
// argument are usage errors, exit 2: abseil's parser would exit 1 on the first
// two (lane_sandbox_launcher_test.cc ThereIsNoRootfsFlag), the code of a
// refusal here, so the foreman turn would read a typo as "refused". Nothing
// reaches the spool.
TEST(SpoolRequestTest, AnUnknownFlagAMissingValueAndAPositionalAreUsageErrors) {
  ASSERT_OK_AND_ASSIGN(World world, MakeWorld());
  // The bad argument comes last, after every required flag: the missing value
  // is then at the end of argv.
  for (std::string_view bad :
       {"--knd=check", "--branch", "-nme=x", "--help", "extra"}) {
    std::vector<std::string> flags = Flags(world);
    flags.emplace_back(bad);
    ASSERT_OK_AND_ASSIGN(ProgramRun run, Launch({}, flags));
    EXPECT_THAT(ExitCode(run.wait_status), Optional(2))
        << bad << ": " << run.output;
    EXPECT_THAT(run.output, HasSubstr("spool_request --spool=DIR")) << bad;
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> names,
                         testonly::ListDirectory(world.incoming));
    EXPECT_THAT(names, IsEmpty()) << bad;
  }
}

// The forms abseil takes for a flag are all the command's: one dash or two,
// and the value after `=` or as the next argument.
TEST(SpoolRequestTest, TheDashAndSeparateValueFormsOfAFlagAreAccepted) {
  ASSERT_OK_AND_ASSIGN(World world, MakeWorld());
  std::atomic<bool> answered{false};
  absl::Status runner_status;
  auto *status_out = &runner_status;
  std::thread runner([world, status_out, &answered] {
    *status_out = RunOnce(world, "granted", "", "ok", answered);
  });
  absl::Cleanup join_runner([&runner] {
    if (runner.joinable()) runner.join();
  });
  ASSERT_OK_AND_ASSIGN(ProgramRun run,
                       Launch({}, {"-spool", world.spool, "--kind", "check",
                                   "-lane=1", "--branch=b"}));
  EXPECT_THAT(ExitCode(run.wait_status), Optional(0)) << run.output;
  runner.join();
  EXPECT_TRUE(answered.load());
  EXPECT_THAT(runner_status, IsOk());
}

// A spool directory that is not there is an I/O error: the submit cannot
// write into it, and the child exits 2 with its own name on the line.
TEST(SpoolRequestTest, AMissingSpoolDirectoryIsAnError) {
  ASSERT_OK_AND_ASSIGN(World world, MakeWorld());
  std::vector<std::string> flags = Flags(world);
  flags.front() = absl::StrCat("--spool=", world.root, "/missing");
  ASSERT_OK_AND_ASSIGN(ProgramRun run, Launch({}, flags));
  EXPECT_THAT(ExitCode(run.wait_status), Optional(2)) << run.output;
  EXPECT_THAT(run.output, HasSubstr("spool_request"));
}

// A spool without answers/ is an I/O error: the request is submitted (the
// file is there after the run), but the wait cannot watch answers/.
TEST(SpoolRequestTest, AMissingAnswersDirectoryIsAnError) {
  ASSERT_OK_AND_ASSIGN(World world, MakeWorld());
  ASSERT_THAT(syscalls::rmdir(world.answers), IsOk());
  ASSERT_OK_AND_ASSIGN(ProgramRun run, Launch({}, Flags(world)));
  EXPECT_THAT(ExitCode(run.wait_status), Optional(2)) << run.output;
  EXPECT_THAT(run.output, HasSubstr("spool_request"));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> names,
                       testonly::ListDirectory(world.incoming));
  EXPECT_THAT(names, SizeIs(1));
}

}  // namespace
}  // namespace dcfs::spool
