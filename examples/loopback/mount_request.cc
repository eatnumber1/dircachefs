// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "examples/loopback/mount_request.h"

#include <sys/mount.h>  // IWYU pragma: keep (MS_* macros)

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"

namespace loopback {
namespace {

constexpr std::string_view kUsage =
    "usage: loopback SOURCE MOUNTPOINT, or "
    "mount.fuse.loopback NAME MOUNTPOINT [-o OPTIONS]...";

// An option of mount(8): the flags it sets and the ones it takes back.
struct FlagOption {
  std::string_view name;
  uint64_t set = 0;
  uint64_t clear = 0;
};

constexpr std::array<FlagOption, 17> kFlagOptions = {{
    {.name = "rw", .clear = MS_RDONLY},
    {.name = "ro", .set = MS_RDONLY},
    {.name = "suid", .clear = MS_NOSUID},
    {.name = "nosuid", .set = MS_NOSUID},
    {.name = "dev", .clear = MS_NODEV},
    {.name = "nodev", .set = MS_NODEV},
    {.name = "exec", .clear = MS_NOEXEC},
    {.name = "noexec", .set = MS_NOEXEC},
    {.name = "atime", .clear = MS_NOATIME},
    {.name = "noatime", .set = MS_NOATIME},
    {.name = "relatime", .set = MS_RELATIME},
    {.name = "strictatime", .set = MS_STRICTATIME, .clear = MS_RELATIME},
    {.name = "diratime", .clear = MS_NODIRATIME},
    {.name = "nodiratime", .set = MS_NODIRATIME},
    {.name = "lazytime", .set = MS_LAZYTIME},
    {.name = "nolazytime", .clear = MS_LAZYTIME},
    {.name = "remount", .set = MS_REMOUNT},
}};

// What every mount of this file system has, as the mount table shows it: for a
// remount, mount(8) hands back what it read there.
bool IsAlwaysSo(std::string_view option) {
  constexpr std::array<std::string_view, 4> kAlways = {
      "default_permissions", "allow_other", "user_id=0", "group_id=0"};
  return absl::c_linear_search(kAlways, option);
}

absl::Status ApplyOption(std::string_view option, MountRequest &request) {
  if (absl::ConsumePrefix(&option, "source=")) {
    request.source = std::string(option);
    return absl::OkStatus();
  }
  if (option.empty() || IsAlwaysSo(option)) return absl::OkStatus();
  const auto *known = absl::c_find_if(
      kFlagOptions, [&](const FlagOption &o) { return o.name == option; });
  if (known == kFlagOptions.end()) {
    return bedrock::InvalidArgumentErrorBuilder()
           << "no such option: " << option;
  }
  request.flags = (request.flags & ~known->clear) | known->set;
  return absl::OkStatus();
}

// NAME MOUNTPOINT and the flags that mount(8) puts after them (mount(8),
// "External helpers"): -o OPTIONS and -t TYPE, and -s, -n and -v, which change
// nothing here.
absl::StatusOr<MountRequest> ParseHelper(
    std::span<const std::string_view> args) {
  std::vector<std::string_view> operands;
  std::string options;
  for (size_t i = 0; i < args.size(); ++i) {
    std::string_view arg = args[i];
    if (!absl::StartsWith(arg, "-")) {
      operands.push_back(arg);
    } else if ((arg == "-o" || arg == "-t") && i + 1 < args.size()) {
      ++i;
      if (arg == "-o") absl::StrAppend(&options, args[i], ",");
    } else if (arg != "-s" && arg != "-n" && arg != "-v") {
      return bedrock::InvalidArgumentErrorBuilder()
             << "unknown argument " << arg << "; " << kUsage;
    }
  }
  if (operands.size() != 2) {
    return bedrock::InvalidArgumentErrorBuilder() << kUsage;
  }
  // The process that serves leaves this directory, and unmounts by the path.
  if (!absl::StartsWith(operands[1], "/")) {
    return bedrock::InvalidArgumentErrorBuilder()
           << "the mount point " << operands[1] << " is not absolute";
  }
  MountRequest request = {.name = std::string(operands[0]),
                          .source = std::string(operands[0]),
                          .mountpoint = std::string(operands[1]),
                          .background = true};
  for (std::string_view option : absl::StrSplit(options, ',')) {
    RETURN_IF_ERROR(ApplyOption(option, request));
  }
  return request;
}

}  // namespace

absl::StatusOr<MountRequest> ParseCommandLine(
    std::span<const std::string_view> args) {
  if (!args.empty() && absl::EndsWith(args[0], "mount.fuse.loopback")) {
    return ParseHelper(args.subspan(1));
  }
  constexpr size_t kForegroundArgs = 3;
  if (args.size() != kForegroundArgs) {
    return bedrock::InvalidArgumentErrorBuilder() << kUsage;
  }
  return MountRequest{.name = std::string(args[1]),
                      .source = std::string(args[1]),
                      .mountpoint = std::string(args[2]),
                      .flags = MS_NOSUID | MS_NODEV};
}

}  // namespace loopback
