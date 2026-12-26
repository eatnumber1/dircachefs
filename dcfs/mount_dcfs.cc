// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/mount_dcfs.h"

#include <sys/mount.h>  // IWYU pragma: keep (MS_* macros)

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/flags/commandlineflag.h"
#include "absl/flags/reflection.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/cord.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "dcfs/exit_status.h"
#include "dcfs/mount_flags.h"
#include "dcfs/mounts_below.h"

namespace dcfs {
namespace {

constexpr std::string_view kDcfsPrefix = "dcfs.";

// The Abseil flags a mount can set as `dcfs.<name>=value`: the logging ones
// (dcfs has none of its own).
constexpr std::string_view kSettableFlags[] = {
    "stderrthreshold",
    "minloglevel",
    "v",
    "vmodule",
};

// Step 15.8: allow_other is always passed to the kernel, with
// default_permissions (which makes the kernel enforce the mode bits), so a
// line that names it is out of date.
absl::Status AllowOtherRefused(std::string_view option) {
  return InvalidArgumentErrorBuilder()
         << "Option " << option
         << ": dcfs always allows other users (default_permissions makes the "
            "kernel enforce the mode bits), so the option does nothing: "
            "remove it";
}

absl::Status BadOption(std::string_view option, std::string_view why) {
  return InvalidArgumentErrorBuilder() << "Option " << option << " " << why;
}

// A boolean option's value: bare is true.
absl::StatusOr<bool> ParseBoolOption(std::string_view option,
                                     std::optional<std::string_view> value) {
  if (!value.has_value() || *value == "1" || *value == "true") return true;
  if (*value == "0" || *value == "false") return false;
  return BadOption(option, "takes 0, 1, true or false");
}

// The mountinfo line for the topmost mount at `mountpoint`: the fields up to
// the "-" separator (index of the separator in `dash`), or nullopt.
struct MountinfoLine {
  std::vector<std::string_view> fields;
  size_t dash = 0;
};
std::optional<MountinfoLine> TopmostMountAt(std::string_view mountinfo,
                                            std::string_view mountpoint) {
  // The fields before the optional ones are mount ID, parent ID, major:minor,
  // root, mount point and mount options (show_mountinfo,
  // fs/proc_namespace.c:143-156, Linux v7.3-rc7; proc_pid_mountinfo(5) fields
  // 1 to 6), so indexes 0 to 5; the optional fields, then the "-" separator,
  // follow from index 6.
  // Pinned: MountinfoFactsTest.ALineHasTheIdTheTypeAndTheSource
  constexpr size_t kMountinfoFixedFields = 6;
  // The mount point is the fifth field, index 4: it follows mount ID, parent
  // ID, major:minor and root (show_mountinfo prints it with seq_path_root,
  // fs/proc_namespace.c:151; proc_pid_mountinfo(5) field 5).
  // Pinned: MountFlagFactsTest.ARemountKeepsOnlyTheAtimeModeItDoesNotName
  constexpr size_t kMountinfoMountPointField = 4;
  std::optional<MountinfoLine> found;
  for (std::string_view line : absl::StrSplit(mountinfo, '\n')) {
    std::vector<std::string_view> fields =
        absl::StrSplit(line, ' ', absl::SkipEmpty());
    if (fields.size() < kMountinfoFixedFields) continue;
    if (UnescapeMountinfoPath(fields[kMountinfoMountPointField]) !=
        mountpoint) {
      continue;
    }
    for (size_t i = kMountinfoFixedFields; i + 1 < fields.size(); ++i) {
      if (fields[i] != "-") continue;
      found = MountinfoLine{.fields = std::move(fields), .dash = i};
      break;
    }
  }
  return found;
}

// The per-mount flags a remount keeps, from a mountinfo line's mount options
// (MS_REMOUNT resets what it is not given, path_mount in fs/namespace.c,
// Linux v7.3-rc7): nosuid, nodev, noexec, nosymfollow, and the atime mode
// (noatime, relatime or strictatime, and nodiratime), named always: a
// remount keeps it by itself only when it names none of them.
// Pinned: MountFlagFactsTest.ARemountKeepsOnlyTheAtimeModeItDoesNotName
uint64_t KeptPerMountFlags(std::string_view options) {
  static constexpr std::pair<std::string_view, uint64_t> kKept[] = {
      {"nosuid", MS_NOSUID},           {"nodev", MS_NODEV},
      {"noexec", MS_NOEXEC},           {"noatime", MS_NOATIME},
      {"nodiratime", MS_NODIRATIME},   {"relatime", MS_RELATIME},
      {"nosymfollow", MS_NOSYMFOLLOW},
  };
  uint64_t flags = 0;
  for (std::string_view option : absl::StrSplit(options, ',')) {
    for (const auto &[name, flag] : kKept) {
      if (option == name) flags |= flag;
    }
  }
  // Strict atime is shown as neither noatime nor relatime (show_vfsmnt_opts,
  // fs/proc_namespace.c, Linux v7.3-rc7).
  // Pinned: MountFlagFactsTest.ARemountKeepsOnlyTheAtimeModeItDoesNotName
  if ((flags & (MS_NOATIME | MS_RELATIME)) == 0) flags |= MS_STRICTATIME;
  return flags;
}

}  // namespace

bool IsMountHelperName(std::string_view name) {
  return name == kMountHelperName || name == kMountFuseHelperName;
}

bool IsUmountHelperName(std::string_view name) {
  return name == kUmountFuseDcfsHelperName || name == kUmountFuseHelperName;
}

namespace {

// Whether a word of the command line is an operand (a path, a device, a
// lone `-`), not an option.
bool IsOperand(const std::string &word) {
  return word.size() < 2 || word[0] != '-';
}

// The word after the one at args[i], taken as the argument of option -flag:
// i moves on to it; none is an error saying so.
absl::StatusOr<std::string> NextWord(char flag,
                                     std::span<const std::string> args,
                                     size_t &i) {
  if (i + 1 >= args.size()) {
    return InvalidArgumentErrorBuilder()
           << "Option -" << flag << " needs an argument";
  }
  return args[++i];
}

// Whether the long option `name` of umount(8) takes an argument.
bool UmountLongTakesArgument(std::string_view name) {
  return name == "--namespace" || name == "--types" || name == "--test-opts";
}

// A long option: forwarded, with its argument if it takes one (attached by
// `=` or as the next word).
void ReadUmountLongOption(UmountArgs &parsed, std::span<const std::string> args,
                          size_t &i) {
  const std::string &arg = args[i];
  std::string_view name = std::string_view(arg).substr(0, arg.find('='));
  if (name == "--lazy") parsed.lazy = true;
  if (name == "--verbose") parsed.verbose = true;
  if (name == "--namespace") parsed.other_namespace = true;
  parsed.forwarded.push_back(arg);
  if (!absl::StrContains(arg, '=') && UmountLongTakesArgument(name) &&
      i + 1 < args.size()) {
    parsed.forwarded.push_back(args[++i]);
  }
}

// -V is ours; -l and -N change what the helper does; the rest are the
// unmount's own.
void NoteUmountShortFlag(UmountArgs &parsed, char flag) {
  if (flag == 'V') parsed.version = true;
  if (flag == 'l') parsed.lazy = true;
  if (flag == 'v') parsed.verbose = true;
  if (flag == 'N') parsed.other_namespace = true;
}

// Whether the short option -flag of umount(8) takes an argument.
bool UmountShortTakesArgument(char flag) {
  return flag == 't' || flag == 'N' || flag == 'O';
}

// A bundle of short options (-lf), ended by one that takes an argument,
// given attached (-tfuse.dcfs) or as the next word.
absl::Status ReadUmountShortOptions(UmountArgs &parsed,
                                    std::span<const std::string> args,
                                    size_t &i) {
  const std::string &arg = args[i];
  parsed.forwarded.push_back(arg);
  for (size_t j = 1; j < arg.size(); ++j) {
    char flag = arg[j];
    NoteUmountShortFlag(parsed, flag);
    if (!UmountShortTakesArgument(flag)) continue;
    if (j + 1 < arg.size()) return absl::OkStatus();
    absl::StatusOr<std::string> value = NextWord(flag, args, i);
    if (!value.ok()) return MarkUsageError(value.status());
    parsed.forwarded.push_back(*std::move(value));
    return absl::OkStatus();
  }
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<UmountArgs> ParseUmountArgs(std::span<const std::string> args) {
  UmountArgs parsed;
  std::vector<std::string> operands;
  for (size_t i = 0; i < args.size(); ++i) {
    if (IsOperand(args[i])) {
      operands.push_back(args[i]);
    } else if (args[i][1] == '-') {
      ReadUmountLongOption(parsed, args, i);
    } else {
      absl::Status read = ReadUmountShortOptions(parsed, args, i);
      if (!read.ok()) return read;
    }
  }
  if (parsed.version) return parsed;
  if (operands.size() != 1) {
    return MarkUsageError(InvalidArgumentErrorBuilder()
                          << "Expected one mount point, got "
                          << operands.size());
  }
  parsed.target = operands[0];
  return parsed;
}

namespace {

// The options of a -o list, split at its commas, except those inside double
// quotes that open right after an option's `=`: the MLS range of a
// dcfs.context label has one (dcfs.context="a:s0:c1,c2"), which libmount
// hands the helper whole (mount_libmount_options_test) and the kernel's
// SELinux parser reads the same way. A quote anywhere else is the value's:
// a cache path with one is what it was. A quote that opens a value and never
// closes would swallow the options after it, so it is a usage error naming
// the option.
absl::StatusOr<std::vector<std::string_view>> SplitOptions(
    std::string_view list) {
  std::vector<std::string_view> options;
  size_t start = 0;
  bool named = false;  // The `=` of the option at `start` was seen.
  for (size_t i = 0; i < list.size(); ++i) {
    if (list[i] == '=' && !named) {
      named = true;
      if (i + 1 < list.size() && list[i + 1] == '"') {
        size_t close = list.find('"', i + 2);
        if (close == std::string_view::npos) {
          return InvalidArgumentErrorBuilder()
                 << "Option " << list.substr(start, i - start)
                 << ": the double quote is never closed";
        }
        i = close;
      }
    } else if (list[i] == ',') {
      options.push_back(list.substr(start, i - start));
      start = i + 1;
      named = false;
    }
  }
  options.push_back(list.substr(start));
  return options;
}

// The -o list `list`, split at its commas, added to the options.
absl::Status AddOptionList(HelperArgs &parsed, std::string_view list) {
  ASSIGN_OR_RETURN(std::vector<std::string_view> options, SplitOptions(list));
  for (std::string_view option : options) {
    if (!option.empty()) parsed.options.emplace_back(option);
  }
  return absl::OkStatus();
}

// The flags that take no argument: -s, -f, -n, -v and -V. False for any
// other.
bool NoteHelperSwitch(HelperArgs &parsed, char flag) {
  switch (flag) {
    case 's':
      parsed.sloppy = true;
      return true;
    case 'f':
      parsed.fake = true;
      return true;
    case 'n':
      parsed.no_mtab = true;
      return true;
    case 'v':
      ++parsed.verbose;
      return true;
    case 'V':
      parsed.version = true;
      return true;
    default:
      return false;
  }
}

// Whether -flag of the mount helper takes an argument: -o (the options), -N
// (the namespace) and -t (the fstype's subtype).
bool HelperFlagTakesArgument(char flag) {
  switch (flag) {
    case 'o':
    case 'N':
    case 't':
      return true;
    default:
      return false;
  }
}

// The argument of the flag at arg[j] (-o, -N or -t): what follows it in the
// word (-oro), else the next word (-o ro).
absl::StatusOr<std::string> HelperFlagValue(const std::string &arg, size_t j,
                                            std::span<const std::string> args,
                                            size_t &i) {
  if (j + 1 < arg.size()) return arg.substr(j + 1);
  return NextWord(arg[j], args, i);
}

// A bundle of flags (-sfnv), ended by one that takes an argument.
absl::Status ReadHelperFlags(HelperArgs &parsed,
                             std::span<const std::string> args, size_t &i) {
  const std::string &arg = args[i];
  for (size_t j = 1; j < arg.size(); ++j) {
    char flag = arg[j];
    if (NoteHelperSwitch(parsed, flag)) continue;
    if (!HelperFlagTakesArgument(flag)) {
      return InvalidArgumentErrorBuilder()
             << "Unknown option -" << flag << " in " << arg;
    }
    ASSIGN_OR_RETURN(std::string value, HelperFlagValue(arg, j, args, i));
    if (flag == 'o') RETURN_IF_ERROR(AddOptionList(parsed, value));
    if (flag == 'N') parsed.mount_namespace = std::move(value);
    // -t TYPE (the fstype's subtype) names nothing dcfs needs.
    break;
  }
  return absl::OkStatus();
}

// SOURCE and MOUNTPOINT: exactly two operands.
absl::Status TakeSourceAndMountpoint(HelperArgs &parsed,
                                     std::vector<std::string> &operands) {
  if (operands.empty()) {
    return InvalidArgumentErrorBuilder() << "Missing SOURCE and MOUNTPOINT";
  }
  if (operands.size() < 2) {
    return InvalidArgumentErrorBuilder() << "Missing MOUNTPOINT";
  }
  if (operands.size() > 2) {
    return InvalidArgumentErrorBuilder()
           << "Unexpected argument " << operands[2];
  }
  parsed.spec = operands[0];
  parsed.source = std::move(operands[0]);
  parsed.mountpoint = std::move(operands[1]);
  return absl::OkStatus();
}

absl::StatusOr<HelperArgs> ParseHelperArgsImpl(
    std::span<const std::string> args) {
  HelperArgs parsed;
  std::vector<std::string> operands;
  for (size_t i = 0; i < args.size(); ++i) {
    if (IsOperand(args[i])) {
      operands.push_back(args[i]);
    } else {
      RETURN_IF_ERROR(ReadHelperFlags(parsed, args, i));
    }
  }
  if (parsed.version) return parsed;
  RETURN_IF_ERROR(TakeSourceAndMountpoint(parsed, operands));
  return parsed;
}

// The request in `flags` that the mount(8) option `option` (nosuid, suid,
// nodev, dev, noexec or exec) is about, or null for another option.
FlagRequest *GenericFlagRequest(MountFlagRequest &flags,
                                std::string_view option) {
  if (option == "nosuid" || option == "suid") return &flags.nosuid;
  if (option == "nodev" || option == "dev") return &flags.nodev;
  if (option == "noexec" || option == "exec") return &flags.noexec;
  return nullptr;
}

// What SplitHelperOptionsImpl has read so far.
struct OptionScan {
  HelperOptions split;
  std::optional<std::string_view> bare_allow_other;
  // The read-only flag after the last of ro, rw and dcfs.ro, in order: what a
  // remount applies.
  std::optional<bool> ordered_read_only;
  bool ro_named = false;
};

// The name and the value of a dcfs option, as written after "dcfs.":
// NAME or NAME=VALUE.
struct NameValue {
  std::string_view name;
  std::optional<std::string_view> value;
};

NameValue SplitNameValue(std::string_view rest) {
  if (size_t eq = rest.find('='); eq != std::string_view::npos) {
    return {.name = rest.substr(0, eq), .value = rest.substr(eq + 1)};
  }
  return {.name = rest, .value = std::nullopt};
}

// The path of dcfs.cache_db=PATH.
absl::StatusOr<std::string> CacheDbPath(std::string_view option,
                                        std::optional<std::string_view> value) {
  if (!value.has_value() || value->empty()) {
    return BadOption(option, "needs a path");
  }
  return std::string(*value);
}

// The label of dcfs.context=LABEL, with one pair of double quotes taken off.
absl::StatusOr<std::string> ContextLabel(
    std::string_view option, std::optional<std::string_view> value) {
  if (!value.has_value() || value->empty()) {
    return BadOption(option, "needs a label");
  }
  std::string_view label = *value;
  if (label.size() >= 2 && label.front() == '"' && label.back() == '"') {
    label = label.substr(1, label.size() - 2);
  }
  if (label.empty()) return BadOption(option, "needs a label");
  return std::string(label);
}

// The name of dcfs.mountpoints=NAME: one name of SOURCE's root, the bind
// lines of the deployments this serves are over names there (dcfs(8),
// "Binding a raw directory over its name"), and a name of the root is found
// without a path walk.
absl::StatusOr<std::string> MountpointName(
    std::string_view option, std::optional<std::string_view> value) {
  if (!value.has_value() || value->empty() || *value == "." || *value == ".." ||
      absl::StrContains(*value, '/')) {
    return BadOption(option,
                     "needs a name in SOURCE's root (no '/', not . or ..)");
  }
  return std::string(*value);
}

// A dcfs option that is a flag of the daemon (dcfs.v=2, ...): added to
// `split.flags` with its value, or refused.
absl::Status AddFlagOption(HelperOptions &split, std::string_view option,
                           const NameValue &nv) {
  if (nv.name == "allow_other") return AllowOtherRefused(option);
  if (!absl::c_contains(kSettableFlags, nv.name)) {
    return InvalidArgumentErrorBuilder()
           << "Unknown option " << option << " (dcfs options are "
           << "dcfs.ro, dcfs.foreground, dcfs.cache_db, "
              "dcfs.context, dcfs.mountpoints, "
              "dcfs.stderrthreshold, dcfs.minloglevel, dcfs.v and "
              "dcfs.vmodule)";
  }
  if (!nv.value.has_value()) return BadOption(option, "needs a value");
  split.flags.emplace_back(std::string(nv.name), std::string(*nv.value));
  return absl::OkStatus();
}

// An option the underlying mount knows (not remount, allow_other or dcfs.*):
// ro and rw are the VFS read-only flag, which dcfs.ro also sets: the kernel
// applies them in order, so the last one wins (vfs_parse_sb_flag,
// fs/fs_context.c, Linux v6.18). A remount acts on the last of them; a first
// mount reads ro as dcfs.ro, and a rw after dcfs.ro changes nothing. The
// generic flags are requests; every one is kept among the native options.
// Pinned: MountOptionsFactsTest.TheLastOfRoAndRwWins
void ScanNativeOption(OptionScan &scan, const std::string &option) {
  if (option == "ro" || option == "rw") {
    scan.ordered_read_only = option == "ro";
  }
  if (option == "ro") scan.ro_named = true;
  if (FlagRequest *request =
          GenericFlagRequest(scan.split.mount_flags, option)) {
    *request = option.starts_with("no") ? FlagRequest::kStricter
                                        : FlagRequest::kLooser;
  }
  scan.split.native_options.push_back(option);
}

// A dcfs.NAME[=VALUE] option.
absl::Status ScanDcfsOption(OptionScan &scan, const std::string &option) {
  HelperOptions &split = scan.split;
  NameValue nv =
      SplitNameValue(std::string_view(option).substr(kDcfsPrefix.size()));
  if (nv.name == "ro") {
    ASSIGN_OR_RETURN(split.read_only, ParseBoolOption(option, nv.value));
    scan.ordered_read_only = split.read_only;
  } else if (nv.name == "foreground") {
    ASSIGN_OR_RETURN(split.foreground, ParseBoolOption(option, nv.value));
  } else if (nv.name == "cache_db") {
    ASSIGN_OR_RETURN(split.cache_db, CacheDbPath(option, nv.value));
  } else if (nv.name == "context") {
    ASSIGN_OR_RETURN(split.context, ContextLabel(option, nv.value));
  } else if (nv.name == "mountpoints") {
    ASSIGN_OR_RETURN(std::string name, MountpointName(option, nv.value));
    split.mountpoints.push_back(std::move(name));
  } else {
    return AddFlagOption(split, option, nv);
  }
  return absl::OkStatus();
}

// What a remount and a first mount each do with what was read.
void SettleRemountOrFirstMount(OptionScan &scan) {
  HelperOptions &split = scan.split;
  if (split.remount) {
    if (scan.ordered_read_only.has_value()) {
      split.read_only = *scan.ordered_read_only;
    }
    // A remount changes only dcfs.ro: the generic flags stay among the
    // options of the underlying mount it ignores with a warning.
    split.mount_flags = {};
    return;
  }
  // russ, 2026-12-21: "the mount helper may apply mount's generic flags
  // to make our mount stricter, yes." A first mount takes them as
  // requests (ApplyRequest), and ro as dcfs.ro, the same MS_RDONLY in the
  // stricter direction: none is an option of the underlying mount.
  if (scan.ro_named) split.read_only = true;
  std::erase_if(split.native_options, [](const std::string &option) {
    MountFlagRequest unused;
    return option == "ro" || GenericFlagRequest(unused, option) != nullptr;
  });
}

// A first mount is not a mount of anything underneath: an option for one that
// mount(8) did not add itself is refused, by name.
absl::Status RefuseUnhonoredNativeOptions(const HelperOptions &split) {
  std::vector<std::string> unhonored = UnhonoredNativeOptions(split);
  if (unhonored.empty()) return absl::OkStatus();
  return InvalidArgumentErrorBuilder()
         << "Options " << absl::StrJoin(unhonored, ", ")
         << " are for the underlying mount, which dcfs does "
            "not make: remove them, or remount the filesystem yourself "
            "(dcfs.ro makes the dcfs mount read-only)";
}

absl::StatusOr<HelperOptions> SplitHelperOptionsImpl(
    std::span<const std::string> options) {
  OptionScan scan;
  for (const std::string &option : options) {
    if (option.empty()) continue;
    if (option == "remount") {
      scan.split.remount = true;
    } else if (option == "allow_other") {
      // A line that names it is refused; libmount's remount carries the
      // mount's own, which is neither an error nor an option of the
      // underlying mount.
      scan.bare_allow_other = option;
    } else if (!absl::StartsWith(option, kDcfsPrefix)) {
      ScanNativeOption(scan, option);
    } else {
      RETURN_IF_ERROR(ScanDcfsOption(scan, option));
    }
  }
  SettleRemountOrFirstMount(scan);
  if (scan.split.remount) return std::move(scan.split);
  if (scan.bare_allow_other.has_value()) {
    return AllowOtherRefused(*scan.bare_allow_other);
  }
  RETURN_IF_ERROR(RefuseUnhonoredNativeOptions(scan.split));
  return std::move(scan.split);
}

}  // namespace

absl::StatusOr<HelperArgs> ParseHelperArgs(std::span<const std::string> args) {
  absl::StatusOr<HelperArgs> parsed = ParseHelperArgsImpl(args);
  if (!parsed.ok()) parsed = MarkUsageError(parsed.status());
  return parsed;
}

absl::StatusOr<HelperOptions> SplitHelperOptions(
    std::span<const std::string> options) {
  absl::StatusOr<HelperOptions> split = SplitHelperOptionsImpl(options);
  if (!split.ok()) split = MarkUsageError(split.status());
  return split;
}

std::vector<std::string> UnhonoredNativeOptions(const HelperOptions &options) {
  std::vector<std::string> unhonored;
  for (const std::string &option : options.native_options) {
    static constexpr std::string_view kMountOwn[] = {
        "rw",   "defaults", "nofail", "_netdev", "noauto", "auto",
        "user", "users",    "owner",  "group",   "nouser"};
    if (absl::StartsWith(option, "x-") || absl::c_contains(kMountOwn, option)) {
      continue;
    }
    // In a remount `ro` is the VFS read-only flag, which dcfs applies
    // (read_only), not an option of the underlying mount.
    if (options.remount && option == "ro") continue;
    unhonored.push_back(option);
  }
  // A label cannot change in a remount (the kernel's selinux_sb_remount
  // refuses a different one), and libmount merges fstab's line into every
  // remount: it is ignored, as the options of the underlying mount are.
  if (options.remount && options.context.has_value()) {
    unhonored.push_back(absl::StrCat("dcfs.context=", *options.context));
  }
  return unhonored;
}

absl::Status MarkUsageError(absl::Status status) {
  if (!status.ok()) status.SetPayload(kUsageTypeUrl, absl::Cord("usage"));
  return status;
}

absl::Status ApplyFlagOption(const std::string &name,
                             const std::string &value) {
  absl::CommandLineFlag *flag = absl::FindCommandLineFlag(name);
  if (flag == nullptr) {
    return InternalErrorBuilder() << "No flag " << name << " to set";
  }
  std::string error;
  if (!flag->ParseFrom(value, &error)) {
    return MarkUsageError(InvalidArgumentErrorBuilder()
                          << "Option dcfs." << name << "=" << value << ": "
                          << error);
  }
  return absl::OkStatus();
}

absl::Status NativeMountError(int exit_status, std::string_view message) {
  absl::Status status = FailedPreconditionErrorBuilder() << message;
  status.SetPayload(kMountExitStatusTypeUrl,
                    absl::Cord(absl::StrCat(exit_status)));
  return status;
}

int ExitStatusFor(const absl::Status &status) {
  // An exit status is eight bits: exit(3) returns only status & 0xFF to the
  // parent, as does the kernel's exit_group (kernel/exit.c:1140, Linux
  // v7.3-rc7), so a payload of 256 or more is not a status. It is also one
  // more than the largest value EncodeStartupReport's single byte holds.
  // Pinned: ProcessEndFactsTest.AnExitStatusIsEightBits
  constexpr int kExitStatusLimit = 256;
  if (std::optional<absl::Cord> payload =
          status.GetPayload(kMountExitStatusTypeUrl);
      payload.has_value()) {
    int exit_status = 0;
    if (absl::SimpleAtoi(std::string(*payload), &exit_status) &&
        exit_status > 0 && exit_status < kExitStatusLimit) {
      return exit_status;
    }
  }
  return status.GetPayload(kUsageTypeUrl).has_value() ? 1 : kMountExitFailure;
}

absl::StatusOr<int> DaemonOutcome(const absl::Status &served,
                                  std::string_view init_refusal) {
  if (GetErrnoFromStatus(served).value_or(0) == EPROTO &&
      !init_refusal.empty()) {
    return InternalErrorBuilder()
           << "dcfs refused the kernel's FUSE_INIT: " << init_refusal;
  }
  RETURN_IF_ERROR(served) << "while serving the mount";
  return EXIT_SUCCESS;
}

std::string EncodeStartupReport(const StartupReport &report) {
  if (report.ready) return "R";
  std::string bytes = "E";
  bytes.push_back(static_cast<char>(report.exit_status));
  bytes += report.message;
  return bytes;
}

std::string EncodeStartupWarning(std::string_view warning) {
  return absl::StrCat("W", warning.size(), ":", warning);
}

namespace {

StartupReport UnintelligibleReport() {
  return {.ready = false,
          .exit_status = kMountExitFailure,
          .message = "dcfs sent an unintelligible startup report"};
}

}  // namespace

StartupReport DecodeStartupReport(std::string_view bytes) {
  std::vector<std::string> warnings;
  while (absl::ConsumePrefix(&bytes, "W")) {
    size_t colon = bytes.find(':');
    size_t length = 0;
    if (colon == std::string_view::npos ||
        !absl::SimpleAtoi(bytes.substr(0, colon), &length) ||
        length > bytes.size() - colon - 1) {
      return UnintelligibleReport();
    }
    warnings.emplace_back(bytes.substr(colon + 1, length));
    bytes.remove_prefix(colon + 1 + length);
  }
  if (bytes.empty()) {
    return {.ready = false,
            .exit_status = kMountExitFailure,
            .message = "dcfs exited before it was ready",
            .warnings = std::move(warnings),
            .unreported = true};
  }
  if (bytes[0] == 'R') {
    return {.ready = true, .message = "", .warnings = std::move(warnings)};
  }
  if (bytes[0] == 'E' && bytes.size() >= 2) {
    return {.ready = false,
            .exit_status = static_cast<unsigned char>(bytes[1]),
            .message = std::string(bytes.substr(2)),
            .warnings = std::move(warnings)};
  }
  return UnintelligibleReport();
}

std::optional<MountEntry> TopmostMountEntry(std::string_view mountinfo,
                                            std::string_view mountpoint) {
  std::optional<MountinfoLine> line = TopmostMountAt(mountinfo, mountpoint);
  if (!line.has_value()) return std::nullopt;
  return MountEntry{.mount_id = std::string(line->fields[0]),
                    .device = std::string(line->fields[2]),
                    .fstype = std::string(line->fields[line->dash + 1])};
}

std::optional<std::string> MountDeviceOfFuseDcfs(std::string_view mountinfo,
                                                 std::string_view mountpoint) {
  std::optional<MountEntry> entry = TopmostMountEntry(mountinfo, mountpoint);
  if (!entry.has_value() || entry->fstype != "fuse.dcfs") return std::nullopt;
  return entry->device;
}

namespace {

// <dir>/<major>_<minor><suffix>: a file of the daemon of the mount on `device`.
std::string DaemonFilePath(std::string_view device, std::string_view dir,
                           std::string_view suffix) {
  return absl::StrCat(dir, "/", absl::StrReplaceAll(device, {{":", "_"}}),
                      suffix);
}

}  // namespace

std::string DaemonLockPath(std::string_view device, std::string_view dir) {
  return DaemonFilePath(device, dir, ".lock");
}

std::optional<unsigned long> RemountFlags(std::string_view mountinfo,
                                          std::string_view mountpoint,
                                          bool read_only) {
  std::optional<MountinfoLine> line = TopmostMountAt(mountinfo, mountpoint);
  if (!line.has_value() || line->fields[line->dash + 1] != "fuse.dcfs") {
    return std::nullopt;
  }
  // Mount options: the sixth field (proc_pid_mountinfo(5)).
  constexpr size_t kMountOptionsField = 5;
  unsigned long flags =
      MS_REMOUNT | KeptPerMountFlags(line->fields[kMountOptionsField]);
  if (read_only) flags |= MS_RDONLY;
  return flags;
}

bool MountReadOnly(std::string_view mountinfo, std::string_view mountpoint) {
  std::optional<MountinfoLine> line = TopmostMountAt(mountinfo, mountpoint);
  // Mount options, the sixth field (proc_pid_mountinfo(5)), start with "ro"
  // or "rw" (show_mountinfo's show_vfsmnt_opts, fs/proc_namespace.c, Linux
  // v7.3-rc7).
  // Pinned: MountFlagFactsTest.ARemountKeepsOnlyTheAtimeModeItDoesNotName
  constexpr size_t kMountOptionsField = 5;
  if (!line.has_value()) return false;
  std::string_view options = line->fields[kMountOptionsField];
  return options.substr(0, options.find(',')) == "ro";
}

bool SuperblockReadOnly(std::string_view mountinfo,
                        std::string_view mountpoint) {
  std::optional<MountinfoLine> line = TopmostMountAt(mountinfo, mountpoint);
  // The super options are the third field after the separator, after the
  // filesystem type and the source, and start with "ro" or "rw"
  // (show_mountinfo, fs/proc_namespace.c, Linux v7.3-rc7, prints them for
  // every mount). A line without them is no kernel's; taken as read-write,
  // it only costs a remount its sync.
  // Pinned: MountFlagFactsTest.ARemountKeepsOnlyTheAtimeModeItDoesNotName
  constexpr size_t kSuperOptionsAfterDash = 3;
  if (!line.has_value() ||
      line->fields.size() <= line->dash + kSuperOptionsAfterDash) {
    return false;
  }
  std::string_view super = line->fields[line->dash + kSuperOptionsAfterDash];
  return super.substr(0, super.find(',')) == "ro";
}

}  // namespace dcfs
