// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a renameat2(2) that succeeds changes, decided from what its two names
// hold, with no I/O (DirCacheFS::Rename does it): plain data in, plain data
// out.
#ifndef DCFS_RENAME_PLAN_H_
#define DCFS_RENAME_PLAN_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace dcfs {

// The directories of the old and the new name, the object of the old name, and
// that of the new one if it has any. Inodes' ids. Of a rename that succeeds an
// object is neither of the directories (the kernel refuses to move a directory
// into itself, and to replace one that is not empty); of another, a plan's
// lists may hold an id twice, and nobody reads them.
struct RenameNames {
  int64_t parent = 0;
  int64_t newparent = 0;
  int64_t src = 0;
  std::optional<int64_t> dst = std::nullopt;
};

// A few ids, in order: at most both directories and both objects.
struct IdList {
  static constexpr size_t kMost = 4;
  std::array<int64_t, kMost> ids = {};
  size_t count = 0;

  void Add(int64_t id) { ids[count++] = id; }
  std::span<const int64_t> Span() const { return std::span(ids).first(count); }
};

struct RenamePlan {
  // What the old name holds after. (The new one holds the source.)
  enum class OldName {
    kNothing,
    kDestination,
    // A whiteout, a new object that nobody has looked at.
    kUnknown,
  };
  OldName old_name = OldName::kNothing;
  // Both names are the source's already: rename(2) then does nothing.
  bool does_nothing = false;
  // The object the new name held, if it is another than the source.
  std::optional<int64_t> displaced = std::nullopt;
  // Whether that loses the name for nothing, as by an unlink. Else it has the
  // old name now.
  bool replaced = false;
  // Whose attributes have changed and are read again: all that the rename
  // changes but a replaced object, which may be gone.
  IdList read_again;
  // Whose attributes the rename changes, if it succeeds and does anything: the
  // cache marks them before the call (BeginRename), and the kernel's are
  // dropped after it.
  IdList changed;
};

// Whether renameat2(2) knows `flags`, and takes them together.
bool RenameTakesFlags(uint32_t flags);

// nullopt: there is nothing to exchange with. `flags` are such as
// RenameTakesFlags.
std::optional<RenamePlan> PlanRename(const RenameNames &names, uint32_t flags);

}  // namespace dcfs

#endif  // DCFS_RENAME_PLAN_H_
