// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The programs that the mutation tester runs, Bazel, clang and others, behind
// an interface that a test can answer.
#ifndef DCFS_TOOLS_MUTATION_PROGRAM_HOST_H_
#define DCFS_TOOLS_MUTATION_PROGRAM_HOST_H_

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/fd.h"

namespace dcfs {

// The exit code, which no program has, of one that took too long.
inline constexpr int kOutOfTime = -1;

struct ProgramOutcome {
  int exit_code = 0;
  std::string output = {};
};

struct ProgramRequest {
  // The program, searched for in PATH, and its arguments.
  std::vector<std::string> argv;
  std::string directory;
  std::optional<absl::Duration> time_limit = std::nullopt;
  // The output has the standard output alone, and the standard error is the
  // caller's.
  bool stdout_only = false;
};

class ProgramHost {
 public:
  ProgramHost() = default;
  ProgramHost(const ProgramHost &) = delete;
  ProgramHost &operator=(const ProgramHost &) = delete;
  ProgramHost(ProgramHost &&) = delete;
  ProgramHost &operator=(ProgramHost &&) = delete;
  virtual ~ProgramHost();

  // An exit code that is not 0 is an outcome. The error is a program that did
  // not run, or Cancelled if a signal ended it.
  virtual absl::StatusOr<ProgramOutcome> Run(const ProgramRequest &request) = 0;
};

// Runs them as children. A signal on `signals`, a signalfd(2) of signals that
// the caller has blocked, ends the child and what it started; the next program
// runs, so that the caller can clean up.
class ChildProgramHost : public ProgramHost {
 public:
  ChildProgramHost(std::string path, const FileDescriptor &signals)
      : path_(std::move(path)), signals_(&signals) {}

  absl::StatusOr<ProgramOutcome> Run(const ProgramRequest &request) override;

 private:
  std::string path_;
  const FileDescriptor *absl_nonnull signals_;
};

// The outcome's output, or an error if the program failed.
absl::StatusOr<std::string> OutputOfProgram(ProgramHost &host,
                                            const ProgramRequest &request);

}  // namespace dcfs

#endif  // DCFS_TOOLS_MUTATION_PROGRAM_HOST_H_
