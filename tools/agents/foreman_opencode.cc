// SPDX-License-Identifier: MIT
#include "tools/agents/foreman_opencode.h"

#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "tools/agents/foreman.pb.h"
#include "tools/agents/foreman_backend.h"

namespace dcfs::foreman {

absl::StatusOr<TurnCommand> OpencodeBackend::Command(
    const TurnRequest & /*request*/) const {
  return absl::UnimplementedError("opencode: Command");
}

absl::StatusOr<TurnResult> OpencodeBackend::Read(std::string_view /*events*/,
                                                 int /*exit_code*/) const {
  return absl::UnimplementedError("opencode: Read");
}

absl::StatusOr<std::string> OpencodeBackend::ExportModel(
    std::string_view /*document*/) {
  return absl::UnimplementedError("opencode: ExportModel");
}

absl::Status OpencodeBackend::CheckExport(std::string_view /*document*/,
                                          std::string_view /*asked_model*/,
                                          std::string_view /*lane*/) {
  return absl::UnimplementedError("opencode: CheckExport");
}

}  // namespace dcfs::foreman
