// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_SUBVOLUME_H_
#define DCFS_SUBVOLUME_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <variant>

#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"

// A btrfs subvolume below SOURCE is served as a stub directory whose
// identity is derived from the subvolume, not stored: the same after a
// restart, a cache wipe or a cold start
// (docs/plan/notes/clone-of-source-plan-2026-12-15.md, slice S5a;
// formal/ident.tla, SubId and SubGen; formal/lifetime.tla, SubId).
namespace dcfs {

// A subvolume's nodeid is this plus its tree id. No backing inode number
// reaches it (backing.cc refuses one that does), and no row id does.
inline constexpr uint64_t kSubvolumeNodeidBase = uint64_t{1} << 63;

// A snapshot's placeholder of a nested subvolume (Placeholder) gets a nodeid
// from here up, each its own, from a counter in the cache (a wipe resets it,
// a power loss may roll it back: the random generation tells the two apart);
// a subvolume's tree id stays below 2^62, so the two ranges never meet.
inline constexpr uint64_t kPlaceholderNodeidBase =
    kSubvolumeNodeidBase + (uint64_t{1} << 62);

// The bytes of a subvolume's uuid (include/uapi/linux/btrfs.h:
// BTRFS_UUID_SIZE, Linux v6.18).
// Read, not pinned: a constant of the user API, which never changes.
inline constexpr size_t kUuidBytes = 16;
using SubvolumeUuid = std::array<uint8_t, kUuidBytes>;

// What BTRFS_IOC_GET_SUBVOL_INFO says identifies a subvolume.
struct SubvolumeInfo {
  uint64_t tree_id = 0;
  SubvolumeUuid uuid = {};
};

struct SubvolumeIdentity {
  uint64_t nodeid = 0;      // kSubvolumeNodeidBase + its tree id
  uint32_t generation = 0;  // SubvolumeGeneration of its uuid: never 0

  friend bool operator==(const SubvolumeIdentity &,
                         const SubvolumeIdentity &) = default;
  template <typename Sink>
  friend void AbslStringify(Sink &sink, const SubvolumeIdentity &identity) {
    absl::Format(&sink, "nodeid %u generation %u", identity.nodeid,
                 identity.generation);
  }
};

// The generation of the subvolume with `uuid`: its four little-endian 32-bit
// words XORed, 0 (which FUSE gives the root) mapped to kZeroUuidGeneration.
// Stable across processes and builds, as absl::Hash (salted) is not. btrfs
// draws each subvolume's and snapshot's uuid at random
// (fs/btrfs/ioctl.c:create_subvol, fs/btrfs/transaction.c:
// create_pending_snapshot, Linux v6.18: generate_random_guid), so the fold is
// uniform: one made again on a tree id gets the old generation with chance
// 2^-32 (formal/limitations/ident_subvol_generation_collision.cfg).
// Pinned: SubvolFactsTest.ASnapshotHasAFreshUuidAndItsSourcesAsParentUuid
// Pinned: SubvolFactsTest.ASubvolumeMadeWhileTheCloneIsHeldShowsWithANewTreeId
uint32_t SubvolumeGeneration(const SubvolumeUuid &uuid);

// chosen: any nonzero value; the fold of an all-zero uuid. Below SOURCE,
// only btrfs-convert's image subvolume before btrfs-progs v6.10 has one
// (btrfs-progs also leaves one on tree 5, never below SOURCE), with
// otransid 0, so this is also what the low 32 bits of its otransid, never
// 0, would give (row F1346, question (1); formal/README.md, "The identity
// model").
inline constexpr uint32_t kZeroUuidGeneration = 1;

// The identity of `info`'s subvolume. ENOTSUP for a tree id at or above
// 2^62, which would reach the placeholders' nodeids or wrap past 2^64
// (formal/ident.tla, Servable): btrfs hands out objectids up to
// BTRFS_LAST_FREE_OBJECTID, 2^64 - 256 (include/uapi/linux/btrfs_tree.h,
// Linux v6.18), though none reaches 2^62.
// Read, not pinned: no test can use up 2^62 ids.
absl::StatusOr<SubvolumeIdentity> DeriveSubvolumeIdentity(
    const SubvolumeInfo &info);

// A boundary with nothing of its own to derive an identity from: the empty
// directory (inode 2) that a btrfs snapshot shows where its source held a
// nested subvolume (fs/btrfs/inode.c:new_simple_dir, Linux v6.18), or an
// automount point (IsAutomountPoint in backing.cc). Each gets a nodeid of its
// own from kPlaceholderNodeidBase up, from a counter in the cache, and a random
// generation (SetRefused): the same two for two would make the kernel move one
// directory's dentry to the other (fs/dcache.c:__d_unalias, Linux v6.18).
// Attributes: DirCacheFS::PlaceholderAttr; an automount point's, its probe's.
// Pinned: SubvolFactsTest.ASnapshotShowsAnEmptyPlaceholderForANestedSubvolume
// Pinned: KernelFactsFuseRequestsTest.ADirectoryOfTwoNamesMovesToTheLastOne
struct Placeholder {
  friend bool operator==(const Placeholder &, const Placeholder &) = default;
};

// What a subvolume boundary is served as.
using BoundaryIdentity = std::variant<SubvolumeIdentity, Placeholder>;

}  // namespace dcfs

#endif  // DCFS_SUBVOLUME_H_
