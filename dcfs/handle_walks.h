// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_HANDLE_WALKS_H_
#define DCFS_HANDLE_WALKS_H_

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "absl/container/btree_map.h"
#include "absl/container/flat_hash_set.h"
#include "dcfs/protocol_events.h"

namespace dcfs {

// The names in the directory of a dcfs.mountpoints name that are found though a
// listing shows none (DirCacheFS::ServeMountpoint): those by which the kernel
// connects an object that it opened by handle. docs/design.md, "Handles below a
// mountpoint name", has the kernel's walk.
//  - The walk's own listing, told by its open (IsWalk), gives the children that
//    the kernel holds, which the opened one is.
//  - Each is then found by whoever asks, until the kernel forgets it. Whom the
//    directory lets search it, the kernel decides, as on the backing.
class HandleWalks {
 public:
  // An open directory, as an OPENDIR's reply has it.
  using Handle = uint64_t;

  // Whether an OPENDIR with the open's `flags` is get_name's own, which opens
  // the directory with O_RDONLY and nothing else (fs/exportfs/expfs.c). Each
  // open of a 64-bit program adds O_LARGEFILE (fs/open.c:force_o_largefile). A
  // kernel that adds a flag has its walks taken for a program's: ESTALE.
  // Pinned: FuseHandlesTest.OnlyTheExportCodesOpenOfADirectoryHasNoFlags
  static bool IsWalk(uint32_t flags) { return flags == 0; }

  void Opened(Handle handle) { open_.insert(handle); }
  bool IsOpen(Handle handle) const { return open_.contains(handle); }
  void Released(Handle handle) { open_.erase(handle); }

  // A walk's listing of `parent` gave `name`, which is the held `child`'s.
  void Listed(Ino parent, std::string_view name, Ino child) {
    children_.insert_or_assign(std::pair(parent, std::string(name)), child);
  }

  // The child that a walk's listing of `parent` had at `name`, if it is held.
  std::optional<Ino> ChildAt(Ino parent, std::string_view name) const {
    if (children_.empty()) return std::nullopt;
    auto it = children_.find(std::pair(parent, std::string(name)));
    if (it == children_.end()) return std::nullopt;
    return it->second;
  }

  // The kernel holds `child` no more.
  void Forgot(Ino child) {
    if (children_.empty()) return;
    absl::erase_if(children_,
                   [child](const auto &at) { return at.second == child; });
  }

 private:
  absl::flat_hash_set<Handle> open_;
  absl::btree_map<std::pair<Ino, std::string>, Ino> children_;
};

}  // namespace dcfs

#endif  // DCFS_HANDLE_WALKS_H_
