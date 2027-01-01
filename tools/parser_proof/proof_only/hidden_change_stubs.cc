// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proofs of its changes of hidden names
// (harness_hidden_change.cc): the calls on the NFS server and on the cache's
// database, and what dcfs keeps of the names. Each checks what must be so
// before it, may fail, and changes the ghost (hidden_change_ghost.h).
#include <linux/stat.h>

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/btree_set.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/backing.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/hidden_files.h"
#include "dcfs/hidden_names.h"
#include "dcfs/interrupted_readings.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/open_files.h"
#include "dcfs/silly_renames.h"
#include "tools/parser_proof/hidden_change_ghost.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/proof_only/mutation_names.h"
#include "tools/parser_proof/proof_only/raw_answer.h"

namespace dcfs {

HiddenChangeGhost g_change;

HiddenOne &HiddenOf(uint64_t ino) {
  auto &[needed, other] = g_change.names;
  Check(ino == needed.ino || ino == other.ino, "file-of-another");
  return ino == needed.ino ? needed : other;
}

namespace {

bool Fails(const void *absl_nonnull step) {
  if (!Either(step)) return false;
  g_change.failed = true;
  return true;
}

HiddenFiles::HiddenName NameOf(const HiddenOne &hidden) {
  return {
      .ino = hidden.ino,
      .name = {.directory = kNamesDirectory, .name = std::string(hidden.name)}};
}

// Before the server is asked to change the name of `hidden`.
void CheckMayChange(const Mutation &mutation, const HiddenFiles &hidden_files,
                    const HiddenOne &hidden, const NameInDirectory &name) {
  Check(name.directory == kNamesDirectory && name.name == hidden.name,
        "another-name");
  Check(hidden.known, "unknown-name");
  if (hidden.has_row) CheckNames(mutation, hidden.file);
  Check(g_change.settled, "taken-name-lost");
  Check(g_change.changing == hidden.ino && !g_change.asked, "not-begun");
  Check(hidden_files.Changing(), "unannounced");
  Check(g_change.dropped_directory, "not-dropped");
  Check(g_change.dropped_file || !hidden.has_row, "not-dropped");
  Check(g_change.time_kept, "time-not-kept");
  Check(g_change.changes_directory != g_change.empties, "directory-not-noted");
}

// What the server says of it.
absl::Status Asked() {
  g_change.asked = g_change.ever_asked = true;
  g_change.client_asked = false;
  g_change.time_given_back = false;
  if (Fails("server")) return AnyErrno();
  return absl::OkStatus();
}

}  // namespace

absl::Status SettleTakenName(Context &, Request &, HiddenFiles &) {
  Check(g_change.changing == 0, "settled-in-a-change");
  if (Fails("settle")) return AnyErrno();
  g_change.settled = true;
  return absl::OkStatus();
}

absl::StatusOr<CachedAttr> GetAttr(Context &, InodeId id) {
  Check(id == kNamesDirectory, "row-of-another");
  if (Fails("row")) return AnyDatabaseError();
  CachedAttr attr;
  attr.backing_ino = static_cast<uint64_t>(id);
  return attr;
}

absl::StatusOr<Mutation> BeginMutation(Context &ctx,
                                       std::span<const InodeId> ids,
                                       absl::FunctionRef<absl::Status()> body,
                                       DirtyNeeds, std::span<const InodeId>) {
  if (Fails("phase-1")) return AnyDatabaseError();
  absl::Status done = body();
  if (!done.ok()) return done;
  Mutation mutation(&ctx);
  for (InodeId id : ids) mutation.ids_.emplace_back(id, 1);
  return mutation;
}
absl::StatusOr<Mutation> BeginHiddenNameChange(
    Context &ctx, std::span<const InodeId> directories, uint64_t ino) {
  Check(g_change.changing == 0, "two-changes-at-once");
  const HiddenOne &hidden = HiddenOf(ino);
  // Either is what begins it: the one directory is in it, or the removal of
  // that has marked it already.
  Check(directories.empty() ||
            (directories.size() == 1 && directories[0] == kNamesDirectory),
        "change-in-another");
  std::array<InodeId, 2> ids = {hidden.file, kNamesDirectory};
  std::span<const InodeId> changed(ids);
  if (!hidden.has_row) changed = changed.subspan(1);
  if (directories.empty()) changed = changed.first(changed.size() - 1);
  return BeginMutation(ctx, changed,
                       [&] {
                         g_change.changing = ino;
                         g_change.changes_directory = !directories.empty();
                         g_change.asked = false;
                         g_change.dropped_file = false;
                         g_change.client_made = false;
                         return absl::OkStatus();
                       },
                       DirtyNeeds::kChanged, {});
}
// NOLINTBEGIN(readability-convert-member-functions-to-static): the classes are
// dcfs's own, whose members these are.
Mutation::Mutation(Mutation &&other) noexcept
    : ctx_(other.ctx_), ids_(std::move(other.ids_)) {
  other.ctx_ = nullptr;
}
Mutation::~Mutation() {
  if (ctx_ != nullptr) End();
}
void Mutation::End() {
  if (g_change.changing == 0) return;
  Check(g_change.client_asked || !g_change.asked, "client-not-asked");
  bool drops_file = HiddenOf(g_change.changing).has_row;
  Check(!g_change.client_made ||
            (g_change.suspect && g_change.listed_again &&
             g_change.reading_dropped && g_change.dropped_directory &&
             (g_change.dropped_file || !drops_file)),
        "clients-name-not-looked-for");
  g_change.changing = 0;
  ids_.clear();
}

absl::Status KeepTimeOf(Context &, Request &, HiddenFiles &, InodeId dir,
                        const CachedAttr &before) {
  Check(std::cmp_equal(before.backing_ino, dir), "time-of-another");
  Check(dir == kNamesDirectory || dir == kOtherDirectory, "time-of-another");
  if (Fails("keep-time")) return AnyErrno();
  (dir == kNamesDirectory ? g_change.time_kept : g_change.other_time_kept) =
      true;
  return absl::OkStatus();
}

absl::Status RemoveHiddenAt(Context &, Request &, const Mutation &mutation,
                            HiddenFiles &hidden_files, uint64_t ino,
                            const NameInDirectory &name) {
  HiddenOne &hidden = HiddenOf(ino);
  CheckMayChange(mutation, hidden_files, hidden, name);
  Check(!hidden.needed, "needed-file-lost");
  Check(!g_change.stops || g_change.closed, "removed-while-open");
  absl::Status answer = Asked();
  if (!answer.ok()) return answer;
  hidden.removed = true;
  hidden.known = hidden.waits = false;
  return answer;
}

absl::Status MoveHiddenTo(Context &, Request &, const Mutation &mutation,
                          HiddenFiles &hidden_files,
                          const HiddenFiles::HiddenName &hidden, InodeId to) {
  HiddenOne &moved = HiddenOf(hidden.ino);
  CheckMayChange(mutation, hidden_files, moved, hidden.name);
  Check(to == g_change.moves_to, "moved-elsewhere");
  Check(to == kNamesDirectory ||
            (g_change.dropped_other && g_change.other_time_kept),
        "time-not-kept");
  if (to != kNamesDirectory) {
    const auto &[one, other] = g_change.names;
    Check(!one.waits && !other.waits, "moved-first");
  }
  absl::Status answer = Asked();
  if (!answer.ok()) return answer;
  moved.moved = true;
  moved.known = false;
  return answer;
}

absl::StatusOr<std::optional<std::vector<HiddenFiles::HiddenName>>>
OnlyHiddenNamesIn(Context &, Request &, InodeId dir) {
  Check(dir == kNamesDirectory, "listed-another");
  if (Fails("list")) return AnyErrno();
  // It gives such a name back first, before it lists.
  g_change.settled = true;
  if (g_change.has_other_name) return std::nullopt;
  std::vector<HiddenFiles::HiddenName> names;
  for (const HiddenOne &hidden : g_change.names) {
    if (hidden.known) names.push_back(NameOf(hidden));
  }
  return names;
}

absl::Status MarkDirComplete(Context &, InodeId dir, bool complete) {
  Check(dir == kNamesDirectory && !complete, "listed-again");
  g_change.listed_again = true;
  if (Either("mark-listing")) return AnyDatabaseError();
  return absl::OkStatus();
}

bool SillyRenames::MayHaveMadeOne() {
  g_change.client_asked = true;
  if (!Either("client-made-a-name")) return false;
  g_change.client_made = true;
  g_change.suspect = g_change.listed_again = g_change.reading_dropped = false;
  g_change.dropped_directory = g_change.dropped_file = false;
  return true;
}
void InterruptedReadings::Drop(int64_t directory) {
  Check(directory == kNamesDirectory, "dropped-another-reading");
  g_change.reading_dropped = true;
}

void HiddenFiles::Suspect(const AnswerMark &mark, int64_t directory,
                          std::span<const int64_t> files) {
  Check(mark.Names(directory), "not-marked");
  for (int64_t file : files) Check(mark.Names(file), "not-marked");
  Check(directory == kNamesDirectory, "suspects-another");
  const HiddenOne &hidden = HiddenOf(g_change.changing);
  bool found = !hidden.has_row;
  for (int64_t file : files) found = found || file == hidden.file;
  Check(found, "suspects-another");
  g_change.suspect = true;
}
void HiddenFiles::Wait(uint64_t ino, const NameInDirectory &name) {
  HiddenOne &hidden = HiddenOf(ino);
  Check(name.directory == kNamesDirectory && name.name == hidden.name,
        "another-name");
  Check(hidden.known, "waits-though-gone");
  hidden.waits = true;
}
std::vector<HiddenFiles::HiddenName> HiddenFiles::WaitingIn(
    int64_t directory) const {
  Check(directory == kNamesDirectory, "waiting-in-another");
  std::vector<HiddenName> names;
  for (const HiddenOne &hidden : g_change.names) {
    if (hidden.known && hidden.waits) names.push_back(NameOf(hidden));
  }
  return names;
}
std::vector<HiddenFiles::HiddenName> HiddenFiles::Names() const {
  std::vector<HiddenName> names;
  for (const HiddenOne &hidden : g_change.names) {
    if (hidden.known) names.push_back(NameOf(hidden));
  }
  return names;
}
std::vector<NameInDirectory> HiddenFiles::NamesOf(uint64_t ino) const {
  const HiddenOne &hidden = HiddenOf(ino);
  std::vector<NameInDirectory> names;
  if (hidden.known) names.push_back(NameOf(hidden).name);
  return names;
}
absl::btree_set<HiddenFiles::HiddenName> HiddenFiles::EndPrior() {
  absl::btree_set<HiddenName> ended;
  for (HiddenOne &hidden : g_change.names) {
    if (hidden.known) ended.insert(NameOf(hidden));
    hidden.prior = false;
  }
  return ended;
}
std::vector<int64_t> HiddenFiles::DirectoriesWithTimes() const {
  return {kNamesDirectory};
}
absl::Status HiddenFiles::ForgetDirectories() {
  g_change.notes_forgotten = true;
  if (Either("forget-notes")) return AnyDatabaseError();
  return absl::OkStatus();
}
void OpenFiles::Clear() { g_change.closed = true; }
// NOLINTEND(readability-convert-member-functions-to-static)

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`.
bool IsPrior(
    const HiddenFiles *absl_nonnull,
    const HiddenFiles::HiddenName
        &hidden) __asm__("_ZNK4dcfs11HiddenFiles7IsPriorERKNS0_10HiddenNameE");
bool IsPrior(const HiddenFiles *absl_nonnull,
             const HiddenFiles::HiddenName &hidden) {
  return HiddenOf(hidden.ino).prior;
}

Raw<bool>
HasShown(Context &, Request &, const HiddenFiles::HiddenName &hidden) __asm__(
    "_ZN4dcfs12HasShownNameERNS_7ContextERNS_7RequestERKNS_"
    "11HiddenFiles10HiddenNameE");
Raw<bool> HasShown(Context &, Request &,
                   const HiddenFiles::HiddenName &hidden) {
  HiddenOne &one = HiddenOf(hidden.ino);
  one.looked_up = true;
  bool fails = Fails("look-up");
  // Only one that is known to have no such name may lose the hidden one.
  one.needed = fails || Either("shown");
  return {Inlined(fails ? AnyErrno() : absl::OkStatus()), one.needed};
}
// NOLINTEND(misc-use-internal-linkage)

// It gives a directory its time back.
absl::StatusOr<struct statx> StatNode(Context &, Request &, InodeId id) {
  Check(id == kNamesDirectory, "time-of-another");
  g_change.time_given_back = g_change.ever_asked = true;
  if (Fails("stat")) return AnyErrno();
  struct statx stx = {};
  return stx;
}

bool MayBeHiddenName(std::string_view name) {
  for (const HiddenOne &hidden : g_change.names) {
    if (hidden.name == name) return true;
  }
  return Either("begins-as-a-hidden-name");
}

}  // namespace dcfs
