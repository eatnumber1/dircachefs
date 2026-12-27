// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A ProgramHost whose Bazel and clang are functions of a test.
#ifndef DCFS_TOOLS_MUTATION_FAKE_PROGRAM_HOST_H_
#define DCFS_TOOLS_MUTATION_FAKE_PROGRAM_HOST_H_

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/functional/any_invocable.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "tools/mutation/program_host.h"

namespace dcfs {

class FakeProgramHost : public ProgramHost {
 public:
  using Answer = absl::AnyInvocable<absl::StatusOr<ProgramOutcome>(
      const ProgramRequest &)>;

  // `answer` stands for the program `name`.
  void Fake(std::string_view name, Answer answer);

  // Runs git, and what copies and deletes a tree. The error is another program
  // that is not faked, so a Bazel that does not run through the faked gate.
  absl::StatusOr<ProgramOutcome> Run(const ProgramRequest &request) override;

  // Is asked before each run, and its error is that of the run.
  void set_gatekeeper(absl::AnyInvocable<absl::Status()> gatekeeper) {
    gatekeeper_ = std::move(gatekeeper);
  }

  // The arguments of each run of the fake `name`, with a space between them.
  std::vector<std::string> CallsOf(std::string_view name) const;

 private:
  absl::AnyInvocable<absl::Status()> gatekeeper_ = absl::OkStatus;
  absl::btree_map<std::string, Answer> fakes_;
  absl::btree_map<std::string, std::vector<std::string>> calls_;
};

}  // namespace dcfs

#endif  // DCFS_TOOLS_MUTATION_FAKE_PROGRAM_HOST_H_
