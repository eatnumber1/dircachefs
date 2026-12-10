// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/mount_options.h"

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "dcfs/status.h"

namespace dcfs {
namespace {

bool IsOctalDigit(char c, char highest) { return c >= '0' && c <= highest; }

// The byte `\ooo` names when `rest` starts with ooo (first digit 0-3).
std::optional<char> OctalEscape(std::string_view rest) {
  constexpr int kOctalBase = 8;
  constexpr size_t kDigits = 3;
  if (rest.size() < kDigits || !IsOctalDigit(rest[0], '3') ||
      !IsOctalDigit(rest[1], '7') || !IsOctalDigit(rest[2], '7')) {
    return std::nullopt;
  }
  int byte = rest[0] - '0';
  byte = (byte * kOctalBase) + (rest[1] - '0');
  byte = (byte * kOctalBase) + (rest[2] - '0');
  return static_cast<char>(byte);
}

// The options in `element` as libfuse reads them (libfuse 3,
// lib/fuse_opt.c, process_real_option_group): a backslash escapes the next
// character, `\ooo` is an octal byte, and only an unescaped comma ends an
// option. libfuse hands each option on as a C string, so a decoded NUL
// ends it there.
std::vector<std::string> LibfuseOptions(std::string_view element) {
  std::vector<std::string> options;
  options.emplace_back();
  bool ended = false;  // A decoded NUL ended the current option.
  for (size_t i = 0; i < element.size(); ++i) {
    char c = element[i];
    if (c == ',') {
      options.emplace_back();
      ended = false;
      continue;
    }
    if (c == '\\' && i + 1 < element.size()) {
      ++i;
      c = element[i];
      if (std::optional<char> byte = OctalEscape(element.substr(i))) {
        c = *byte;
        i += 2;
      }
      if (c == '\0') ended = true;
    }
    if (!ended) options.back().push_back(c);
  }
  return options;
}

// Whether `element` (comma-separated options) names `option` as libfuse
// reads it: an escaped name is the same option to libfuse, so it is to dcfs.
bool HasOption(std::string_view element, std::string_view option) {
  return absl::c_linear_search(LibfuseOptions(element), option);
}

}  // namespace

absl::StatusOr<MountOptions> BuildMountOptions(
    std::span<const std::string> fuse_opt) {
  MountOptions built;
  built.options.emplace_back(kDefaultPermissions);
  built.options.emplace_back(kAllowOther);
  for (const std::string &opt : fuse_opt) {
    if (HasDefaultPermissions(std::span<const std::string>(&opt, 1))) {
      return InvalidArgumentErrorBuilder()
             << "dcfs.fuse_opt=" << opt
             << ": default_permissions is redundant, dcfs always mounts "
                "with it";
    }
    if (HasOption(opt, kAllowOther)) {
      return InvalidArgumentErrorBuilder()
             << "dcfs.fuse_opt=" << opt
             << ": allow_other is redundant, dcfs always mounts with it";
    }
    // A dead dcfs mount stays in place and fails with ENOTCONN: unmounting
    // it would show the directory beneath, and over dcfs's own source a
    // write would then reach the backing behind dcfs's back (russ,
    // 2026-12-10).
    if (HasOption(opt, kAutoUnmount)) {
      return InvalidArgumentErrorBuilder()
             << "dcfs.fuse_opt=" << opt
             << ": auto_unmount is refused, a dead dcfs mount stays in "
                "place so nothing writes to the backing behind it";
    }
    built.options.push_back(opt);
    // See DirCacheFS::Options::max_read: DirCacheFS::Init() needs this
    // value too, to satisfy libfuse's do_init() consistency check.
    if (unsigned int max_read = 0;
        absl::StartsWith(opt, "max_read=") &&
        absl::SimpleAtoi(std::string_view(opt).substr(9), &max_read)) {
      built.max_read = max_read;
    }
  }
  return built;
}

bool HasDefaultPermissions(std::span<const std::string> options) {
  for (const std::string &element : options) {
    if (HasOption(element, kDefaultPermissions)) return true;
  }
  return false;
}

}  // namespace dcfs
