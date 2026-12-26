// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TOOLS_SQLITE_PROOF_PROOF_ONLY_CACHE_WORLD_H_
#define TOOLS_SQLITE_PROOF_PROOF_ONLY_CACHE_WORLD_H_

#include <array>
#include <string_view>

#include "absl/base/nullability.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/mount_fds.h"
#include "dcfs/sqlite.h"

namespace dcfs {

// The setup of the proofs over the cache's database (cache_world.cc, which runs
// natively): a database that dcfs opened and gave its schema, in the files of
// os_stubs.cc. The root, inode 1, is a directory whose children are not all
// known. It has two names in the cache: kPresent, of inode 2, and kAbsent.
inline constexpr std::string_view kPresent = "ab";
inline constexpr std::string_view kAbsent = "zz";

// The world of the setup, for `main`.
Context &World();

void Check(bool condition, const void *absl_nonnull what);

// Any name of two bytes.
std::array<char, 2> AnyName();

// What the cache knows of `name` in the root, after the setup alone.
LookupResult::Kind KnownOf(std::string_view name);

// Checks that a lookup of `name` in the root answers `kind`, in World() and in
// another connection, which reads the files.
void CheckLookup(std::string_view name, LookupResult::Kind kind,
                 const void *absl_nonnull what);

}  // namespace dcfs

#endif  // TOOLS_SQLITE_PROOF_PROOF_ONLY_CACHE_WORLD_H_
