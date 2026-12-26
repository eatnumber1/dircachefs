// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "third_party/debian/rootfs_expectation.h"

#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/status.h"
#include "third_party/debian/image_inodes.h"
#include "third_party/debian/tar_entries.h"

namespace dcfs {
namespace {

using Links = absl::btree_map<std::string, std::string>;

// `path` with the first link in it followed, and without "." and ".."; the
// link of its last component is one only if `follow_last`.
struct Followed {
  std::string path;
  bool link_found = false;
};
Followed FollowFirst(const Links &links, std::string_view path,
                     bool follow_last) {
  std::vector<std::string> parts = absl::StrSplit(
      path, '/',
      [](std::string_view part) { return !part.empty() && part != "."; });
  std::vector<std::string> done;
  for (size_t i = 0; i < parts.size(); ++i) {
    if (parts[i] == "..") {
      if (!done.empty()) done.pop_back();
      continue;
    }
    std::string directory = absl::StrJoin(done, "/");
    done.push_back(parts[i]);
    bool is_last = i + 1 == parts.size();
    auto link = links.find(absl::StrJoin(done, "/"));
    if (link == links.end() || (is_last && !follow_last)) continue;
    std::string rest = absl::StrJoin(std::span(parts).subspan(i + 1), "/");
    return {.path = absl::StrCat(link->second.starts_with('/') ? "" : directory,
                                 "/", link->second, "/", rest),
            .link_found = true};
  }
  return {.path = absl::StrJoin(done, "/")};
}

// `path` with every link in it followed, its last component's only if
// `follow_last`.
absl::StatusOr<std::string> Resolved(const Links &links, std::string_view path,
                                     bool follow_last) {
  constexpr int kMostLinks = 40;
  Followed now = {.path = std::string(path), .link_found = true};
  for (int followed = 0; followed <= kMostLinks && now.link_found; ++followed) {
    now = FollowFirst(links, now.path, follow_last);
  }
  if (!now.link_found) return std::move(now.path);
  return InvalidArgumentErrorBuilder() << "too many links in " << path;
}

// As a line of Differences shows it.
std::string Shown(std::string_view type, mode_t mode, uid_t uid, gid_t gid,
                  int64_t size) {
  return absl::StrFormat("%s %04o %d:%d %d", type, mode, uid, gid, size);
}

}  // namespace

absl::StatusOr<RootfsExpectation> ExpectedOf(
    std::span<const TarEntry> entries) {
  RootfsExpectation expected;
  Links links;
  // Each path's first name: its own, or that of the file it is a link to.
  absl::btree_map<std::string, std::string> first_names;
  for (const TarEntry &entry : entries) {
    bool is_directory = entry.kind == TarKind::kDirectory;
    // A directory where a link to one is, is that one.
    ASSIGN_OR_RETURN(std::string path,
                     Resolved(links, entry.name, /*follow_last=*/is_directory));
    ExpectedInode inode = {.type = "directory",
                           .mode = entry.mode,
                           .uid = entry.uid,
                           .gid = entry.gid,
                           .size = {}};
    switch (entry.kind) {
      case TarKind::kDirectory:
        break;
      case TarKind::kFile:
        inode.type = "regular";
        inode.size = static_cast<int64_t>(entry.contents.size());
        first_names.insert_or_assign(path, path);
        break;
      case TarKind::kSymlink: {
        constexpr mode_t kSymlinkMode = 0777;
        inode.type = "symlink";
        inode.mode = kSymlinkMode;
        inode.size = static_cast<int64_t>(entry.target.size());
        links.insert_or_assign(path, entry.target);
        first_names.insert_or_assign(path, path);
        break;
      }
      case TarKind::kHardLink: {
        ASSIGN_OR_RETURN(std::string target, Resolved(links, entry.target,
                                                      /*follow_last=*/false));
        auto linked = first_names.find(target);
        if (linked == first_names.end()) {
          return InvalidArgumentErrorBuilder()
                 << path << " is a link to " << target << ", which is no file";
        }
        inode = expected.inodes.at(target);
        std::string first_name = linked->second;
        first_names.insert_or_assign(path, first_name);
        break;
      }
    }
    expected.inodes.insert_or_assign(path, inode);
  }
  absl::btree_map<std::string, std::vector<std::string>> groups;
  for (const auto &[path, first_name] : first_names) {
    groups[first_name].push_back(path);
  }
  for (const auto &[first_name, paths] : groups) {
    if (paths.size() > 1) expected.hard_links.insert(paths);
  }
  return expected;
}

std::vector<std::string> Differences(
    const RootfsExpectation &expected,
    const absl::btree_map<std::string, ImageInode> &found) {
  std::vector<std::string> differences;
  for (const auto &[path, want] : expected.inodes) {
    auto inode = found.find(path);
    if (inode == found.end()) {
      differences.push_back(absl::StrCat("/", path, ": not in the image"));
      continue;
    }
    const ImageInode &have = inode->second;
    std::string in_tar =
        Shown(want.type, want.mode, want.uid, want.gid, want.size.value_or(0));
    std::string in_image = Shown(have.type, have.mode, have.uid, have.gid,
                                 want.size.has_value() ? have.size : 0);
    if (in_tar != in_image) {
      differences.push_back(absl::StrCat("/", path, ": the tar has ", in_tar,
                                         ", the image ", in_image));
    }
  }
  return differences;
}

}  // namespace dcfs
