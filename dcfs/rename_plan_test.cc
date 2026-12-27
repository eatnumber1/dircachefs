// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Every rename that differs from another in what PlanRename may tell apart:
// which of the ids are one, and the flags. What renameat2(2) does is said here
// as rename(2) says it, on a file system of two names; then what a cache has to
// do about it.
#include "dcfs/rename_plan.h"

#include <linux/fs.h>  // NOLINT(misc-include-cleaner): stdio.h has RENAME_* too

#include <cstdint>
#include <optional>
#include <utility>

#include "absl/algorithm/container.h"
#include "absl/container/btree_set.h"
#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::AnyOfArray;
using ::testing::Each;
using ::testing::UnorderedElementsAreArray;

// The object that RENAME_WHITEOUT makes, which has no id in the cache.
constexpr int64_t kWhiteout = -1;

// What a name in a directory holds, if anything.
struct Entry {
  int64_t directory = 0;
  std::optional<int64_t> object;
};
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
  bool is_there = names.newpath.object.has_value();
  // ENOENT, EEXIST.
  if ((exchange && !is_there) || (no_replace && is_there)) return std::nullopt;
  // "If oldpath and newpath are existing hard links referring to the same file,
  // then rename() does nothing, and returns a success status."
  if (names.oldpath.object == names.newpath.object) return names;
  if (exchange) {
    std::swap(names.oldpath.object, names.newpath.object);
    return names;
  }
  names.newpath.object = std::exchange(names.oldpath.object, std::nullopt);
  if ((flags & RENAME_WHITEOUT) != 0) names.oldpath.object = kWhiteout;
  return names;
}

// What the plan says the old name holds after; nullopt for "unknown".
std::optional<std::optional<int64_t>> PlannedOldName(const RenamePlan &plan,
                                                     const RenameNames &names) {
  switch (plan.old_name) {
    case RenamePlan::OldName::kNothing:
      return std::optional<int64_t>();
    case RenamePlan::OldName::kDestination:
      return names.dst;
    case RenamePlan::OldName::kUnknown:
      break;
  }
  return std::nullopt;
}

// The times (and of a directory the link count) of `id` have changed, if
// `changed`; or it has lost its name, if `lost`.
void ExpectSeenTo(const RenamePlan &plan, int64_t id, bool changed, bool lost) {
  SCOPED_TRACE(absl::StrCat("inode ", id));
  auto drops = absl::c_count(plan.changed.Span(), id);
  auto reads = absl::c_count(plan.read_again.Span(), id);
  EXPECT_LE(drops, 1);
  if (changed) EXPECT_EQ(drops, 1) << "known still, whatever comes of it";
  // One that has lost its name may be gone: its removal reads it.
  EXPECT_EQ(plan.replaced && plan.displaced == id, lost);
  EXPECT_LE(reads, lost ? 0 : 1);
  if (changed && !lost) EXPECT_EQ(reads, 1) << "the cache keeps what it was";
}

// `plan` is what a cache has to do about a rename that made `after` of
// `before`.
void ExpectRecorded(const RenamePlan &plan, const RenameNames &names,
                    const TwoNames &before, const TwoNames &after) {
  EXPECT_EQ(after.newpath.object, names.src) << "the caller records that";
  // Unknown only where the cache cannot know: it costs a read of the disk.
  std::optional<std::optional<int64_t>> old_name = PlannedOldName(plan, names);
  EXPECT_EQ(!old_name.has_value(), after.oldpath.object == kWhiteout);
  if (old_name.has_value()) EXPECT_EQ(*old_name, after.oldpath.object);

  bool old_changed = after.oldpath.object != before.oldpath.object;
  bool new_changed = after.newpath.object != before.newpath.object;
  EXPECT_EQ(plan.does_nothing, !old_changed && !new_changed);
  ExpectSeenTo(plan, before.oldpath.directory, old_changed, /*lost=*/false);
  ExpectSeenTo(plan, before.newpath.directory, new_changed, /*lost=*/false);
  ExpectSeenTo(plan, names.src, old_changed, /*lost=*/false);
  if (names.dst.has_value() && *names.dst != names.src) {
    EXPECT_EQ(plan.displaced, names.dst);
    bool lost = after.oldpath.object != names.dst;
    ExpectSeenTo(plan, *names.dst, /*changed=*/true, lost);
  } else {
    EXPECT_EQ(plan.displaced, std::nullopt);
  }
}

// The cache marks `changed` before the call, which may yet fail or do nothing:
// both directories and both objects, each once, and nothing else.
void ExpectMarked(const RenamePlan &plan, const RenameNames &names) {
  absl::btree_set<int64_t> all = {names.parent, names.newparent, names.src};
  if (names.dst.has_value()) all.insert(*names.dst);
  EXPECT_THAT(plan.changed.Span(), UnorderedElementsAreArray(all));
  // And what it reads after the call is among them.
  EXPECT_THAT(plan.read_again.Span(), Each(AnyOfArray(all)));
}

void ExpectPlanned(const RenameNames &names, uint32_t flags) {
  ASSERT_EQ(RenameTakesFlags(flags), KernelTakes(flags));
  if (!KernelTakes(flags)) return;
  TwoNames before = {
      .oldpath = {.directory = names.parent, .object = names.src},
      .newpath = {.directory = names.newparent, .object = names.dst}};
  std::optional<TwoNames> after = AfterRename(before, flags);
  std::optional<RenamePlan> plan = PlanRename(names, flags);
  // An EEXIST is the backing's to say, so it has a plan, whose first half is
  // carried out before the call: what is there marked, and held.
  bool exchanges = (flags & RENAME_EXCHANGE) != 0;
  EXPECT_EQ(plan.has_value(), after.has_value() || !exchanges);
  if (!plan.has_value()) return;
  ExpectMarked(*plan, names);
  if (after.has_value()) {
    ExpectRecorded(*plan, names, before, *after);
    return;
  }
  bool other = names.dst != names.src;
  EXPECT_EQ(plan->displaced, other ? names.dst : std::nullopt);
  EXPECT_EQ(plan->replaced, other);
}

TEST(RenamePlanTest, EveryRenameIsRecordedAsRenameat2LeavesIt) {
  // The others differ from these above the lower 32 bits alone.
  constexpr int64_t kParent = 1;
  constexpr int64_t kSource = 2;
  constexpr int64_t kFar = int64_t{1} << 32;
  constexpr uint32_t kFirstUnknown = 1U << 3;
  for (int64_t newparent : {kParent, kParent + kFar}) {
    for (std::optional<int64_t> dst :
         {std::optional<int64_t>(), std::optional(kSource),
          std::optional(kSource + kFar)}) {
      auto with = [&](uint32_t flags) {
        SCOPED_TRACE(absl::StrCat("new parent ", newparent, ", destination ",
                                  dst.has_value() ? absl::StrCat(*dst) : "none",
                                  ", flags ", flags));
        ExpectPlanned({.parent = kParent,
                       .newparent = newparent,
                       .src = kSource,
                       .dst = dst},
                      flags);
      };
      for (uint32_t flags = 0; flags < kFirstUnknown; ++flags) with(flags);
      for (uint32_t bit = kFirstUnknown; bit != 0; bit <<= 1) with(bit);
    }
  }
}

}  // namespace
}  // namespace dcfs
