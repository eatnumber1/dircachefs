// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "third_party/debian/tree_links.h"

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"

namespace dcfs::debian {
namespace {

namespace fs = std::filesystem;

// Symlinks followed before a path is called a loop: Linux's own limit
// (ELOOP, MAXSYMLINKS in include/linux/namei.h).
constexpr int kMaxLinks = 40;

absl::Status Failed(std::string_view what, const fs::path &path,
                    const std::error_code &error) {
  return absl::InternalError(
      absl::StrCat(what, " ", path.string(), ": ", error.message()));
}

// The path components of `path`, last first (the next one is at the back).
std::vector<std::string> ReversedParts(const std::string &path) {
  std::vector<std::string> parts = absl::StrSplit(path, '/', absl::SkipEmpty());
  std::reverse(parts.begin(), parts.end());
  return parts;
}

// The components a link at `done` (a physical directory) to `target` stands
// for, last first.
std::vector<std::string> LinkParts(const std::vector<std::string> &done,
                                   const fs::path &target) {
  if (target.is_absolute()) {
    return ReversedParts(target.string());
  }
  return ReversedParts(
      absl::StrCat("/", absl::StrJoin(done, "/"), "/", target.string()));
}

// What `part` below the physical directory `done` is; not_found if it is not
// there.
fs::file_type TypeOf(const fs::path &root, const std::vector<std::string> &done,
                     const std::string &part) {
  fs::path here = root;
  for (const std::string &p : done) {
    here /= p;
  }
  std::error_code error;
  fs::file_status status = fs::symlink_status(here / part, error);
  return error ? fs::file_type::not_found : status.type();
}

// Applies "." and ".." to `done`; whether `part` was one of them. A ".." at
// the tree's root climbs out of it (`escaped`): on disk that is the host's.
bool Dots(const std::string &part, std::vector<std::string> &done,
          bool &escaped) {
  if (part == "..") {
    if (done.empty()) {
      escaped = true;
    } else {
      done.pop_back();
    }
    return true;
  }
  return part == ".";
}

// Follows `path` (rooted at the tree) through the tree's links; the physical
// tree-rooted path it names, or nullopt when something on the way is missing
// or the links loop.
std::optional<std::string> Resolve(const fs::path &root,
                                   const std::string &path) {
  std::vector<std::string> parts = ReversedParts(path);
  std::vector<std::string> done;
  int links = 0;
  while (!parts.empty()) {
    std::string part = parts.back();
    parts.pop_back();
    bool escaped = false;
    if (Dots(part, done, escaped)) {
      if (escaped) {
        return std::nullopt;
      }
      continue;
    }
    fs::file_type type = TypeOf(root, done, part);
    if (type == fs::file_type::not_found) {
      return std::nullopt;
    }
    if (type != fs::file_type::symlink) {
      done.push_back(part);
      continue;
    }
    std::error_code error;
    fs::path here = root;
    for (const std::string &p : done) {
      here /= p;
    }
    fs::path target = fs::read_symlink(here / part, error);
    if (error || ++links > kMaxLinks) {
      return std::nullopt;
    }
    std::vector<std::string> expanded = LinkParts(done, target);
    parts.insert(parts.end(), expanded.begin(), expanded.end());
    done.clear();
  }
  return absl::StrCat("/", absl::StrJoin(done, "/"));
}

// The directories below `root` (links to directories are not followed).
absl::StatusOr<std::vector<fs::path>> Directories(const fs::path &root) {
  std::vector<fs::path> directories;
  std::error_code error;
  for (fs::recursive_directory_iterator it(root, error), end; it != end;
       it.increment(error)) {
    if (error) {
      return Failed("cannot walk", root, error);
    }
    if (it->is_directory(error) && !it->is_symlink(error)) {
      directories.push_back(it->path());
    }
  }
  return directories;
}

// Removes every empty directory below `root`; how many.
absl::StatusOr<int> PruneEmptyDirectories(const fs::path &root) {
  absl::StatusOr<std::vector<fs::path>> directories = Directories(root);
  if (!directories.ok()) {
    return directories.status();
  }
  // Deepest first: a directory emptied by the removal of its children goes too.
  std::sort(directories->rbegin(), directories->rend());
  int removed = 0;
  std::error_code error;
  for (const fs::path &directory : *directories) {
    if (!fs::is_empty(directory, error)) {
      continue;
    }
    if (!fs::remove(directory, error)) {
      return Failed("cannot remove", directory, error);
    }
    ++removed;
  }
  return removed;
}

// The symlinks below `root`, sorted.
absl::StatusOr<std::vector<fs::path>> Links(const fs::path &root) {
  std::vector<fs::path> links;
  std::error_code error;
  for (fs::recursive_directory_iterator it(root, error), end; it != end;
       it.increment(error)) {
    if (error) {
      return Failed("cannot walk", root, error);
    }
    if (it->is_symlink(error)) {
      links.push_back(it->path());
    }
  }
  std::sort(links.begin(), links.end());
  return links;
}

// Rewrites the absolute link at `path` as a relative one to `found`.
absl::Status Rewrite(const fs::path &root, const fs::path &path,
                     const fs::path &target, const std::string &found,
                     TreeReport &report) {
  fs::path relative =
      (root / found.substr(1)).lexically_relative(path.parent_path());
  std::error_code error;
  fs::remove(path, error);
  if (error) {
    return Failed("cannot remove", path, error);
  }
  fs::create_symlink(relative, path, error);
  if (error) {
    return Failed("cannot link", path, error);
  }
  report.rewritten.push_back(
      absl::StrCat("/", path.lexically_relative(root).string(), ": ",
                   target.string(), " -> ", relative.string()));
  return absl::OkStatus();
}

// Rewrites or drops one link, as needed.
absl::Status NormaliseLink(const fs::path &root, const fs::path &path,
                           TreeReport &report) {
  std::error_code error;
  fs::path target = fs::read_symlink(path, error);
  if (error) {
    return Failed("cannot read the link", path, error);
  }
  fs::path shown = "/" / path.lexically_relative(root);
  // The kernel's walk, not a lexical one: a ".." follows the links before it.
  std::optional<std::string> found = Resolve(
      root, target.is_absolute() ? target.string()
                                 : (shown.parent_path() / target).string());
  if (found.has_value()) {
    return target.is_absolute() ? Rewrite(root, path, target, *found, report)
                                : absl::OkStatus();
  }
  report.dropped.push_back(
      absl::StrCat(shown.string(), " -> ", target.string(),
                   target.is_absolute() ? " (absolute, target not in tree)"
                                        : " (relative, target not in tree)"));
  fs::remove(path, error);
  return error ? Failed("cannot remove", path, error) : absl::OkStatus();
}

absl::Status NormalisePass(const fs::path &root, TreeReport &report) {
  absl::StatusOr<std::vector<fs::path>> links = Links(root);
  if (!links.ok()) {
    return links.status();
  }
  for (const fs::path &path : *links) {
    absl::Status status = NormaliseLink(root, path, report);
    if (!status.ok()) {
      return status;
    }
  }
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<TreeReport> NormaliseTree(const fs::path &root) {
  TreeReport report;
  while (true) {
    size_t changes = report.dropped.size() + report.rewritten.size();
    absl::StatusOr<int> pruned = PruneEmptyDirectories(root);
    if (!pruned.ok()) {
      return pruned.status();
    }
    report.pruned_directories += *pruned;
    absl::Status status = NormalisePass(root, report);
    if (!status.ok()) {
      return status;
    }
    if (report.dropped.size() + report.rewritten.size() == changes) {
      return report;
    }
  }
}

std::string FormatReport(const TreeReport &report) {
  std::vector<std::string> rewritten = report.rewritten;
  std::vector<std::string> dropped = report.dropped;
  std::sort(rewritten.begin(), rewritten.end());
  std::sort(dropped.begin(), dropped.end());
  std::string text = absl::StrCat("PRUNED ", report.pruned_directories,
                                  " empty directories\n");
  for (const std::string &line : rewritten) {
    absl::StrAppend(&text, "REWRITTEN ", line, "\n");
  }
  for (const std::string &line : dropped) {
    absl::StrAppend(&text, "DROPPED ", line, "\n");
  }
  return text;
}

}  // namespace dcfs::debian
