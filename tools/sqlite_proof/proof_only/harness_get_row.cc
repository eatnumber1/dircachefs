// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// What the stand-ins of //tools/parser_proof say of the reads of a row, over
// the real SQLite: for every nodeid (but inode 2 for PRESENT_NAME), and while
// any one system call fails with EIO, or none. A run is of one read of
// dcfs/metadata_cache.cc (the macros). A row that is there is answered as it
// is. Without one the answer is NotFound, or no name; NotFound is also said of
// an xattr that is known to be absent. An error is of a call that failed, and
// is never NotFound, which dcfs takes to say that there is none. The connection
// has read nothing since the last change, so that it reads the files.
#include <cerrno>
#include <cstdint>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/proof/crucible.h"
#include "dcfs/metadata_cache.h"
#include "tools/sqlite_proof/proof_only/cache_world.h"
#include "tools/sqlite_proof/proof_only/os_ghost.h"

namespace dcfs {
namespace {

#if defined(GET_XATTR) || defined(XATTRS_RECORDED_WHOLE)
constexpr InodeId kKnownToHaveNone = 3;
#endif

#if defined(HOLDERS_OF) || defined(DIRTY_SINCE) || \
    defined(HOLDERS_OF_FAILED) || defined(DIRTY_SINCE_FAILED)
// What stands for the numbers of the two dirty rows: the root's, and that of
// kHeld, which one mutation made and which have one number.
struct Since {
  uint64_t root = 0;
  uint64_t held = 0;
};
constinit Since g_since;
#endif

// Read: whether the answer for `id` is what `row` says, which is null if there
// is none. MayBeNotFound: whether NotFound is that.
#ifdef GET_ATTR
absl::StatusOr<bool> Read(InodeId id, const WorldRow *absl_nullable row) {
  absl::StatusOr<CachedAttr> attr = GetAttr(BehindWorld(), id);
  if (!attr.ok()) return attr.status();
  return row != nullptr && Is(*attr, *row, /*marked=*/false);
}
bool MayBeNotFound(const WorldRow *absl_nullable row) { return row == nullptr; }
#elif defined(GET_ATTR_AND_HANDLE)
absl::StatusOr<bool> Read(InodeId id, const WorldRow *absl_nullable row) {
  absl::StatusOr<AttrAndHandle> read = GetAttrAndHandle(BehindWorld(), id);
  if (!read.ok()) return read.status();
  return row != nullptr && Is(read->attr, *row, /*marked=*/false) &&
         read->handle.handle_type == 1 && read->handle.bytes.size() == 1 &&
         read->handle.bytes.front() == row->handle;
}
bool MayBeNotFound(const WorldRow *absl_nullable row) {
  return row == nullptr || row->handle == 0;
}
#elif defined(PRESENT_NAME)
absl::StatusOr<bool> Read(InodeId id, const WorldRow *absl_nullable row) {
  auto name = PresentName(BehindWorld(), id);
  if (!name.ok()) return name.status();
  if (row == nullptr || row->parent == 0) return !name->has_value();
  return name->has_value() && (*name)->parent == row->parent &&
         (*name)->name == row->name;
}
bool MayBeNotFound(const WorldRow *absl_nullable) { return false; }
#elif defined(GET_XATTR)
absl::StatusOr<bool> Read(InodeId id, const WorldRow *absl_nullable row) {
  auto value = GetXattr(BehindWorld(), id, kChangedByWrites.front());
  if (!value.ok()) return value.status();
  if (row == nullptr || row->id == kKnownToHaveNone) return false;
  return row->id == kRootInode ? !value->has_value() : *value == "\x01";
}
bool MayBeNotFound(const WorldRow *absl_nullable row) {
  return row == nullptr || row->id == kKnownToHaveNone;
}
#elif defined(XATTRS_RECORDED_WHOLE)
absl::StatusOr<bool> Read(InodeId id, const WorldRow *absl_nullable) {
  absl::StatusOr<bool> whole = XattrsRecordedWhole(BehindWorld(), id);
  if (!whole.ok()) return whole.status();
  return *whole == (id == kKnownToHaveNone);
}
bool MayBeNotFound(const WorldRow *absl_nullable) { return false; }
#elif defined(GET_SUBVOLUME)
absl::StatusOr<bool> Read(InodeId id, const WorldRow *absl_nullable row) {
  absl::StatusOr<SubvolumeRow> read = GetSubvolume(BehindWorld(), id);
  if (!read.ok()) return read.status();
  return row != nullptr && read->id == row->id && read->parent == row->parent &&
         read->name == row->name && Is(read->attr, *row, /*marked=*/false);
}
bool MayBeNotFound(const WorldRow *absl_nullable row) { return row == nullptr; }
#elif defined(CACHED_PARENT_OF)
absl::StatusOr<bool> Read(InodeId id, const WorldRow *absl_nullable row) {
  auto parent = CachedParentOf(BehindWorld(), id);
  if (!parent.ok()) return parent.status();
  if (row == nullptr) return false;
  if (id == kRootInode) return *parent == kRootInode;
  return row->parent == 0 ? !parent->has_value() : *parent == row->parent;
}
bool MayBeNotFound(const WorldRow *absl_nullable row) { return row == nullptr; }
#elif defined(HOLDERS_OF) || defined(HOLDERS_OF_FAILED)
absl::StatusOr<bool> Read(InodeId id, const WorldRow *absl_nullable row) {
  absl::StatusOr<Holders> holders = HoldersOf(BehindWorld(), id);
  if (!holders.ok()) return holders.status();
  InodeId parent = row == nullptr ? 0 : row->parent;
  return holders->known == (parent != 0) &&
         holders->dirty_since == (parent == kRootInode ? g_since.root : 0);
}
bool MayBeNotFound(const WorldRow *absl_nullable) { return false; }
#elif defined(DIRTY_SINCE) || defined(DIRTY_SINCE_FAILED)
absl::StatusOr<bool> Read(InodeId id, const WorldRow *absl_nullable) {
  absl::StatusOr<uint64_t> since = DirtySince(BehindWorld(), id);
  if (!since.ok()) return since.status();
  if (id == kRootInode) return *since == g_since.root;
  return *since == (id == kHeld ? g_since.held : 0);
}
bool MayBeNotFound(const WorldRow *absl_nullable) { return false; }
#elif defined(IS_HELD)
absl::StatusOr<bool> Read(InodeId id, const WorldRow *absl_nullable) {
  absl::StatusOr<bool> held = IsHeld(BehindWorld(), id);
  if (!held.ok()) return held.status();
  return *held == (id == kHeld);
}
bool MayBeNotFound(const WorldRow *absl_nullable) { return false; }
#endif

// The row that is asked for, once what is asked is so. A stub's is made here,
// since each proof of what deletes a directory would pay for it.
const WorldRow *absl_nullable RowAsked(InodeId id) {
#ifdef GET_SUBVOLUME
  Check(AddStub(World()).ok(), "the-stub-before");
  return id == kStub.id ? &kStub : nullptr;
#else
#if defined(HOLDERS_OF_FAILED) || defined(DIRTY_SINCE_FAILED)
  Check(MarkSyncFailed(World(), kRootInode, EIO).ok(), "the-failure-before");
  g_since = {.root = kFailedDirectory, .held = DirtySeqOf(kHeld)};
#elif defined(HOLDERS_OF) || defined(DIRTY_SINCE)
  g_since = {.root = DirtySeqOf(kRootInode), .held = DirtySeqOf(kHeld)};
#endif
  return RowOf(id);
#endif
}

// Not covered: another errno than EIO, a read that gives fewer bytes than there
// are, more than one call that fails, memory that runs out, a row with values
// that dcfs never writes, a second row of one stub, or one with no time of
// birth, an object with two names, a dirty row that is no mutation's, a set
// with a name that is not known (but by harness_fill_xattrs.cc), and a read in
// an open transaction, which a failed one may end.
void Prove() {
  InodeId id = CrucibleInt64("id");
#ifdef PRESENT_NAME
  // Its name is too short for crux (cache_world.h).
  CrucibleAssume(static_cast<uint8_t>(id != 2), "", 0);
#endif
  const WorldRow *absl_nullable row = RowAsked(id);
  g_os.fail_at = CrucibleInt64("the call that fails");
  CrucibleAssume(static_cast<uint8_t>(g_os.fail_at >= 0), "", 0);
  g_os.armed = true;
  absl::StatusOr<bool> right = Read(id, row);
  g_os.armed = false;
  if (right.ok()) {
    Check(*right, "the-row");
#ifdef VACUITY_ACCEPT
    Check(false, "vacuity-accept");
#endif
    return;
  }
  if (right.status().code() == absl::StatusCode::kNotFound) {
    Check(MayBeNotFound(row), "not-found-though-there");
    return;
  }
  Check(g_os.failed, "an-error-with-no-failure");
#ifdef VACUITY_REFUSE
  Check(false, "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
