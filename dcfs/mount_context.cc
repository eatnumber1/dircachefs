// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/mount_context.h"

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/functional/function_ref.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_builder.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"

namespace dcfs {

absl::StatusOr<std::string> ContextMountOption(std::string_view value) {
  if (value.empty()) {
    return absl::InvalidArgumentError("dcfs.context needs a label");
  }
  if (absl::StrContains(value, '"')) {
    return absl::InvalidArgumentError(
        "dcfs.context has a double quote, which the kernel would strip from "
        "the label");
  }
  return absl::StrCat(
      "context=\"", absl::StrReplaceAll(value, {{"\\", "\\\\"}, {",", "\\,"}}),
      "\"");
}

SelinuxState SelinuxStateOf(const std::optional<std::string> &active_modules) {
  if (!active_modules.has_value()) return SelinuxState::kUnknown;
  std::vector<std::string_view> modules =
      absl::StrSplit(absl::StripAsciiWhitespace(*active_modules), ',');
  return absl::c_linear_search(modules, "selinux") ? SelinuxState::kActive
                                                   : SelinuxState::kInactive;
}

absl::Status CheckContextCanApply(SelinuxState state) {
  if (state != SelinuxState::kInactive) return absl::OkStatus();
  return absl::InvalidArgumentError(
      "dcfs.context labels the mount for SELinux, but SELinux is not an "
      "active security module (/sys/kernel/security/lsm does not list it): "
      "remove dcfs.context");
}

absl::StatusOr<std::optional<ContextChoice>> ChooseContext(
    const std::optional<std::string> &label,
    absl::FunctionRef<absl::StatusOr<std::string>()> read_active_modules) {
  if (!label.has_value()) return std::optional<ContextChoice>();
  ASSIGN_OR_RETURN(std::string option, ContextMountOption(*label));
  absl::StatusOr<std::string> modules = read_active_modules();
  if (!modules.ok()) {
    LOG(INFO) << "cannot tell whether SELinux is active: " << modules.status();
  }
  SelinuxState state = SelinuxStateOf(
      modules.ok() ? std::optional<std::string>(*modules) : std::nullopt);
  RETURN_IF_ERROR(CheckContextCanApply(state));
  return std::optional<ContextChoice>(
      ContextChoice{.option = std::move(option), .state = state});
}

absl::Status ExplainContextFailure(
    const absl::Status &mount_failure,
    const std::optional<ContextChoice> &context) {
  if (!context.has_value()) return mount_failure;
  absl::StatusBuilder explained(mount_failure);
  explained << "(the mount was made with dcfs.context, which the kernel "
               "refused)";
  if (context->state == SelinuxState::kUnknown) {
    explained << " (SELinux could not be confirmed active: "
                 "/sys/kernel/security/lsm was not readable)";
  }
  return explained;
}

}  // namespace dcfs
