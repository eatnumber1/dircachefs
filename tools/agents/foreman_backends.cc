// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/agents/foreman_backends.h"

#include <memory>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "tools/agents/foreman.pb.h"
#include "tools/agents/foreman_backend.h"
#include "tools/agents/foreman_opencode.h"

namespace dcfs::foreman {
namespace {

// A role that is a shell command line: the prompt is the command, and the
// turn has no events and no JOB-COMPLETE to say, so it ended when it exited,
// whatever its code: the owner journals a shell role's exit and nothing else.
class ShellBackend final : public Backend {
 public:
  absl::StatusOr<TurnCommand> Command(
      const TurnRequest &request) const override {
    return TurnCommand{.program = "/bin/sh",
                       .argv = {"sh", "-c", request.prompt},
                       .environment = request.environment};
  }

  absl::StatusOr<TurnResult> Read(std::string_view /*events*/,
                                  int /*exit_code*/) const override {
    TurnResult result;
    result.set_ended_cleanly(true);
    result.set_job_complete(true);
    return result;
  }
};

}  // namespace

absl::StatusOr<std::unique_ptr<Backend>> MakeBackend(const LaunchSpec &launch) {
  if (launch.backend().empty()) return std::make_unique<ShellBackend>();
  if (launch.backend() != "opencode") {
    return absl::InvalidArgumentError(
        absl::StrCat("unknown backend \"", launch.backend(), "\""));
  }
  if (launch.backend_binary().empty()) {
    return absl::InvalidArgumentError(
        "the opencode backend needs the path of the opencode program");
  }
  return std::make_unique<OpencodeBackend>(launch.backend_binary());
}

}  // namespace dcfs::foreman
