// SPDX-License-Identifier: MIT
#include "third_party/debian/tar_tree.h"

#include <algorithm>
#include <cstddef>
#include <deque>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "dcfs/status.h"

namespace dcfs::tar_tree {
namespace {

// The ustar header (POSIX.1-1988; pax, POSIX.1-2001, and GNU tar keep it).
constexpr size_t kBlock = 512;
constexpr size_t kNameAt = 0;
constexpr size_t kNameLen = 100;
constexpr size_t kSizeAt = 124;
constexpr size_t kSizeLen = 12;
constexpr size_t kChecksumAt = 148;
constexpr size_t kChecksumLen = 8;
constexpr size_t kModeAt = 100;
constexpr size_t kModeLen = 8;
constexpr size_t kMtimeAt = 136;
constexpr size_t kMtimeLen = 12;
constexpr size_t kTypeAt = 156;
constexpr size_t kLinkAt = 157;
constexpr size_t kLinkLen = 100;
constexpr size_t kMagicAt = 257;
constexpr size_t kPrefixAt = 345;
constexpr size_t kPrefixLen = 155;
// The magic of a POSIX ustar header, which has a prefix field; a GNU header
// ("ustar  ") uses that place for other fields.
constexpr std::string_view kUstarMagic("ustar\0", 6);
// The bound of the kernel's path walk, which a lane's guest uses to resolve
// these links: MAXSYMLINKS in include/linux/namei.h is 40.
constexpr int kMaxHops = 40;

// The field at `at`, up to its first NUL.
std::string_view Field(std::string_view header, size_t at, size_t len) {
  std::string_view field = header.substr(at, len);
  return field.substr(0, field.find('\0'));
}

absl::StatusOr<size_t> Octal(std::string_view header, size_t at, size_t len) {
  std::string_view digits = Field(header, at, len);
  while (digits.ends_with(' ')) digits.remove_suffix(1);
  if (digits.empty()) return InvalidArgumentErrorBuilder() << "empty number";
  size_t value = 0;
  for (char c : digits) {
    if (c < '0' || c > '7') {
      return InvalidArgumentErrorBuilder() << "bad octal digit in tar header";
    }
    value = value * 8 + static_cast<size_t>(c - '0');
  }
  return value;
}

// The sum of the header's bytes with the checksum field taken as spaces.
size_t HeaderSum(std::string_view header) {
  size_t sum = 0;
  for (size_t i = 0; i < kBlock; ++i) {
    const bool in_checksum = i >= kChecksumAt && i < kChecksumAt + kChecksumLen;
    sum += in_checksum ? ' ' : static_cast<unsigned char>(header[i]);
  }
  return sum;
}

struct Names {
  std::optional<std::string> path;
  std::optional<std::string> link;
};

// The records "<length> <key>=<value>\n" of a pax extended header (POSIX.1-2001
// pax, "Extended Header"; the length counts the whole record); only path and
// linkpath matter here (a size is refused).
absl::Status ReadPax(std::string_view data, Names &names) {
  while (!data.empty()) {
    const size_t space = data.find(' ');
    size_t length = 0;
    if (space == data.npos ||
        !absl::SimpleAtoi(data.substr(0, space), &length) ||
        length > data.size() || length <= space + 1 ||
        data[length - 1] != '\n') {
      return InvalidArgumentErrorBuilder() << "bad pax record";
    }
    const std::string_view record = data.substr(space + 1, length - space - 2);
    data.remove_prefix(length);
    if (record.starts_with("path=")) {
      names.path = std::string(record.substr(5));
    } else if (record.starts_with("linkpath=")) {
      names.link = std::string(record.substr(9));
    } else if (record.starts_with("size=")) {
      // It would override the ustar size and so the framing of the tar.
      return InvalidArgumentErrorBuilder() << "pax size is not supported";
    }
  }
  return absl::OkStatus();
}

std::vector<std::string_view> Components(std::string_view path) {
  return absl::StrSplit(path, '/', absl::SkipEmpty());
}

// "./a//b/" -> "a/b"; "." -> "".
std::string Normalize(std::string_view path) {
  std::vector<std::string_view> kept;
  for (std::string_view part : Components(path)) {
    if (part != ".") kept.push_back(part);
  }
  return absl::StrJoin(kept, "/");
}

std::string_view OutcomeName(Outcome outcome) {
  return outcome == Outcome::kLoop ? "loop" : "escape";
}

std::string Parent(std::string_view path) {
  const size_t slash = path.rfind('/');
  return std::string(slash == path.npos ? "" : path.substr(0, slash));
}

}  // namespace

absl::StatusOr<std::vector<TarEntry>> ReadTar(std::string_view data) {
  std::vector<TarEntry> entries;
  Names pending;
  for (size_t pos = 0;;) {
    if (pos == data.size()) {
      return InvalidArgumentErrorBuilder() << "tar without an end block";
    }
    if (data.size() - pos < kBlock) {
      return InvalidArgumentErrorBuilder() << "tar cut short in a header";
    }
    const std::string_view header = data.substr(pos, kBlock);
    pos += kBlock;
    if (header.find_first_not_of('\0') == header.npos) {
      // The zero blocks of the end, and the record padding after them.
      if (data.substr(pos).find_first_not_of('\0') != data.npos) {
        return InvalidArgumentErrorBuilder() << "tar data after the end block";
      }
      return entries;
    }
    ASSIGN_OR_RETURN(size_t checksum, Octal(header, kChecksumAt, kChecksumLen));
    if (checksum != HeaderSum(header)) {
      return InvalidArgumentErrorBuilder() << "tar header with a bad checksum";
    }
    ASSIGN_OR_RETURN(size_t size, Octal(header, kSizeAt, kSizeLen));
    if (size > data.size() - pos) {
      return InvalidArgumentErrorBuilder() << "tar cut short in a member";
    }
    const std::string_view body = data.substr(pos, size);
    // The last member's padding may be missing.
    pos = std::min(pos + (size + kBlock - 1) / kBlock * kBlock, data.size());

    const char type = header[kTypeAt] == '\0' ? '0' : header[kTypeAt];
    if (type == 'L' || type == 'K') {
      (type == 'L' ? pending.path : pending.link) =
          std::string(body.substr(0, body.find('\0')));
    } else if (type == 'x') {
      RETURN_IF_ERROR(ReadPax(body, pending));
    } else if (type == 'g') {
      // Global path and linkpath would apply to every member after it.
      return InvalidArgumentErrorBuilder() << "global pax header is refused";
    } else {
      std::string path(Field(header, kNameAt, kNameLen));
      if (header.substr(kMagicAt, kUstarMagic.size()) == kUstarMagic &&
          !Field(header, kPrefixAt, kPrefixLen).empty()) {
        path = absl::StrCat(Field(header, kPrefixAt, kPrefixLen), "/", path);
      }
      // The producer writes octal for both; a field in another form (base
      // 256, a pax record) is refused with the member named, not defaulted.
      const std::string name = pending.path.value_or(path);
      absl::StatusOr<size_t> mode = Octal(header, kModeAt, kModeLen);
      if (!mode.ok()) {
        return InvalidArgumentErrorBuilder()
               << "tar member " << name
               << ": mode: " << mode.status().message();
      }
      absl::StatusOr<size_t> mtime = Octal(header, kMtimeAt, kMtimeLen);
      if (!mtime.ok()) {
        return InvalidArgumentErrorBuilder()
               << "tar member " << name
               << ": mtime: " << mtime.status().message();
      }
      entries.push_back({.path = name,
                         .type = type,
                         .link = pending.link.value_or(
                             std::string(Field(header, kLinkAt, kLinkLen))),
                         .mode = static_cast<unsigned>(*mode & 07777),
                         .mtime = static_cast<long long>(*mtime),
                         .data = body});
      pending = {};
    }
  }
}

TarTree::TarTree(std::span<const TarEntry> entries) {
  for (const TarEntry &entry : entries) {
    const std::string path = Normalize(entry.path);
    if (path.empty()) continue;
    types_[path] = entry.type;
    if (entry.type == '2') {
      symlinks_[path] = entry.link;
    } else {
      symlinks_.erase(path);  // A later member replaces the symlink.
    }
  }
  // Every ancestor directory exists even without an entry of its own.
  std::vector<std::string> names;
  for (const auto &[path, type] : types_) names.push_back(path);
  for (std::string path : names) {
    for (path = Parent(path); !path.empty(); path = Parent(path)) {
      types_.try_emplace(path, '5');
    }
  }
}

Resolved TarTree::Resolve(std::string_view path, bool follow_last) const {
  std::vector<std::string> stack;
  std::deque<std::string> rest;
  for (std::string_view part : Components(path)) rest.emplace_back(part);
  int hops = 0;
  while (!rest.empty()) {
    const std::string part = std::move(rest.front());
    rest.pop_front();
    if (part == ".") continue;
    if (part == "..") {
      if (stack.empty()) return {.outcome = Outcome::kEscape, .path = ""};
      stack.pop_back();
      continue;
    }
    stack.push_back(part);
    const auto link = symlinks_.find(absl::StrJoin(stack, "/"));
    if (link == symlinks_.end() || (rest.empty() && !follow_last)) continue;
    if (++hops > kMaxHops) return {.outcome = Outcome::kLoop, .path = ""};
    // The target stands in for the link, relative to the link's directory
    // or, if absolute, to the root.
    if (link->second.starts_with('/')) {
      stack.clear();
    } else {
      stack.pop_back();
    }
    const std::vector<std::string_view> target = Components(link->second);
    rest.insert(rest.begin(), target.begin(), target.end());
  }
  return {.outcome = Outcome::kOk, .path = absl::StrJoin(stack, "/")};
}

std::vector<std::string> LinkProblems(std::span<const TarEntry> entries) {
  const TarTree tree(entries);
  std::vector<std::string> problems;
  for (const TarEntry &entry : entries) {
    if (entry.type == '2' && entry.link.empty()) {
      problems.push_back(absl::StrCat("symlink ", entry.path, " -> : empty"));
    } else if (entry.type == '2') {
      const std::string from =
          absl::StrCat(Parent(Normalize(entry.path)), "/", entry.link);
      const Resolved resolved =
          tree.Resolve(entry.link.starts_with('/') ? entry.link : from, false);
      if (resolved.outcome != Outcome::kOk) {
        problems.push_back(absl::StrCat("symlink ", entry.path, " -> ",
                                        entry.link, ": ",
                                        OutcomeName(resolved.outcome)));
      }
    } else if (entry.type == '1') {
      const Resolved resolved = tree.Resolve(entry.link, false);
      std::string why;
      if (entry.link.starts_with('/')) {
        why = "absolute";
      } else if (resolved.outcome != Outcome::kOk) {
        why = OutcomeName(resolved.outcome);
      } else if (!tree.Contains(resolved.path)) {
        why = "not a member";
      }
      if (!why.empty()) {
        problems.push_back(absl::StrCat("hard link ", entry.path, " -> ",
                                        entry.link, ": ", why));
      }
    }
  }
  return problems;
}

std::vector<std::string> MissingPaths(std::span<const TarEntry> entries,
                                      std::span<const std::string> wanted) {
  const TarTree tree(entries);
  std::vector<std::string> missing;
  for (const std::string &want : wanted) {
    bool found = false;
    for (std::string_view alternative : absl::StrSplit(want, '|')) {
      const Resolved resolved = tree.Resolve(alternative, true);
      found |= resolved.outcome == Outcome::kOk && tree.Contains(resolved.path);
    }
    if (!found) missing.push_back(absl::StrCat("missing from the tar: ", want));
  }
  return missing;
}

}  // namespace dcfs::tar_tree
