// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// DirCacheFS::PrepareNames by its contract alone (prepared_names.h), for the
// proofs of the renames on NFS: with the function itself crux takes 16 GB for
// some of them.
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "tools/parser_proof/cache_invariant.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/names_ghost.h"
#include "tools/parser_proof/nfs_names_ghost.h"
#include "tools/parser_proof/prepared_names.h"

namespace dcfs {
namespace {

using Kind = LookupResult::Kind;

// Puts any value. (What the clauses leave of a row's links is 32 bits, and of a
// name one of these; to say so at once is less for crux.)
struct AnyValue {
  static void Flag(bool &to, bool /*now*/) { to = Either("prepared"); }
  static void NotForgotten(bool &to, bool /*now*/, bool forgotten) {
    to = !forgotten;
  }
  static void Links(uint64_t &to, uint64_t /*now*/) {
    to = Any32("prepared-links");
  }
  static void Name(Dentry &to, const Dentry & /*now*/, InodeId holds,
                   bool may_be_another) {
    to = {};
    if (Either("prepared-absent")) to.kind = Kind::kNegative;
    if (Either("prepared-found")) {
      bool another = may_be_another && Either("prepared-another");
      to = {.kind = Kind::kFound, .id = another ? kUnseen : holds};
    }
  }
  static void Errno(int &to, int /*now*/) {
    to = static_cast<int>(Any32("prepared-errno"));
  }
};

// What a request may be refused with: an errno, or a failure of the database.
absl::Status AnyRefusal() {
  return Either("prepared-database-error") ? AnyDatabaseError() : AnyErrno();
}

}  // namespace

absl::Status PrepareNames(void *absl_nonnull, Request &,
                          std::initializer_list<NameToPrepare> names) {
  Check(All(!g_names.asked, !g_names.in_flight, !g_names.begun,
            g_names.transactions == 0),
        "prepared-late");
  Check(names.size() == kNames, "other-names");
  constexpr std::array<std::string_view, kNames> kTexts = {"a", "b"};
  size_t place = 0;
  for (const NameToPrepare &name : names) {
    Check(name.directory == kIds[g_names.directory[place]] &&
              name.name == kTexts[place],
          "other-names");
    ++place;
  }
  absl::Status answer =
      Either("prepare-refused") ? AnyRefusal() : absl::OkStatus();
  NamesState before = {.names = g_names, .nfs = g_nfs_names};
  NamesState after = before;
  EachThatMayChange(after, before, AnyValue());
  g_names = after.names;
  g_nfs_names = after.nfs;
  AllClauses all;
  EachClauseOfThePrepared(all);
  EachClauseOfTheAnswer(before.names, answer, all);
  Assume(all.hold());
  return answer;
}

}  // namespace dcfs
