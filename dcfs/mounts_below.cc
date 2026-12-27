// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/mounts_below.h"

// Mountinfo, not listmount(2)/statmount(2): these reads run once, at
// startup, and mountinfo needs only a read(2) of a file every Linux kernel
// has, while listmount and statmount are Linux 6.8+ and need syscall(2) and
// the raw structs of <linux/mount.h>.

#include <fcntl.h>
#include <linux/stat.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/flat_hash_map.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/escape.h"
#include "bedrock/fd.h"
#include "bedrock/mountinfo.h"
#include "bedrock/proc_file.h"
#include "bedrock/status.h"

namespace dcfs {

// Un-escapes the octal sequences (\040 space, \011 tab, \134 backslash,
// \012 newline) the kernel uses for the path fields (mount point, root) of
// /proc/self/mountinfo, so that a mount point containing one of those
// characters can't be mistaken for a field separator.
std::string UnescapeMountinfoPath(std::string_view field) {
  std::string result;
  result.reserve(field.size());
  for (size_t i = 0; i < field.size();) {
    if (field[i] == '\\' && i + 3 < field.size() && field[i + 1] >= '0' &&
        field[i + 1] <= '7' && field[i + 2] >= '0' && field[i + 2] <= '7' &&
        field[i + 3] >= '0' && field[i + 3] <= '7') {
      int value = (field[i + 1] - '0') * 64 + (field[i + 2] - '0') * 8 +
                  (field[i + 3] - '0');
      result.push_back(static_cast<char>(value));
      i += 4;
    } else {
      result.push_back(field[i]);
      ++i;
    }
  }
  return result;
}

namespace {

// Whether the comma-separated `options` include "ro", or, with
// `emergency`, ext4's "emergency_ro" (Linux 6.15: an error made it
// read-only without marking the superblock so).
bool HasRo(std::string_view options, bool emergency = false) {
  for (std::string_view option : absl::StrSplit(options, ',')) {
    if (option == "ro" || (emergency && option == "emergency_ro")) {
      return true;
    }
  }
  return false;
}

// What mountinfo says of the mount `mount_id`, or nullopt if it is not listed
// or its line is malformed.
std::optional<MountinfoLine> FindMount(std::string_view mountinfo,
                                       uint64_t mount_id) {
  std::string id = absl::StrCat(mount_id);
  for (std::string_view line : absl::StrSplit(mountinfo, '\n')) {
    std::optional<MountinfoLine> mount = ParseMountinfoLine(line);
    if (mount.has_value() && mount->mount_id == id) return mount;
  }
  return std::nullopt;
}

}  // namespace

bool ForcedReadOnlyIn(std::string_view mountinfo, uint64_t mount_id) {
  std::optional<MountinfoLine> mount = FindMount(mountinfo, mount_id);
  return mount.has_value() && !HasRo(mount->mount_options) &&
         HasRo(mount->superblock_options, /*emergency=*/true);
}

absl::StatusOr<std::string> SuperblockOptionsIn(std::string_view mountinfo,
                                                uint64_t mount_id) {
  std::optional<MountinfoLine> mount = FindMount(mountinfo, mount_id);
  if (mount.has_value()) return std::string(mount->superblock_options);
  return FailedPreconditionErrorBuilder()
         << "SOURCE's mount is not in this process's /proc/self/mountinfo, so "
            "that dcfs cannot tell how it is mounted";
}

std::optional<MountedDevice> MountedDeviceIn(std::string_view mountinfo,
                                             std::string_view number) {
  // The third field, and the first two after the "-" (proc_pid_mountinfo(5)).
  constexpr size_t kNumberField = 2;
  constexpr size_t kFixedFields = 6;
  for (std::string_view line : absl::StrSplit(mountinfo, '\n')) {
    std::vector<std::string_view> fields = absl::StrSplit(line, ' ');
    if (fields.size() <= kFixedFields || fields[kNumberField] != number) {
      continue;
    }
    for (size_t i = kFixedFields; i + 2 < fields.size(); ++i) {
      if (fields[i] != "-") continue;
      return MountedDevice{.fstype = std::string(fields[i + 1]),
                           .device = UnescapeMountinfoPath(fields[i + 2])};
    }
  }
  return std::nullopt;
}

absl::StatusOr<bool> ForcedReadOnly(const HeldSourceMount &source) {
  ASSIGN_OR_RETURN(struct statx stx,
                   BackingStatx(source.fd_, "", AT_EMPTY_PATH, STATX_MNT_ID));
  if ((stx.stx_mask & STATX_MNT_ID) == 0) return false;
  ASSIGN_OR_RETURN(std::string contents, ReadMountinfo());
  return ForcedReadOnlyIn(contents, stx.stx_mnt_id);
}

absl::StatusOr<std::string> SuperblockOptions(const HeldSourceMount &source) {
  ASSIGN_OR_RETURN(struct statx stx,
                   BackingStatx(source.fd_, "", AT_EMPTY_PATH, STATX_MNT_ID));
  ASSIGN_OR_RETURN(std::string contents, ReadMountinfo());
  return SuperblockOptionsIn(contents, stx.stx_mnt_id);
}

absl::StatusOr<uint64_t> SourceMountId(const HeldSourceMount &source) {
  ASSIGN_OR_RETURN(struct statx stx, BackingStatx(source.fd_, "", AT_EMPTY_PATH,
                                                  STATX_MNT_ID_UNIQUE));
  // Every kernel dcfs runs on answers it (98d2b4308197, Linux v6.8; the
  // oldest tested is 6.12): one that did not would be a kernel dcfs
  // refuses, not one whose instances it cannot tell apart.
  if ((stx.stx_mask & STATX_MNT_ID_UNIQUE) == 0) {
    return FailedPreconditionErrorBuilder()
           << "statx gave no unique mount id (STATX_MNT_ID_UNIQUE, Linux "
              "6.8) for SOURCE's mount";
  }
  return stx.stx_mnt_id;
}

namespace {

// A layer path as overlayfs keeps the string it was given for lowerdir (each
// piece), with ovl_unescape's rule undone: a backslash stands for the character
// after it (fs/overlayfs/params.c:ovl_unescape, Linux v7.3-rc7).
// Pinned: OverlayOptionsFactsTest.TheLayersAreShownAsTheirMounterWroteThem
std::string OverlayUnescape(std::string_view escaped) {
  std::string path;
  for (size_t i = 0; i < escaped.size(); ++i) {
    if (escaped[i] == '\\') ++i;
    if (i < escaped.size()) path.push_back(escaped[i]);
  }
  return path;
}

// Appends to `layers` the paths of a lowerdir value, split at its unescaped
// colons; the empty piece between the colons of "::" is no layer.
void AppendLowerdirs(std::string_view value, std::vector<std::string> &layers) {
  auto add = [&](size_t start, size_t end) {
    if (end > start) {
      layers.push_back(OverlayUnescape(value.substr(start, end - start)));
    }
  };
  size_t start = 0;
  for (size_t i = 0; i < value.size(); ++i) {
    if (value[i] == '\\') {
      ++i;  // The escaped character is part of the piece.
    } else if (value[i] == ':') {
      add(start, i);
      start = i + 1;
    }
  }
  add(start, value.size());
}

// The layer paths of an overlayfs, from its super options (mountinfo's last
// field; ovl_show_options, fs/overlayfs/params.c, Linux v7.3-rc7): each value
// has octal escapes (seq_show_option), lowerdir is its mounter's string, split
// at unescaped colons (one between layers, two before the data layers;
// ovl_parse_param_split_lowerdirs), and each lowerdir+ and datadir+ is one
// path, taken as it is (ovl_kern_path). workdir is on upperdir's mount
// (fs/overlayfs/super.c:ovl_get_workdir), so it adds no depth.
// Pinned: OverlayOptionsFactsTest.TheLayersAreShownAsTheirMounterWroteThem
// Pinned: OverlayOptionsFactsTest.TheWorkdirIsOnTheUpperdirsMount
std::vector<std::string> OverlayLayers(std::string_view super_options) {
  std::vector<std::string> layers;
  for (std::string_view option : absl::StrSplit(super_options, ',')) {
    std::pair<std::string_view, std::string_view> kv =
        absl::StrSplit(option, absl::MaxSplits('=', 1));
    std::string value = UnescapeMountinfoPath(kv.second);
    if (kv.first == "upperdir") {
      // A backslash escapes in its mounter's string and does not in the path of
      // a directory given as a descriptor (ovl_parse_layer), and nothing shows
      // which this is: the empty path, which is unknown.
      // Pinned: OverlayOptionsFactsTest.ALayerGivenAsADescriptorIsShownAsItsPath
      layers.push_back(absl::StrContains(value, '\\') ? "" : std::move(value));
    } else if (kv.first == "lowerdir+" || kv.first == "datadir+") {
      layers.push_back(std::move(value));
    } else if (kv.first == "lowerdir") {
      AppendLowerdirs(value, layers);
    }
  }
  return layers;
}

// Whether `fstype` (mountinfo's, "type.subtype" for a subtype,
// fs/proc_namespace.c:show_type, Linux v7.3-rc7) is a FUSE filesystem, whose
// superblock's depth is the max_stack_depth its daemon declared at INIT
// (fs/fuse/inode.c:process_init_reply). virtiofs is FUSE too: its INIT offers
// FUSE_PASSTHROUGH like any other (fs/fuse/inode.c:fuse_new_init).
// Pinned: MountinfoFactsTest.ALineHasTheIdTheTypeAndTheSource
// Pinned: FuseReplyFactsTest.TheDeclaredStackDepthIsTheSuperblocks
// Read, not pinned: virtiofs, which no kernel we build has.
bool IsFuse(std::string_view fstype) {
  return fstype == "fuse" || fstype == "fuseblk" || fstype == "virtiofs" ||
         fstype.starts_with("fuse.");
}

// The deeper of two depths; exact only if both are.
StackDepth Deeper(StackDepth a, StackDepth b) {
  return {.at_least = std::max(a.at_least, b.at_least),
          .exact = a.exact && b.exact};
}

// One more than `layers`: a stacking filesystem's own depth.
StackDepth Above(StackDepth layers) {
  return {.at_least = layers.at_least + 1, .exact = layers.exact};
}

constexpr StackDepth kUnknown = {.at_least = 0, .exact = false};

// A stacking filesystem whose layers are being followed.
struct Following {
  uint64_t mount_id;
  std::vector<std::string> layers;
  size_t next = 0;                // the next layer to follow
  StackDepth deepest_layer = {};  // the deepest of layers[0, next)
};

// The depth of mount `mount_id` if it needs no layer followed; otherwise
// pushes it on `following` and returns nullopt. A mount already on
// `following` is a layer path a later mount hides (the kernel never stacks a
// filesystem on itself): unknown.
std::optional<StackDepth> Enter(
    std::string_view mountinfo, uint64_t mount_id,
    const absl::flat_hash_map<uint64_t, StackDepth> &finished,
    std::vector<Following> &following) {
  if (auto it = finished.find(mount_id); it != finished.end()) {
    return it->second;
  }
  if (absl::c_any_of(following, [&](const Following &f) {
        return f.mount_id == mount_id;
      })) {
    return kUnknown;
  }
  std::optional<MountinfoLine> mount = FindMount(mountinfo, mount_id);
  if (!mount.has_value() || IsFuse(mount->type)) return kUnknown;
  if (mount->type == "ecryptfs") {
    following.push_back({.mount_id = mount_id,
                         .layers = {UnescapeMountinfoPath(mount->source)}});
    return std::nullopt;
  }
  if (mount->type == "overlay") {
    following.push_back({.mount_id = mount_id,
                         .layers = OverlayLayers(mount->superblock_options)});
    return std::nullopt;
  }
  return StackDepth{};
}

}  // namespace

// A depth-first walk with an explicit stack, `following`. Invariants: it
// holds distinct mounts (Enter refuses one already on it), each a layer of
// the one below it, so the walk ends; `done` is the depth of the last mount
// finished, not yet counted into the one that had it as a layer; `finished`
// holds each stacking mount's depth once its layers are followed (exact, or
// a lower bound marked inexact where a layer was unknown or already on
// `following`), so a mount that is a layer of many is followed once.
StackDepth StackDepthIn(std::string_view mountinfo, uint64_t mount_id,
                        MountIdOfPath mount_id_of) {
  std::vector<Following> following;
  absl::flat_hash_map<uint64_t, StackDepth> finished;
  std::optional<StackDepth> done =
      Enter(mountinfo, mount_id, finished, following);
  while (!following.empty()) {
    Following &top = following.back();
    if (done.has_value()) {
      top.deepest_layer = Deeper(top.deepest_layer, *done);
      done.reset();
    }
    if (top.next == top.layers.size()) {
      done = Above(top.deepest_layer);
      finished.emplace(top.mount_id, *done);
      following.pop_back();
      continue;
    }
    // A copy: Enter may grow `following`, which `top` is in.
    std::string path = top.layers[top.next++];
    if (!path.starts_with('/')) {
      LOG(INFO) << "stack depth: layer " << EscapeBytes(path)
                << " is no absolute path; its depth is unknown";
      done = kUnknown;
      continue;
    }
    absl::StatusOr<uint64_t> layer_mount = mount_id_of(path);
    if (!layer_mount.ok()) {
      LOG(INFO) << "stack depth: layer " << EscapeBytes(path) << ": "
                << layer_mount.status() << "; its depth is unknown";
      done = kUnknown;
      continue;
    }
    done = Enter(mountinfo, *layer_mount, finished, following);
  }
  // Each step either pushes (the stack is then not empty) or sets `done`, so
  // `done` is set here.
  return done.value_or(kUnknown);
}

// statx always answers STATX_MNT_ID, the id mountinfo's field 1 shows, when
// it is asked for without STATX_MNT_ID_UNIQUE (fs/stat.c:vfs_statx_path,
// Linux v7.3-rc7).
// Pinned: MountinfoFactsTest.ALineHasTheIdTheTypeAndTheSource
absl::StatusOr<StackDepth> BackingStackDepth(const HeldSourceMount &source) {
  ASSIGN_OR_RETURN(struct statx stx,
                   BackingStatx(source.fd_, "", AT_EMPTY_PATH, STATX_MNT_ID));
  ASSIGN_OR_RETURN(std::string contents, ReadMountinfo());
  return StackDepthIn(
      contents, stx.stx_mnt_id,
      [](const std::string &path) -> absl::StatusOr<uint64_t> {
        // Followed through a final symlink, as overlayfs and ecryptfs
        // resolved it (fs/overlayfs/params.c:ovl_mount_dir_noesc,
        // fs/ecryptfs/main.c:ecryptfs_get_tree). Without triggering an
        // automount: a layer's mount is held while it is a layer, so a path
        // that reaches an automount point not mounted (STATX_ATTR_AUTOMOUNT,
        // fs/stat.c:vfs_getattr_nosec) names another object: unknown.
        // Pinned: OverlayOptionsFactsTest.ALayerIsFollowedThroughASymlink
        // Pinned: NfsFactsTest.ACloneOfAnNfsMountAndOfItsAutomountedChild
        // Read, not pinned: ecryptfs, which no kernel we build has.
        ASSIGN_OR_RETURN(
            struct statx layer,
            BackingStatx(DirFd::kCwd, path, AT_NO_AUTOMOUNT, STATX_MNT_ID));
        if ((layer.stx_attributes & STATX_ATTR_AUTOMOUNT) != 0) {
          return FailedPreconditionErrorBuilder()
                 << "an automount point not mounted";
        }
        return layer.stx_mnt_id;
      });
}

absl::Status RefuseIfForcedReadOnly(const HeldSourceMount &held,
                                    std::string_view source) {
  ASSIGN_OR_RETURN(bool forced_read_only, ForcedReadOnly(held));
  if (!forced_read_only) return absl::OkStatus();
  return FailedPreconditionErrorBuilder()
         << "SOURCE " << source
         << " is on a filesystem whose superblock is read-only under a "
            "read-write mount: after an error, what it shows may not be on "
            "its disk, or another mount of it was remounted read-only; "
            "refusing to start: after an error, unmount it, check it and "
            "mount it again; otherwise remount it read-write, or mount "
            "SOURCE read-only";
}

}  // namespace dcfs
