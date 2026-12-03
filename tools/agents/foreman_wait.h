// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TOOLS_AGENTS_FOREMAN_WAIT_H_
#define DCFS_TOOLS_AGENTS_FOREMAN_WAIT_H_

// `foreman wait RUN`: blocks on the run's journal and owner without any timer
// or sleep (inotify on journal.jsonl, pidfd on the owner process), until the
// run reaches an outcome or the requested state
// (docs/plan/notes/foreman-cpp-design-2026-10-27.md, section 2).

#include <string>

#include "absl/status/statusor.h"

namespace dcfs::foreman {

struct WaitOptions {
  std::string run_dir;
  std::string until_state;
};

struct WaitResult {
  std::string outcome;
};

// Waits for the run in `run_dir` without any polling timer or sleep.
absl::StatusOr<WaitResult> WaitForRun(const WaitOptions &options);

}  // namespace dcfs::foreman

#endif  // DCFS_TOOLS_AGENTS_FOREMAN_WAIT_H_
