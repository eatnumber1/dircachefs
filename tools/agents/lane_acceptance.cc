// SPDX-License-Identifier: MIT
#include "tools/agents/lane_acceptance.h"

// Red stub: every function answers as if nothing were checked.
namespace dcfs::lane_acceptance {

absl::Status CheckInvokingUser(uid_t) { return absl::OkStatus(); }
absl::StatusOr<std::string> MakeScratch(std::string_view, uid_t,
                                        std::span<const std::string>) {
  return absl::UnimplementedError("stub");
}
absl::StatusOr<DirectorySnapshot> SnapshotDirectory(std::string_view) {
  return DirectorySnapshot{};
}
std::vector<std::string> Changes(const DirectorySnapshot &,
                                 const DirectorySnapshot &) {
  return {};
}
std::string InputDigest(std::span<const std::pair<std::string, std::string>>) {
  return "";
}
absl::StatusOr<std::string> FormatRecord(const Record &) { return ""; }
absl::StatusOr<Record> ParseRecord(std::string_view) { return Record{}; }
std::optional<Record> LastRecord(std::string_view) { return std::nullopt; }
bool IsStale(const std::optional<Record> &, std::string_view) { return false; }
std::vector<std::string> LauncherArgv(const LauncherSpec &, const Request &) {
  return {};
}
std::vector<pid_t> Descendants(std::span<const std::pair<pid_t, pid_t>>,
                               pid_t) {
  return {};
}
absl::StatusOr<Facts> GatherFacts(std::string_view, std::string_view,
                                  std::string_view, uid_t, gid_t,
                                  const HostPaths &) {
  return Facts{};
}
std::string RecordValue(const CheckResult &) { return ""; }
std::vector<CheckResult> RunChecks(Runner &, const Facts &, bool) { return {}; }
bool AllPassed(std::span<const CheckResult>) { return true; }

}  // namespace dcfs::lane_acceptance
