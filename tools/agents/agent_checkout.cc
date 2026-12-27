// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/agents/agent_checkout.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "tools/agents/process_table.h"

namespace dcfs {

std::string NormalPath(std::string_view path) {
  std::string_view root = path.starts_with('/') ? "/" : "";
  std::vector<std::string_view> parts;
  for (std::string_view part : absl::StrSplit(path, '/', absl::SkipEmpty())) {
    if (part == ".") continue;
    bool goes_up = part == "..";
    if (goes_up && !parts.empty() && parts.back() != "..") {
      parts.pop_back();
    } else if (!goes_up || root.empty()) {
      parts.push_back(part);
    }
  }
  std::string normal = absl::StrCat(root, absl::StrJoin(parts, "/"));
  return normal.empty() ? "." : normal;
}

std::string PathFrom(std::string_view directory, std::string_view path) {
  if (path.starts_with('/')) return NormalPath(path);
  return NormalPath(absl::StrCat(directory, "/", path));
}

AgentCheckout CheckoutOf(std::string_view project) {
  if (project.empty()) return {};
  std::string normal = NormalPath(project);
  size_t lanes = normal.find("/lanes/lane-");
  if (lanes == std::string::npos) return {.main = normal, .lane = ""};
  return {.main = normal.substr(0, lanes), .lane = normal};
}

bool IsInMain(const AgentCheckout &checkout, std::string_view directory) {
  return !checkout.main.empty() && IsUnder(directory, checkout.main) &&
         !directory.starts_with(absl::StrCat(checkout.main, "/lanes/"));
}

bool IsInOwn(const AgentCheckout &checkout, std::string_view directory) {
  if (checkout.lane.empty()) return IsInMain(checkout, directory);
  return IsUnder(directory, checkout.lane) ||
         IsUnder(directory, absl::StrCat(checkout.lane, ".gate"));
}

std::string OwnerOf(const AgentCheckout &checkout, std::string_view directory) {
  if (std::string lane = LaneOf(directory); !lane.empty()) return lane;
  if (IsInMain(checkout, directory)) return "the main checkout";
  return absl::StrCat("no lane (working directory ", directory, ")");
}

}  // namespace dcfs
