// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Runs a command of the mutation tester on a repository of a test, without a
// Bazel.
#ifndef DCFS_TOOLS_MUTATION_COMMAND_HARNESS_H_
#define DCFS_TOOLS_MUTATION_COMMAND_HARNESS_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/functional/any_invocable.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "tools/mutation/fake_program_host.h"
#include "tools/mutation/mutant_record.h"
#include "tools/mutation/mutate_commands.h"
#include "tools/mutation/test_repository.h"

namespace dcfs {

// Gives each number at one call, and the last one from then on.
struct ScriptedNumbers {
  int64_t operator()();

  std::vector<int64_t> numbers;
  size_t calls = 0;
};

// The absolute path of the file that ends with `suffix`, "/NAME", of those that
// the environment variable `name` lists. A link is not followed: a launcher
// starts the program that it is called.
absl::StatusOr<std::string> ProgramOfEnv(std::string_view name,
                                         std::string_view suffix);

class CommandHarness {
 public:
  // The repository has the files. The flags name the fake `gate`, which a test
  // must give an answer before a command that runs Bazel.
  static absl::StatusOr<std::unique_ptr<CommandHarness>> Create(
      std::string_view name,
      const absl::btree_map<std::string, std::string> &files);

  absl::StatusOr<int> Run(std::string_view command,
                          const std::vector<std::string> &files = {});

  // Runs the command again and again, with an error in place of its first step,
  // then of its second, and so on to the last, and expects each error to end
  // the command or to be in the log. A step is a program, a look at the clock
  // or one at the free disk.
  void ExpectEachFailedStepIsReported(
      std::string_view command, const std::vector<std::string> &files = {});

  // Runs the command with a directory in each of the flags in turn, and
  // then with a file of nonsense, and expects it to
  // fail.
  void ExpectEachBadFileIsReported(
      std::string_view command,
      const std::vector<std::string MutateFlags::*> &flags);

  // Writes the mutants to a file, and names it in the flags.
  absl::Status PutMutants(const std::vector<PlannedMutant> &mutants);
  // What the command wrote as its results.
  absl::StatusOr<std::vector<MutantResult>> Results() const;

  // The path of a file outside the repository.
  std::string PathOf(std::string_view name) const;
  // The names of the copies of the tree that are still there.
  absl::StatusOr<std::vector<std::string>> ScratchTrees() const;

  TestRepository &repository() { return repository_; }
  FakeProgramHost &host() { return host_; }
  MutateFlags &flags() { return flags_; }
  const std::string &log() const { return log_; }
  const std::string &printed() const { return printed_; }

  // The clock, in seconds, and the bytes free on the disk, which is enough
  // unless a test says otherwise.
  absl::AnyInvocable<int64_t()> clock = [] { return int64_t{0}; };
  absl::AnyInvocable<int64_t()> free_disk;

 private:
  CommandHarness(std::string directory, TestRepository repository);

  // Counts a step, and is the error of the one that must fail.
  absl::Status Step();

  std::string directory_;
  TestRepository repository_;
  FakeProgramHost host_;
  MutateFlags flags_;
  int steps_ = 0;
  int failing_step_ = 0;  // from 1, or 0 for none
  std::string log_;
  std::string printed_;
};

}  // namespace dcfs

#endif  // DCFS_TOOLS_MUTATION_COMMAND_HARNESS_H_
