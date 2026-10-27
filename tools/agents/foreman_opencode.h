// SPDX-License-Identifier: MIT
#ifndef DCFS_TOOLS_AGENTS_FOREMAN_OPENCODE_H_
#define DCFS_TOOLS_AGENTS_FOREMAN_OPENCODE_H_

// The opencode backend: one `opencode run` per turn, ported from
// tools/agents/foreman.py (opencode_command, opencode_env, opencode_config,
// opencode_denials, opencode_error, opencode_session_id,
// opencode_model_name, opencode_directory_error, paid_api_refusal and
// forbidden_answer).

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

  // The session's model as provider/model[#variant], from an
  // `opencode session export` document. kNotFound when the export names none.
  static absl::StatusOr<std::string> ExportModel(std::string_view document);

  // Whether the export lets the session be accepted: kFailedPrecondition when
  // a refused provider answered it or when it did not run in `lane`, and when
  // either cannot be told from the document.
  static absl::Status CheckExport(std::string_view document,
                                  std::string_view asked_model,
                                  std::string_view lane);

 private:
  std::string binary_;
};

}  // namespace dcfs::foreman

#endif  // DCFS_TOOLS_AGENTS_FOREMAN_OPENCODE_H_
