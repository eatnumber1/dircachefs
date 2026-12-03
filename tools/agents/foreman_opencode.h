// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TOOLS_AGENTS_FOREMAN_OPENCODE_H_
#define DCFS_TOOLS_AGENTS_FOREMAN_OPENCODE_H_

// The opencode backend: one `opencode run` per turn, ported from
// tools/agents/foreman.py (opencode_command, opencode_env, opencode_config,
// opencode_denials, opencode_error, opencode_session_id and
// paid_api_refusal). The checks of `opencode session export`
// (opencode_model_name, opencode_directory_error, forbidden_answer) are not
// ported: see the design note, section 8.

#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "tools/agents/foreman.pb.h"
#include "tools/agents/foreman_backend.h"

namespace dcfs::foreman {

class OpencodeBackend final : public Backend {
 public:
  // `binary` is the path of the opencode program.
  explicit OpencodeBackend(std::string binary) : binary_(std::move(binary)) {}

  absl::StatusOr<TurnCommand> Command(
      const TurnRequest &request) const override;
  absl::StatusOr<TurnResult> Read(std::string_view events,
                                  int exit_code) const override;

 private:
  std::string binary_;
};

}  // namespace dcfs::foreman

#endif  // DCFS_TOOLS_AGENTS_FOREMAN_OPENCODE_H_
