// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "third_party/debian/rootfs_tree.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <deque>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"
#include "third_party/debian/tar_entries.h"

namespace dcfs {
namespace {

// chosen: rwxr-xr-x, root's, for a directory no entry names.
constexpr mode_t kDirectoryMode = S_IFDIR | 0755;
constexpr mode_t kSymlinkMode = S_IFLNK | 0777;

std::string Join(std::string_view directory, std::string_view name) {
  return absl::StrCat(directory, directory.empty() ? "" : "/", name);
}

// The components of `path` but those that name the directory they are in.
std::vector<std::string> Components(std::string_view path) {
  return absl::StrSplit(path, '/', [](std::string_view part) {
    return !part.empty() && part != ".";
  });
}

absl::Status SetTime(const std::string &path, int64_t mtime) {
  struct timespec time = {.tv_sec = mtime, .tv_nsec = 0};
  std::array<struct timespec, 2> times = {time, time};
  return BackingUtimensat(DirFd::kCwd, path, times.data(),
                          AT_SYMLINK_NOFOLLOW);
}

}  // namespace

RootfsTree::RootfsTree(int64_t epoch) : epoch_(epoch) {
  nodes_.push_back({.kind = TarKind::kDirectory,
                    .mode = kDirectoryMode,
                    .uid = 0,
                    .gid = 0,
                    .mtime = epoch,
                    .size = 0,
                    .contents = "",
                    .source = "",
                    .target = ""});
}

absl::StatusOr<std::string> RootfsTree::ResolveDirectory(
    std::string_view path) {
  // The kernel follows as many (MAXSYMLINKS, include/linux/namei.h).
  constexpr int kMostLinks = 40;
  std::vector<std::string> parts = Components(path);
  std::deque<std::string> todo(parts.begin(), parts.end());
  std::string done;
  int links = 0;
  while (!todo.empty()) {
    std::string part = std::move(todo.front());
    todo.pop_front();
    if (part == "..") {
      size_t slash = done.rfind('/');
      done.resize(slash == std::string::npos ? 0 : slash);
      continue;
    }
    std::string next = Join(done, part);
    auto [found, made] = paths_.try_emplace(next, nodes_.size());
    if (made) {
      nodes_.push_back({.kind = TarKind::kDirectory,
                        .mode = kDirectoryMode,
                        .uid = 0,
                        .gid = 0,
                        .mtime = epoch_,
                        .size = 0,
                        .contents = "",
                        .source = "",
                        .target = ""});
    }
    const RootfsNode &node = nodes_[found->second];
    if (node.kind == TarKind::kDirectory) {
      done = std::move(next);
      continue;
    }
    if (node.kind != TarKind::kSymlink) {
      return InvalidArgumentErrorBuilder() << next << " is not a directory";
    }
    if (++links > kMostLinks) {
      return InvalidArgumentErrorBuilder() << "too many links in " << path;
    }
    if (node.target.starts_with('/')) done.clear();
    std::vector<std::string> target = Components(node.target);
    todo.insert(todo.begin(), target.begin(), target.end());
  }
  return done;
}

absl::StatusOr<std::string> RootfsTree::Place(std::string_view name) {
  std::vector<std::string> parts = Components(name);
  if (parts.empty() || parts.back() == "..") {
    return InvalidArgumentErrorBuilder()
           << "'" << name << "' names no file in a directory";
  }
  std::string last = std::move(parts.back());
  parts.pop_back();
  ASSIGN_OR_RETURN(std::string parent,
                   ResolveDirectory(absl::StrJoin(parts, "/")));
  return Join(parent, last);
}

absl::StatusOr<std::string> RootfsTree::PlaceOfFile(std::string_view name) {
  ASSIGN_OR_RETURN(std::string path, Place(name));
  auto there = paths_.find(path);
  if (there != paths_.end() &&
      nodes_[there->second].kind == TarKind::kDirectory) {
    return InvalidArgumentErrorBuilder()
           << name << ": a file where a directory is";
  }
  return path;
}

absl::Status RootfsTree::Add(const TarEntry &entry) {
  if (entry.kind == TarKind::kDirectory) {
    ASSIGN_OR_RETURN(std::string path, ResolveDirectory(entry.name));
    RootfsNode &node = nodes_[path.empty() ? 0 : paths_.at(path)];
    node.mode = S_IFDIR | entry.mode;
    node.uid = entry.uid;
    node.gid = entry.gid;
    // The root's stays the epoch: mke2fs makes that directory itself.
    if (!path.empty()) node.mtime = entry.mtime;
    return absl::OkStatus();
  }
  if (entry.kind == TarKind::kHardLink) {
    ASSIGN_OR_RETURN(std::string target, Place(entry.target));
    auto linked = paths_.find(target);
    if (linked == paths_.end() ||
        nodes_[linked->second].kind == TarKind::kDirectory) {
      return InvalidArgumentErrorBuilder()
             << entry.name << ": a hard link to " << entry.target
             << ", which is no file";
    }
    size_t node = linked->second;
    ASSIGN_OR_RETURN(std::string path, PlaceOfFile(entry.name));
    paths_.insert_or_assign(path, node);
    nodes_[node].mtime = entry.mtime;
    return absl::OkStatus();
  }
  bool symlink = entry.kind == TarKind::kSymlink;
  return PutNode(entry.name,
                 {.kind = entry.kind,
                  .mode = symlink ? kSymlinkMode : S_IFREG | entry.mode,
                  .uid = entry.uid,
                  .gid = entry.gid,
                  .mtime = entry.mtime,
                  .size = static_cast<int64_t>(entry.contents.size()),
                  .contents = std::string(entry.contents),
                  .source = "",
                  .target = entry.target});
}

absl::Status RootfsTree::AddHostFile(std::string_view name,
                                     std::string_view source, mode_t mode) {
  ASSIGN_OR_RETURN(off_t size, FileSize(source));
  return PutNode(name, {.kind = TarKind::kFile,
                        .mode = S_IFREG | mode,
                        .uid = 0,
                        .gid = 0,
                        .mtime = epoch_,
                        .size = size,
                        .contents = "",
                        .source = std::string(source),
                        .target = ""});
}

absl::Status RootfsTree::PutNode(std::string_view name, RootfsNode node) {
  ASSIGN_OR_RETURN(std::string path, PlaceOfFile(name));
  paths_.insert_or_assign(path, nodes_.size());
  nodes_.push_back(std::move(node));
  return absl::OkStatus();
}

absl::Status RootfsTree::WriteTo(std::string_view root) const {
  // The first path of each node, which the others are links to.
  absl::flat_hash_map<size_t, std::string> written;
  for (const auto &[path, index] : paths_) {
    const RootfsNode &node = nodes_[index];
    std::string host = Join(root, path);
    auto [first, is_first] = written.try_emplace(index, host);
    if (!is_first) {
      RETURN_IF_ERROR(BackingLinkat(DirFd::kCwd, first->second, DirFd::kCwd,
                                    host, /*flags=*/0));
      continue;
    }
    if (node.kind == TarKind::kDirectory) {
      RETURN_IF_ERROR(MakeDirectory(host));
      continue;
    }
    if (node.kind == TarKind::kSymlink) {
      RETURN_IF_ERROR(BackingSymlinkat(node.target, DirFd::kCwd, host));
    } else if (node.source.empty()) {
      RETURN_IF_ERROR(WriteStringToFile(host, node.contents));
    } else {
      ASSIGN_OR_RETURN(std::string contents, ReadFileToString(node.source));
      RETURN_IF_ERROR(WriteStringToFile(host, contents));
    }
    RETURN_IF_ERROR(SetTime(host, node.mtime));
  }
  // What a directory holds is after it, and changes its time.
  for (const auto &[path, index] : std::views::reverse(paths_)) {
    const RootfsNode &node = nodes_[index];
    if (node.kind != TarKind::kDirectory) continue;
    RETURN_IF_ERROR(SetTime(Join(root, path), node.mtime));
  }
  return SetTime(std::string(root), nodes_[0].mtime);
}

}  // namespace dcfs
