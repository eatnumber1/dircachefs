// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The tests that judge the mutants, run by Bazel in the copy of the tree that
// holds them.
#ifndef DCFS_TOOLS_MUTATION_KILLERS_H_
#define DCFS_TOOLS_MUTATION_KILLERS_H_

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "tools/mutation/mutant_record.h"
#include "tools/mutation/program_host.h"

namespace dcfs {

// Not in the size that --config=fast takes, so it needs a phase of its own.
inline constexpr std::string_view kTraceTest = "//dcfs:dir_cache_fs_trace_test";

// The arguments of one `bazel test`, after the flags that all have.
using KillerPhase = std::vector<std::string>;

// Phases with `;` between them, their arguments with spaces.
std::vector<KillerPhase> ParsePhases(std::string_view text);

// Those of a run that names none. `small_only` leaves the medium tier of
// //formal out.
std::vector<KillerPhase> DefaultPhases(MutantLanguage language,
                                       bool small_only);

// A phase of tests that are all small.
KillerPhase SmallTestsPhase(std::span<const std::string> tests);

// The tests that can notice a mutant of one library.
struct LibraryTests {
  // Of the usual killers and of the small outside tests.
  absl::btree_map<std::string, TestKind> kinds;
  std::vector<std::string> usual;
  std::vector<std::string> outside;  // the small ones
  // How many outside tests of the larger sizes there are.
  int medium = 0;
  int large = 0;
  int enormous = 0;

  // kUnknown for a test that is in no list.
  TestKind KindOf(std::string_view test) const;
  std::vector<std::string> InsideTests() const;
};

// How to run Bazel.
struct BazelCommand {
  // The gate and the Bazel that it runs, then any startup options. The gate is
  // that of the real workspace: a mutant may change the copy's.
  std::vector<std::string> argv;
  int jobs = 1;
};

class Killers {
 public:
  // `output_base` is Bazel's for the copy at `directory`.
  Killers(ProgramHost &host, BazelCommand command, std::string directory,
          std::string output_base);

  // The outcome of the first phase that does not pass, or of the last. With
  // `keep_going` a phase runs each test that it can, so that it names all that
  // fail.
  absl::StatusOr<ProgramOutcome> Run(std::span<const KillerPhase> phases,
                                     absl::Duration time_limit,
                                     bool keep_going = false);

  // Whether the test fails again without its cached result. One that is out of
  // time does.
  absl::StatusOr<bool> FailsAgain(const std::string &test,
                                  absl::Duration time_limit);

  // Each of the tests that fails, or none if a build failed or the time was
  // over: how many fail is then unknown.
  absl::StatusOr<std::optional<std::vector<std::string>>> AllThatFail(
      std::span<const std::string> tests, absl::Duration time_limit);

  absl::StatusOr<LibraryTests> TestsOf(std::string_view library);

  // Deletes the output base.
  absl::Status Expunge();

 private:
  absl::StatusOr<ProgramOutcome> Test(std::vector<std::string> flags,
                                      std::span<const std::string> arguments,
                                      absl::Duration time_limit);
  ProgramRequest Request(std::vector<std::string> arguments) const;
  absl::StatusOr<std::vector<std::string>> Labels(std::string_view query);
  absl::StatusOr<std::vector<std::string>> OutsideTests(
      std::string_view size, std::span<const std::string> daemons);

  ProgramHost *absl_nonnull host_;
  BazelCommand command_;
  std::string directory_;
  std::string output_base_;
};

}  // namespace dcfs

#endif  // DCFS_TOOLS_MUTATION_KILLERS_H_
