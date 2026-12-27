// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The options of a mount and what each comes to: SplitHelperOptions and
// UnhonoredNativeOptions (dcfs/mount_dcfs.cc, as they are), for crux-llvm.
// Three proofs: for one option of any LEAST_BYTES to MOST_BYTES bytes; with
// VALUES, for one that starts as each of kNames and goes on with as many; and
// with SPELLED, for every two of the options in kSpelled, in either order.
//
// Proved, for a first mount and for a remount:
// - no option is dropped in silence: one is refused, or it is in what is
//   answered, or a later one of the same kind replaces it (cache_db, context,
//   foreground, ro and rw, and each generic flag), or it is one of the few that
//   change nothing: an empty one, and in a remount allow_other;
// - of a first mount what is left among the native options is mount(8)'s own
//   (kMountOwn and x-*); in a remount UnhonoredNativeOptions, which dcfs warns
//   of, names every other one and the label;
// - the answer is the reference's: which options are refused, the value of
//   each, whole, the last one where one replaces another, and all of
//   mountpoints= and of the logging flags, in their order;
// - a refusal is InvalidArgument, marked as a usage error (exit status 1).
//
// Not covered: longer options but those of kNames and kSpelled; three or more
// (from one to the next the answer so far is all that is kept); the words of a
// refusal; that no byte is read before it is written (any_heap_stub.cc and
// ANY_STACK_REWRITE give such a byte any value).

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/types/optional_ref.h"
#include "dcfs/mount_dcfs.h"
#include "dcfs/mount_flags.h"
#include "tools/parser_proof/text_harness.h"
#include "tools/parser_proof/usage_ghost.h"
#include "tools/parser_proof/words_harness.h"

namespace dcfs {
namespace {

// The options that are for mount(8), or that it adds, and dcfs passes over.
constexpr auto kMountOwn = std::to_array<std::string_view>(
    {"rw", "defaults", "nofail", "_netdev", "noauto", "auto", "user", "users",
     "owner", "group", "nouser"});
constexpr auto kLoggingFlags = std::to_array<std::string_view>(
    {"stderrthreshold", "minloglevel", "v", "vmodule"});

template <size_t kCount>
bool IsOneOf(std::string_view text,
             const std::array<std::string_view, kCount> &all) {
  bool is = false;
  for (std::string_view name : all) is |= SameText(text, name);
  return is;
}

// What the options so far come to.
struct Expected {
  bool refused = false;
  bool allow_other = false;
  HelperOptions options;
};

// The request of mount(8)'s option `text`, if it is one of the generic flags.
struct Generic {
  std::string_view stricter;
  std::string_view looser;
  FlagRequest MountFlagRequest::*flag;
};
constexpr auto kGeneric = std::to_array<Generic>(
    {{.stricter = "nosuid",
      .looser = "suid",
      .flag = &MountFlagRequest::nosuid},
     {.stricter = "nodev", .looser = "dev", .flag = &MountFlagRequest::nodev},
     {.stricter = "noexec",
      .looser = "exec",
      .flag = &MountFlagRequest::noexec}});

bool IsGeneric(std::string_view text) {
  bool is = false;
  for (const Generic &generic : kGeneric) {
    is |= SameText(text, generic.stricter) || SameText(text, generic.looser);
  }
  return is;
}

// The label without the double quotes around it.
std::string_view Unquoted(std::string_view label) {
  if (label.size() < 2 || label.front() != '"' || label.back() != '"') {
    return label;
  }
  return label.substr(1, label.size() - 2);
}

bool IsNameInRoot(std::string_view name) {
  bool is = !name.empty() && !SameText(name, ".") && !SameText(name, "..");
  for (char c : name) is &= c != '/';
  return is;
}

// One of dcfs's own options, NAME or NAME=VALUE; false if it is none.
bool TakeOwn(Expected &expected, std::string_view name,
             std::optional<std::string_view> value) {
  HelperOptions &options = expected.options;
  std::string_view text = value.value_or("");
  if (SameText(name, "foreground")) {
    bool yes =
        !value.has_value() || SameText(text, "1") || SameText(text, "true");
    expected.refused |=
        !yes && !SameText(text, "0") && !SameText(text, "false");
    options.foreground = yes;
  } else if (SameText(name, "cache_db")) {
    expected.refused |= text.empty();
    options.cache_db = std::string(text);
  } else if (SameText(name, "context")) {
    expected.refused |= Unquoted(text).empty();
    options.context = std::string(Unquoted(text));
  } else if (SameText(name, "mountpoints")) {
    expected.refused |= !IsNameInRoot(text);
    options.mountpoints.emplace_back(text);
  } else if (IsOneOf(name, kLoggingFlags)) {
    expected.refused |= !value.has_value();
    options.flags.emplace_back(name, text);
  } else {
    return false;
  }
  return true;
}

// Takes the option `text`, whose first `=` is at `equals` (its size: none).
void Take(Expected &expected, std::string_view text, size_t equals) {
  HelperOptions &options = expected.options;
  if (text.empty() || expected.refused) return;
  if (SameText(text, "remount")) {
    options.remount = true;
    return;
  }
  if (SameText(text, "allow_other")) {
    expected.allow_other = true;
    return;
  }
  std::optional<std::string_view> value;
  if (equals != text.size()) value = text.substr(equals + 1);
  if (TakeOwn(expected, text.substr(0, equals), value)) return;
  if (SameText(text, "ro")) options.read_only = true;
  if (SameText(text, "rw")) options.read_only = false;
  for (const Generic &generic : kGeneric) {
    if (SameText(text, generic.stricter)) {
      options.mount_flags.*generic.flag = FlagRequest::kStricter;
    } else if (SameText(text, generic.looser)) {
      options.mount_flags.*generic.flag = FlagRequest::kLooser;
    }
  }
  options.native_options.emplace_back(text);
}

bool IsMountOwn(std::string_view text) {
  return IsOneOf(text, kMountOwn) ||
         (text.size() >= 2 && text[0] == 'x' && text[1] == '-');
}

// After the last option: a remount takes none of the generic flags, and a first
// mount refuses what it does not know.
void End(Expected &expected) {
  HelperOptions &options = expected.options;
  if (options.remount) {
    options.mount_flags = {};
    return;
  }
  expected.refused |= expected.allow_other;
  std::vector<std::string> left;
  for (const std::string &option : options.native_options) {
    if (SameText(option, "ro") || IsGeneric(option)) continue;
    expected.refused |= !IsMountOwn(option);
    left.push_back(option);
  }
  options.native_options = std::move(left);
}

void CheckValue(absl::optional_ref<const std::string> told,
                absl::optional_ref<const std::string> expected,
                std::string_view what) {
  CheckText(told.has_value() == expected.has_value(), what);
  if (!told.has_value() || !expected.has_value()) return;
  CheckText(SameText(*told, *expected), what);
}

void CheckOptions(const HelperOptions &told, const HelperOptions &expected) {
  CheckText(told.remount == expected.remount, "remount");
  CheckText(told.read_only == expected.read_only, "read-only");
  CheckText(told.foreground == expected.foreground, "foreground");
  CheckText(told.mount_flags.nosuid == expected.mount_flags.nosuid, "nosuid");
  CheckText(told.mount_flags.nodev == expected.mount_flags.nodev, "nodev");
  CheckText(told.mount_flags.noexec == expected.mount_flags.noexec, "noexec");
  CheckValue(told.cache_db, expected.cache_db, "cache-db");
  CheckValue(told.context, expected.context, "context");
  CheckTexts(told.mountpoints, expected.mountpoints, "mountpoints");
  CheckTexts(told.native_options, expected.native_options, "native");
  CheckText(told.flags.size() == expected.flags.size(), "flags");
  if (told.flags.size() != expected.flags.size()) return;
  for (size_t i = 0; i < told.flags.size(); ++i) {
    CheckText(SameText(told.flags[i].first, expected.flags[i].first), "flags");
    CheckText(SameText(told.flags[i].second, expected.flags[i].second),
              "flags");
  }
}

// What a remount warns of.
void CheckUnhonored(const HelperOptions &told, const HelperOptions &expected) {
  std::vector<std::string> unhonored;
  for (const std::string &option : expected.native_options) {
    if (IsMountOwn(option) || (told.remount && SameText(option, "ro"))) {
      continue;
    }
    unhonored.push_back(option);
  }
  std::vector<std::string> answer = UnhonoredNativeOptions(told);
  if (told.remount && expected.context.has_value()) {
    std::string label = "context=";
    label += *expected.context;
    unhonored.push_back(label);
  }
  CheckTexts(answer, unhonored, "unhonored");
}

void ProveOptions(const std::vector<std::string> &options, Expected expected) {
  End(expected);

  int marked = g_usage.marked;
  absl::StatusOr<HelperOptions> split = SplitHelperOptions(options);

  CheckText(split.ok() != expected.refused, "verdict");
  if (!split.ok()) {
    CheckText(split.status().code() == absl::StatusCode::kInvalidArgument,
              "code");
  }
  CheckText(g_usage.marked - marked == (split.ok() ? 0 : 1), "usage-error");
#ifdef VACUITY_REFUSE
  if (!split.ok()) CheckText(false, "vacuity-refuse");
#endif
  if (!split.ok() || expected.refused) return;
  CheckOptions(*split, expected.options);
  CheckUnhonored(*split, expected.options);
#ifdef VACUITY_ACCEPT
  CheckText(false, "vacuity-accept");
#endif
}

#ifdef SPELLED

constexpr auto kSpelled =
    std::to_array<std::string_view>({"remount",
                                     "allow_other",
                                     "ro",
                                     "rw",
                                     "nosuid",
                                     "suid",
                                     "nodev",
                                     "dev",
                                     "noexec",
                                     "exec",
                                     "defaults",
                                     "x-systemd.requires-mounts-for=/raw",
                                     "noatime",
                                     "foreground",
                                     "foreground=0",
                                     "cache_db=/var/lib/dcfs/a.db",
                                     "cache_db=/b",
                                     "context=\"u:r:t:s0:c1,c2\"",
                                     "context=a",
                                     "mountpoints=a",
                                     "mountpoints=.snapraid",
                                     "mountpoints=a/b",
                                     "v=2",
                                     "vmodule=a=1",
                                     "stderrthreshold=0"});

void ProvePair(std::string_view first, std::string_view second) {
  std::vector<std::string> options;
  options.reserve(2);
  Expected expected;
  for (std::string_view option : {first, second}) {
    options.emplace_back(option);
    size_t equals = 0;
    while (equals < option.size() && option[equals] != '=') ++equals;
    Take(expected, option, equals);
  }
  ProveOptions(options, std::move(expected));
}

// The pairs whose first one is of the part PART.
void ProveAll() {
  constexpr size_t kParts = 5;
  for (size_t i = PART; i < kSpelled.size(); i += kParts) {
    for (std::string_view second : kSpelled) ProvePair(kSpelled[i], second);
  }
}

#else

// The option `start` and then any `kLength` bytes, of a first mount or of a
// remount; the first `=` of it all is at `equals`.
template <size_t kLength>
void ProveOption(std::string_view start, size_t equals, bool remount) {
  AnyText<kLength> text;
  std::string option(start);
  option.append(text.view());
  bool has = true;
  for (size_t i = 0; i < equals; ++i) has &= option[i] != '=';
  if (equals < option.size()) has &= option[equals] == '=';
  AssumeText(has);

  std::vector<std::string> options;
  options.reserve(2);
  Expected expected;
  if (remount) {
    options.emplace_back("remount");
    expected.options.remount = true;
  }
  options.push_back(option);
  Take(expected, option, equals);
  ProveOptions(options, std::move(expected));
}

// Calls `prove` in a path of its own for each length from LEAST_BYTES to
// MOST_BYTES, and a first mount and a remount.
template <typename Prove, size_t... kMore>
void ForEachCase(Prove prove, std::index_sequence<kMore...>) {
  auto either = [&]<size_t kLength>() {
    bool first_mount = Either();
    if (!first_mount && !Either()) return false;
    prove.template operator()<kLength>(!first_mount);
    return true;
  };
  static_cast<void>((either.template operator()<LEAST_BYTES + kMore>() || ...));
}
constexpr auto kLengths =
    std::make_index_sequence<MOST_BYTES - LEAST_BYTES + 1>();

#ifdef VALUES

constexpr auto kNames = std::to_array<std::string_view>(
    {"foreground=", "cache_db=", "context=", "mountpoints=", "minloglevel=",
     "x-", "nosuid", "remount"});

void ProveAll() {
  for (std::string_view name : kNames) {
    if (!Either()) continue;
    ForEachCase(
        [&]<size_t kLength>(bool remount) {
          size_t equals = name.size();
          if (name.back() == '=') --equals;
          for (; equals <= name.size() + kLength; ++equals) {
            if (!Either()) continue;
            ProveOption<kLength>(name, equals, remount);
            return;
          }
        },
        kLengths);
    return;
  }
}

#else

void ProveAll() {
  ForEachCase(
      []<size_t kLength>(bool remount) {
        for (size_t equals = 0; equals <= kLength; ++equals) {
          if (!Either()) continue;
          ProveOption<kLength>("", equals, remount);
          return;
        }
      },
      kLengths);
}

#endif

#endif

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::ProveAll();
  return 0;
}
