// SPDX-License-Identifier: MIT
#ifndef DCFS_THIRD_PARTY_DEBIAN_LANE_ROOTFS_EXTRACT_H_
#define DCFS_THIRD_PARTY_DEBIAN_LANE_ROOTFS_EXTRACT_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/fd.h"
#include "third_party/debian/lane_rootfs_events.h"

namespace dcfs::lane_rootfs {

// What the extractor changes about how it writes a tree: a change bumps it, so
// the new tree gets a new directory. Design:
// docs/plan/notes/lane-rootfs-wiring-2026-10-28.md, section 1.
inline constexpr int kFormatVersion = 1;

struct Options {
  // The tar, and the file holding its sha256 (hex, optionally followed by
  // whitespace and a name, as sha256sum writes it).
  std::string tar_path;
  std::string sha256_path;
  // The directory that holds the trees: `<cache_root>/<sha256>-v<N>`.
  std::string cache_root;
  int format_version = kFormatVersion;
  // Where the protocol's events go (lane_rootfs_events.h); none if null.
  Events *events = nullptr;
};

// A lane's hold on its key, the protocol of
// formal/README-lane-rootfs-sweep-lock.md (the model is
// formal/lane_rootfs_sweep_lock.tla): a shared flock(2) of the key's lock
// file `<key>.lock`, made with O_CREAT and never removed, taken before the
// tree is looked for and held until the Lease is destroyed. While a lane holds
// it no sweep retires the key or its `<key>.tmp.<pid>` trees. Movable; the
// lock goes with the last owner.
class Lease {
 public:
  // Reads the key, makes the cache root as far as it is missing, and takes
  // the key's lock shared, waiting while a sweep holds it exclusive.
  static absl::StatusOr<Lease> Take(const Options &options);

  Lease(Lease &&other) noexcept;
  Lease &operator=(Lease &&) = delete;
  Lease(const Lease &) = delete;
  Lease &operator=(const Lease &) = delete;
  ~Lease();

  // Ensures `<cache_root>/<sha256>-v<N>` holds the tar, read-only, and
  // returns its path; if it exists the tar is not read. Otherwise the tar
  // (its hash checked, ReadTar and LinkProblems accepting it) is unpacked
  // into `<key>.tmp.<pid>`, adding nothing it does not hold, made read-only
  // and renamed to `<key>`; when another extractor's rename came first this
  // tmp is removed and the other's tree is the answer. Members are placed
  // through directory descriptors, following the tar's own symlinks as
  // TarTree::Resolve does; one that cannot be placed (a device node, a
  // socket) fails the extraction.
  absl::StatusOr<std::string> Ensure();

  // One sweep opportunity, after Ensure: a nonblocking exclusive try of
  // `<cache_root>/.sweep.lock`; busy, the opportunity is over. Holding it,
  // the sweep removes every trash directory a crashed or finished sweep
  // left, makes its own (mkdtemp(3), `trash.XXXXXX`), tries every key's lock
  // once without blocking (its own key is busy, held by this lease), and
  // under each key it gets renames the key and its tmp trees into the trash
  // (a key that is absent is ENOENT, not an error). Then it removes its trash
  // and lets the sweep lock go last. Nothing waits and nothing is retried.
  absl::Status Sweep();

 private:
  Lease(const Options &options, std::string name);

  // The identity of a file the events name (statx(2) of `path` below
  // `dir`): "<st_ino>.<btime ns>", or "0" when it is absent.
  std::string Identity(DirFd dir, std::string_view path);
  std::string Identity(const FileDescriptor &fd);
  absl::StatusOr<std::string> Use();
  absl::Status RemoveOwnTmp(const std::string &tmp, const std::string &tree);
  absl::Status SweepHeld(const FileDescriptor &root);
  absl::Status TryKey(const FileDescriptor &root, const std::string &name,
                      const std::string &trash);
  absl::Status Retire(const FileDescriptor &root, const std::string &entry,
                      const std::string &trash);
  absl::Status RemoveTrash(const FileDescriptor &root,
                           const std::string &trash);
  void CrashPoint(std::string_view point);

  Options options_;
  Events *events_;
  // The key's basename `<sha256>-v<N>`, its path, and the key as the events
  // name it.
  std::string name_;
  std::string key_;
  std::string short_key_;
  // The key's lock, held shared while `held_`; the sweep lock and a key's
  // lock while a sweep holds them exclusive.
  FileDescriptor shared_;
  bool held_ = false;
  FileDescriptor sweep_;
  FileDescriptor key_ex_;
  bool ensured_ = false;
  // Makes each identity a failed statx(2) gives a new one.
  int unreadable_ = 0;
};

// Ensure under a lease taken for it and let go when it returns.
absl::StatusOr<std::string> Ensure(const Options &options);

// Removes the tree at `path` if there is one, making each directory writable
// first (an extracted tree is read-only) and not following a symlink. Best
// effort: a failure here never hides the error that led to it.
void RemoveTree(const std::string &path);

// A name in a directory and whether the filesystem says it is a directory.
struct DirectoryEntry {
  std::string name;
  bool directory;
};

// The entries of the open directory `dir` except "." and "..", sorted by name
// (so what is built from them does not depend on the order the filesystem
// lists them in).
absl::StatusOr<std::vector<DirectoryEntry>> ListDirectory(
    const FileDescriptor &dir);

}  // namespace dcfs::lane_rootfs

#endif  // DCFS_THIRD_PARTY_DEBIAN_LANE_ROOTFS_EXTRACT_H_
