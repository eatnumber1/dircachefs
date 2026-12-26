// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/xfstests_mount_commands.h"

#include <array>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "dcfs/mount_dcfs.h"
#include "test/qemu/guest/xfstests_mount_options.h"

namespace dcfs {
namespace {

// mount(8)'s arguments, as far as they matter here.
struct MountArguments {
  std::string type;
  std::vector<std::string_view> options;
  std::vector<std::string> positional;
  // The arguments but for the type and the options.
  std::vector<std::string> others;
};

MountArguments Parse(std::span<const std::string> args) {
  MountArguments parsed;
  for (size_t i = 0; i < args.size(); ++i) {
    bool has_value = i + 1 < args.size();
    if (args[i] == "-t" && has_value) {
      parsed.type = args[++i];
    } else if (args[i] == "-o" && has_value) {
      std::vector<std::string_view> options =
          absl::StrSplit(args[++i], ',', absl::SkipEmpty());
      parsed.options.insert(parsed.options.end(), options.begin(),
                            options.end());
    } else {
      if (!args[i].starts_with('-')) parsed.positional.push_back(args[i]);
      parsed.others.push_back(args[i]);
    }
  }
  return parsed;
}

// Moves the options that are the backing file system's from `options` to the
// text $DCFS_XFSTESTS_TIMES has.
std::string TakeNativeOptions(std::vector<std::string_view> &options) {
  std::string_view atime = "relatime";
  std::string_view diratime = "diratime";
  std::vector<std::string_view> more;
  std::vector<std::string_view> others;
  for (std::string_view option : options) {
    if (option == "noatime" || option == "relatime" ||
        option == "strictatime") {
      atime = option;
    } else if (option == "nodiratime") {
      diratime = option;
    } else if (option == "lazytime" || option == "nosuid") {
      more.push_back(option);
    } else {
      others.push_back(option);
    }
  }
  options = std::move(others);
  std::vector<std::string_view> times = {atime, diratime};
  times.insert(times.end(), more.begin(), more.end());
  return absl::StrJoin(times, ",");
}

}  // namespace

XfstestsMountCommand XfstestsMountCommandFor(
    std::span<const std::string> args) {
  constexpr std::array<std::string_view, 3> kTypes = {"fuse", "fuse.dcfs",
                                                      "dcfs"};
  XfstestsMountCommand command = {.argv = {"/bin/mount"}};
  MountArguments parsed = Parse(args);
  // A mount names its source and its mount point.
  if (!absl::c_linear_search(kTypes, parsed.type) ||
      parsed.positional.size() < 2 ||
      absl::c_linear_search(parsed.options, "remount")) {
    command.argv.insert(command.argv.end(), args.begin(), args.end());
    return command;
  }
  command.times = TakeNativeOptions(parsed.options);
  const std::string &source = parsed.positional[parsed.positional.size() - 2];
  std::string options = absl::StrCat(
      "dcfs.cache_db=/cache/",
      absl::StrReplaceAll(absl::StripPrefix(source, "/"), {{"/", "_"}}), ".db");
  for (std::string_view option : parsed.options) {
    absl::StrAppend(&options, ",", option == "ro" ? "dcfs.ro" : option);
  }
  command.argv.insert(command.argv.end(), {"-t", "fuse.dcfs", "-o", options});
  command.argv.insert(command.argv.end(), parsed.others.begin(),
                      parsed.others.end());
  return command;
}

std::vector<std::string> XfstestsUmountCommand(
    std::span<const std::string> args, std::string_view mountinfo) {
  std::vector<std::string> argv = {"/bin/umount", "-c"};
  for (const std::string &arg : args) {
    std::optional<std::string> mounted = DcfsMountPoint(mountinfo, arg);
    bool is_mount_point = TopmostMountEntry(mountinfo, arg).has_value();
    argv.push_back(mounted.has_value() && !is_mount_point ? *mounted : arg);
  }
  return argv;
}

}  // namespace dcfs
