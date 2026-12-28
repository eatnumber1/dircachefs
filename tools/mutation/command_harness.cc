// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/command_harness.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/functional/function_ref.h"
#include "absl/log/log_entry.h"
#include "absl/log/log_sink.h"
#include "absl/log/log_sink_registry.h"
#include "absl/memory/memory.h"
#include "absl/status/status.h"
#include "absl/status/status_builder.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/time/time.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/mutation/mutant_record.h"
#include "tools/mutation/mutate_commands.h"
#include "tools/mutation/run_limits.h"
#include "tools/mutation/test_repository.h"
#include "tools/script_test.h"
#include "weakens/command_runner.h"
#include "weakens/process_runner.h"

namespace dcfs {
namespace {

constexpr std::string_view kStepFailed = "the test makes this step fail";

// A runner that asks before each run.
class AskingRunner : public CommandRunner {
 public:
  AskingRunner(CommandRunner &runner,
               absl::FunctionRef<absl::Status()> gatekeeper)
      : runner_(&runner), gatekeeper_(gatekeeper) {}

  absl::StatusOr<CommandResult> Run(
      std::span<const std::string> argv) override {
    RETURN_IF_ERROR(gatekeeper_());
    return runner_->Run(argv);
  }

 private:
  CommandRunner *absl_nonnull runner_;
  absl::FunctionRef<absl::Status()> gatekeeper_;
};

// Adds what the process logs to a text.
class TextSink : public absl::LogSink {
 public:
  explicit TextSink(std::string &text) : text_(&text) {
    absl::AddLogSink(this);
  }
  TextSink(const TextSink &) = delete;
  TextSink &operator=(const TextSink &) = delete;
  TextSink(TextSink &&) = delete;
  TextSink &operator=(TextSink &&) = delete;
  ~TextSink() override { absl::RemoveLogSink(this); }

  void Send(const absl::LogEntry &entry) override {
    absl::StrAppend(text_, entry.text_message_with_newline());
  }

 private:
  std::string *absl_nonnull text_;
};

}  // namespace

int64_t ScriptedNumbers::operator()() {
  size_t index = std::min(calls, numbers.size() - 1);
  ++calls;
  return numbers.at(index);
}

absl::StatusOr<std::string> ProgramOfEnv(std::string_view name,
                                         std::string_view suffix) {
  std::vector<std::string> files = absl::StrSplit(ScriptEnv(name), ' ');
  auto found = absl::c_find_if(
      files, [&](std::string_view file) { return file.ends_with(suffix); });
  if (found == files.end()) {
    return NotFoundErrorBuilder() << "no " << suffix << " in $" << name;
  }
  size_t slash = found->rfind('/');
  ASSIGN_OR_RETURN(std::string directory,
                   syscalls::realpath(found->substr(0, slash)));
  return absl::StrCat(directory, found->substr(slash));
}

CommandHarness::CommandHarness(std::string directory, TestRepository repository)
    : free_disk([] { return kDiskFloorBytes; }),
      directory_(std::move(directory)),
      repository_(std::move(repository)) {
  constexpr int kSeconds = 60;
  flags_.workspace = repository_.path();
  flags_.bazel = {"gate", "bazel"};
  flags_.scratch = PathOf("scratch");
  flags_.result = PathOf("results.json");
  flags_.timeout = kSeconds;
  flags_.baseline_timeout = kSeconds;
}

absl::StatusOr<std::unique_ptr<CommandHarness>> CommandHarness::Create(
    std::string_view name,
    const absl::btree_map<std::string, std::string> &files) {
  ASSIGN_OR_RETURN(std::string directory, ScriptNewDirectory(name));
  RETURN_IF_ERROR(MakeDirectory(absl::StrCat(directory, "/scratch")));
  ASSIGN_OR_RETURN(TestRepository repository,
                   TestRepository::Create(absl::StrCat(name, "/repository")));
  RETURN_IF_ERROR(repository.Commit(files).status());
  return absl::WrapUnique(
      new CommandHarness(std::move(directory), std::move(repository)));
}

absl::StatusOr<int> CommandHarness::Run(std::string_view command,
                                        const std::vector<std::string> &files) {
  TextSink sink(log_);
  steps_ = 0;
  auto step = [this] { return Step(); };
  ProcessRunner processes(ScriptEnv("PATH"));
  AskingRunner git(processes, step);
  host_.set_gatekeeper(step);
  auto now = [this]() -> absl::StatusOr<absl::Time> {
    RETURN_IF_ERROR(Step());
    return absl::FromUnixSeconds(clock());
  };
  auto free = [this]() -> absl::StatusOr<int64_t> {
    RETURN_IF_ERROR(Step());
    return free_disk();
  };
  auto print = [this](std::string_view text) {
    absl::StrAppend(&printed_, text);
  };
  auto log = [this](std::string_view line) {
    absl::StrAppend(&log_, line, "\n");
  };
  return RunMutateCommand(
      command, files, flags_,
      {.host = host_,
       .git = git,
       .run = {.clock = now, .free_disk = free, .log = log, .print = print}});
}

absl::Status CommandHarness::Step() {
  if (++steps_ != failing_step_) return absl::OkStatus();
  return absl::StatusBuilder(absl::StatusCode::kUnavailable) << kStepFailed;
}

void CommandHarness::ExpectEachFailedStepIsReported(
    std::string_view command, const std::vector<std::string> &files) {
  for (failing_step_ = 1;; ++failing_step_) {
    log_.clear();
    absl::StatusOr<int> code = Run(command, files);
    if (steps_ < failing_step_) break;
    EXPECT_TRUE(!code.ok() || absl::StrContains(log_, kStepFailed))
        << command << " says nothing of step " << failing_step_;
  }
  EXPECT_GT(failing_step_, 1);
  failing_step_ = 0;
}

void CommandHarness::ExpectEachBadFileIsReported(
    std::string_view command,
    const std::vector<std::string MutateFlags::*> &flags) {
  std::string bad = PathOf("bad");
  EXPECT_THAT(WriteStringToFile(bad, "{ nonsense\n"), absl_testing::IsOk());
  for (std::string MutateFlags::*flag : flags) {
    // A directory is there and cannot be read.
    for (const std::string &path : {directory_, bad}) {
      std::string good = std::exchange(flags_.*flag, path);
      EXPECT_THAT(Run(command), testing::Not(absl_testing::IsOkAndHolds(0)))
          << command << " takes " << path << " for " << good;
      flags_.*flag = good;
    }
  }
}

absl::Status CommandHarness::PutMutants(
    const std::vector<PlannedMutant> &mutants) {
  flags_.mutants = PathOf("mutants.json");
  return WriteStringToFile(flags_.mutants, MutantsJson(mutants));
}

absl::StatusOr<std::vector<MutantResult>> CommandHarness::Results() const {
  ASSIGN_OR_RETURN(std::string json, ReadFileToString(flags_.result));
  return ParseResults(json);
}

std::string CommandHarness::PathOf(std::string_view name) const {
  return absl::StrCat(directory_, "/", name);
}

absl::StatusOr<std::vector<std::string>> CommandHarness::ScratchTrees() const {
  return ListDirectory(flags_.scratch);
}

}  // namespace dcfs
