// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What renameat2(2) does is said here as rename(2) says it, on a file system of
// two names; then what a cache has to do about it, for any ids and any flags.
#include "dcfs/rename_plan.h"

#include <linux/fs.h>  // NOLINT(misc-include-cleaner): stdio.h has RENAME_* too

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

#include "absl/base/nullability.h"
#include "bedrock/proof/proved_test.h"
#include "gtest/gtest.h"  // NOLINT(misc-include-cleaner): not in the proof

namespace dcfs {
namespace {

// What a name holds.
enum class Holds {
  kNothing,
  kObject,
  // The object that RENAME_WHITEOUT makes, which has no id in the cache.
  kWhiteout,
};
struct Entry {
  Holds what = Holds::kNothing;
  int64_t id = 0;  // of a kObject
};
bool Same(const Entry &one, const Entry &other) {
  return one.what == other.what && one.id == other.id;
}
struct TwoNames {
  Entry oldpath;
  Entry newpath;
};

// Whether the kernel takes `flags` (fs/namei.c:do_renameat2, Linux v6.18:
// EINVAL for a flag it does not know, and for RENAME_EXCHANGE with either of
// the others).
bool KernelTakes(uint32_t flags) {
  switch (flags) {
    case 0:
    case RENAME_NOREPLACE:
    case RENAME_WHITEOUT:
    case RENAME_NOREPLACE | RENAME_WHITEOUT:
    case RENAME_EXCHANGE:
      return true;
    default:
      return false;
  }
}

// The names after a renameat2(2), or nullopt if it fails for what they hold.
std::optional<TwoNames> AfterRename(TwoNames names, uint32_t flags) {
  bool exchange = (flags & RENAME_EXCHANGE) != 0;
  bool no_replace = (flags & RENAME_NOREPLACE) != 0;
  bool is_there = names.newpath.what != Holds::kNothing;
  // ENOENT, EEXIST.
  if ((exchange && !is_there) || (no_replace && is_there)) return std::nullopt;
  // "If oldpath and newpath are existing hard links referring to the same file,
  // then rename() does nothing, and returns a success status."
  if (Same(names.oldpath, names.newpath)) return names;
  if (exchange) {
    std::swap(names.oldpath, names.newpath);
    return names;
  }
  names.newpath = names.oldpath;
  bool whiteout = (flags & RENAME_WHITEOUT) != 0;
  names.oldpath = {.what = whiteout ? Holds::kWhiteout : Holds::kNothing};
  return names;
}

// How often `list` has `id`.
size_t Times(const IdList &list, int64_t id) {
  size_t times = 0;
  for (size_t i = 0; i < IdList::kMost; ++i) {
    if (i < list.count && list.ids[i] == id) ++times;
  }
  return times;
}

int64_t AnyId(const void *absl_nonnull name) {
  return static_cast<int64_t>(Any64(name));
}

// No object is one of the directories: a rename that would have one of them so
// is refused by the kernel, before it asks dcfs.
bool MayBeRenamed(const RenameNames &names) {
  bool source = names.src != names.parent && names.src != names.newparent;
  return source && names.dst != names.parent && names.dst != names.newparent;
}

RenameNames AnyNames() {
  RenameNames names = {.parent = AnyId("parent"),
                       .newparent = AnyId("newparent"),
                       .src = AnyId("src")};
  int64_t dst = AnyId("dst");
  if (Either("is there")) names.dst = dst;
  return names;
}

PROVED_TEST(RenamePlanTest, TheFlagsThatTheKernelTakesAreTaken) {
  uint32_t flags = Any32("flags");
  EXPECT_EQ(RenameTakesFlags(flags), KernelTakes(flags));
  SOMETIMES(RenameTakesFlags(flags));
}

// The cache marks `changed` before the call, which may yet fail or do nothing:
// both directories and both objects, each once, and nothing else. And what it
// reads after the call is among them.
PROVED_TEST(RenamePlanTest, WhatMayChangeIsMarkedOnce) {
  RenameNames names = AnyNames();
  uint32_t flags = Any32("flags");
  if (!MayBeRenamed(names) || !KernelTakes(flags)) return;
  bool exchange = (flags & RENAME_EXCHANGE) != 0;
  std::optional<RenamePlan> plan = PlanRename(names, flags);
  // An EEXIST is the backing's to say, so it has a plan.
  EXPECT_EQ(plan.has_value(), names.dst.has_value() || !exchange);
  if (!plan.has_value()) return;
  int64_t id = AnyId("id");
  bool named = id == names.parent || id == names.newparent || id == names.src ||
               id == names.dst;
  EXPECT_EQ(Times(plan->changed, id), named ? 1 : 0);
  EXPECT_TRUE(Times(plan->read_again, id) <= (named ? 1 : 0));
  bool other = names.dst.has_value() && *names.dst != names.src;
  EXPECT_EQ(plan->displaced.has_value(), other);
  if (other) EXPECT_EQ(plan->displaced, names.dst);
  EXPECT_EQ(plan->replaced, other && !exchange);
  SOMETIMES(named);
  SOMETIMES(!named);
  SOMETIMES(other);
}

// A rename that succeeds is recorded as renameat2(2) leaves the two names, and
// everything it changes is read again, but an object that it replaced: that may
// be gone, and its removal reads it.
PROVED_TEST(RenamePlanTest, EveryRenameIsRecordedAsRenameat2LeavesIt) {
  RenameNames names = AnyNames();
  uint32_t flags = Any32("flags");
  if (!MayBeRenamed(names) || !KernelTakes(flags)) return;
  Entry source = {.what = Holds::kObject, .id = names.src};
  Entry destination;
  if (names.dst.has_value()) {
    destination = {.what = Holds::kObject, .id = *names.dst};
  }
  std::optional<TwoNames> after =
      AfterRename({.oldpath = source, .newpath = destination}, flags);
  if (!after.has_value()) return;
  std::optional<RenamePlan> plan = PlanRename(names, flags);
  EXPECT_TRUE(plan.has_value());
  if (!plan.has_value()) return;

  // The caller records that.
  EXPECT_TRUE(Same(after->newpath, source));
  // Unknown only where the cache cannot know: it costs a read of the disk.
  Entry planned;
  switch (plan->old_name) {
    case RenamePlan::OldName::kNothing:
      break;
    case RenamePlan::OldName::kDestination:
      planned = destination;
      break;
    case RenamePlan::OldName::kUnknown:
      planned.what = Holds::kWhiteout;
      break;
  }
  EXPECT_TRUE(Same(planned, after->oldpath));

  bool old_changed = !Same(after->oldpath, source);
  bool new_changed = !Same(after->newpath, destination);
  EXPECT_EQ(plan->does_nothing, !old_changed && !new_changed);
  SOMETIMES(plan->does_nothing);
  bool lost = names.dst.has_value() && !Same(after->oldpath, destination) &&
              !Same(after->newpath, destination);
  EXPECT_EQ(plan->replaced, lost);
  SOMETIMES(lost);
  if (lost) EXPECT_EQ(Times(plan->read_again, *names.dst), 0);
  if (plan->does_nothing) return;
  EXPECT_EQ(Times(plan->read_again, names.parent), 1);
  EXPECT_EQ(Times(plan->read_again, names.newparent), 1);
  EXPECT_EQ(Times(plan->read_again, names.src), 1);
  if (names.dst.has_value() && !lost) {
    EXPECT_EQ(Times(plan->read_again, *names.dst), 1);
  }
}

}  // namespace
}  // namespace dcfs
