// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// UserStores (dcfs/user_stores.h), proved as it is, over every order of opens,
// stores, looks and sets: one step from any state keeps what every state has,
// so any number of steps do. In every state the file is as last seen exactly
// if nobody has stored in it since.
//
// Proved of each step, though any removal may fail, and a store may come after
// each reading of the file:
// - a look after a store takes the bits, or fails, and then the next one tries
//   again;
// - a look with no store since the last look or set takes nothing, so that no
//   chmod that dcfs made after the last store is undone;
// - a chmod that is made though the removal before it failed is not undone
//   either, and a store since is still found out;
// - the bits are taken as from a writer in exactly the groups that each opener
//   is in, and in none if one's are not known.
//
// - once it is over, no user's store is owed and none can come without an open,
//   and the kernel was asked only about a file with bits that nobody had open
//   for writing.
//
// The premise: a store leaves another size or mtime than the one last seen.
//
// Not covered: a store through a mapping between a set of the size or the times
// and the reading after it.

#include PROVED_HEADER

#include <linux/stat.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <cstdint>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "bedrock/credentials.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {
namespace {

struct statx AnyContent() {
  struct statx stx{};
  stx.stx_size = Any64("size");
  stx.stx_mtime.tv_sec = static_cast<int64_t>(Any64("mtime-sec"));
  stx.stx_mtime.tv_nsec = Any32("mtime-nsec");
  // No part of the answer.
  stx.stx_ctime.tv_sec = static_cast<int64_t>(Any64("ctime-sec"));
  return stx;
}

bool Same(const struct statx &a, const struct statx &b) {
  return a.stx_size == b.stx_size && a.stx_mtime.tv_sec == b.stx_mtime.tv_sec &&
         a.stx_mtime.tv_nsec == b.stx_mtime.tv_nsec;
}

// What is asked of one path after the other, as Crux knows no vector whose
// length is not one number.
struct Case {
  bool first_unknown = false;
  bool another_opens = false;
  bool second_unknown = false;
};
constexpr Case kCases[] = {
    {},
    {.first_unknown = true},
    {.another_opens = true},
    {.another_opens = true, .second_unknown = true},
    {.first_unknown = true, .another_opens = true},
};

// No file's, and no user's.
constexpr gid_t kNoId = static_cast<gid_t>(-1);

Credentials AnyUser(bool groups_unknown) {
  Credentials who{.uid = Any32("uid"),
                  .gid = Any32("gid"),
                  .groups = {Any32("group")},
                  .capabilities = {}};
  who.groups_unknown = groups_unknown;
  return who;
}

bool IsIn(const Credentials &who, gid_t group) {
  return !who.groups_unknown &&
         (who.gid == group || absl::c_linear_search(who.groups, group));
}

// The file, and what is true of it.
struct File {
  struct statx now = {};
  // As dcfs last saw it, or set it.
  struct statx seen = {};
  bool stored_since = false;
  // And since dcfs read it for the look.
  bool stored_since_read = false;
  // Setuid or setgid.
  bool has_bits = false;
};

void MaybeStore(File &file) {
  if (!Either("store")) return;
  file.now = AnyContent();
  Assume(!Same(file.now, file.seen));
  file.stored_since = true;
  file.stored_since_read = true;
}

// dcfs has seen the file as `seen`, and it was stored in since or not.
void SeenAs(File &file, const struct statx &seen, bool stored_since) {
  file.seen = seen;
  file.stored_since = stored_since;
  if (stored_since) Assume(!Same(file.now, file.seen));
}

void CheckState(const File &file) {
  Check(Same(file.now, file.seen) == !file.stored_since, "state");
}

// What takes the bits for UserStores.
struct Removal {
  absl::Status operator()(const Credentials &who) {
    ++calls;
    Check(!who.cap_fsetid_over_inode, "as-a-capable-writer");
    if (group != kNoId) {
      Check(IsIn(who, group) == all_are_in, "as-another-writer");
    }
    if (may_fail && Either("removal-fails")) {
      return {absl::StatusCode::kUnavailable, ""};
    }
    file.has_bits = false;
    return absl::OkStatus();
  }

  File &file;
  // Any group, and whether each opener is in it.
  gid_t group = kNoId;
  bool all_are_in = false;
  bool may_fail = true;
  int calls = 0;
};

// A look at the file as it was read before what may have been a store.
bool ProveLook(UserStores &stores, File &file, Removal &removal,
               const struct statx &read) {
  bool owed = file.stored_since;
  bool had_bits = file.has_bits;
  file.stored_since_read = false;
  MaybeStore(file);
  absl::Status looked = stores.Look(read, removal);
  Check(removal.calls == (owed ? 1 : 0), "removals");
  if (looked.ok()) {
    Check(!owed || !file.has_bits, "bits-left");
    Check(owed || file.has_bits == had_bits, "bits-taken");
    SeenAs(file, read, file.stored_since_read);
  } else {
    Check(owed, "failed-with-nothing-owed");
    // What was stored after the reading too.
    SeenAs(file, file.seen, true);
  }
  CheckState(file);
  return looked.ok();
}

// What dcfs then sets, if anything.
void MaybeSet(UserStores &stores, File &file, const struct statx &read) {
  if (Either("sets-the-mode")) {
    file.has_bits = Either("sets-bits");
    stores.SetByDcfs(read);
    SeenAs(file, read, file.stored_since_read);
  } else if (Either("sets-size-or-times")) {
    file.now = AnyContent();
    stores.SetByDcfs(file.now);
    SeenAs(file, file.now, false);
  }
  CheckState(file);
}

// Who may store in the file without another open.
struct Writers {
  // A user, by an open file or a mapping.
  bool user = false;
  // Anyone, by an open file, and by a mapping alone.
  bool open = false;
  bool mapped = false;
};

// dcfs asks whether it is over, at any state of the file and its writers, who
// may store and go at any time.
void ProveEnd(const UserStores &stores, File &file) {
  Writers writers{.open = Either("open"), .mapped = Either("mapped")};
  writers.user = (writers.open || writers.mapped) && Either("a-users");
  struct statx read = file.now;
  read.stx_mode = static_cast<uint16_t>(Any32("mode"));
  if (!UserStores::ShouldAskForWriters(read, writers.open)) return;
  Check(!writers.open, "a-writer-is-refused");
  Check((read.stx_mode & S_ISUID) != 0 || (read.stx_mode & S_ISGID) != 0,
        "asked-for-nothing");
  if (writers.user) MaybeStore(file);
  if (Either("unmapped")) writers = {};
  if (writers.mapped) return;
  if (!stores.IsOver(file.now)) return;
  Check(!file.stored_since, "over-with-a-store-owed");
}

void Prove(const Case &c) {
  File file;
  file.seen = AnyContent();
  file.now = file.seen;
  file.has_bits = Either("has-bits");
  Credentials first = AnyUser(c.first_unknown);
  UserStores stores(first, file.seen);
  // Any state: what was last seen is any content, and it was stored in since
  // or not.
  MaybeStore(file);
  CheckState(file);

  Removal removal{.file = file, .group = Any32("a-group")};
  removal.all_are_in = IsIn(first, removal.group);
  if (c.another_opens) {
    Credentials second = AnyUser(c.second_unknown);
    stores.AlsoOpenedBy(second);
    removal.all_are_in = removal.all_are_in && IsIn(second, removal.group);
  }

  // Each step but an open and a store begins with a look.
  struct statx read = file.now;
  bool looked = ProveLook(stores, file, removal, read);
  MaybeSet(stores, file, read);

  // The state that UserStores has is that of `file`: the next look goes by it.
  if (Either("asks-for-writers")) {
    ProveEnd(stores, file);
    return;
  }
  bool bits_then = file.has_bits;
  Removal next{.file = file, .may_fail = false};
  Check(stores.Look(file.now, next).ok(), "the-next-look-failed");
  Check((next.calls == 1) == file.stored_since, "the-next-look");
  Check(file.stored_since || file.has_bits == bits_then, "a-set-undone");
#ifdef VACUITY_ACCEPT
  if (looked && removal.calls == 1 && bits_then && next.calls == 0) {
    Check(false, "vacuity-accept");
  }
#endif
#ifdef VACUITY_REFUSE
  if (!looked && bits_then && next.calls == 1) Check(false, "vacuity-refuse");
#endif
  static_cast<void>(looked);
}

}  // namespace
}  // namespace dcfs

int main() {
  for (const dcfs::Case &c : dcfs::kCases) dcfs::Prove(c);
  return 0;
}
