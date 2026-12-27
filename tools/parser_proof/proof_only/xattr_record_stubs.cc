// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The cache's side of the reads of xattrs that it records (dcfs/
// metadata_cache.h), for harness_xattr_refresh.cc and the ones beside it: the
// guard of a fill, which is what the harnesses rest on, and the records, kept
// in the ghost (xattr_record_ghost.h). A fill whose object another mutation
// changed since its snapshot records nothing (CanFill).
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/xattr_change_ghost.h"
#include "tools/parser_proof/xattr_ghost.h"
#include "tools/parser_proof/xattr_record_ghost.h"

namespace dcfs {

XattrRecord g_xattr_record;

namespace {

// FillGuards::seq, which the one mutation there can be moves.
uint64_t Seq() { return g_xattr.changed ? 2 : 1; }

// (With its code inline, as ErrnoToStatus gives none.)
constexpr absl::StatusCode kCannotRecord = absl::StatusCode::kInternal;
absl::Status CannotRecord() { return {kCannotRecord, ""}; }

// (KnownName copies any bytes.)
StoredXattr Present(std::string_view name, std::string_view value) {
  return {.name = KnownName(name), .value = KnownName(value)};
}
StoredXattr Absent(std::string_view name) {
  return {.name = KnownName(name), .value = {}, .gone = 1};
}

// What becomes of a fill, and if it records, that it did.
Recording Fills(FillSnapshot snapshot, InodeId id) {
  Check(id == kXattrInode, "record-of-another");
  ++g_xattr_record.asked;
  AnotherMayChangeIt();
  if (g_xattr_record.fill != Recording::kMade) return g_xattr_record.fill;
  if (snapshot.seq != Seq()) return Recording::kRefused;
  g_xattr_record.made = true;
  return Recording::kMade;
}

// A record of phase 3, in its transaction.
absl::Status Records(InodeId id, const StoredXattr &stored) {
  Check(id == kXattrInode, "record-of-another");
  ++g_xattr_record.asked;
  if (g_xattr_record.fill == Recording::kFailed) return CannotRecord();
  g_xattr_record.made = true;
  g_xattr_record.recorded[0] = stored;
  g_xattr_record.count = 1;
  return absl::OkStatus();
}

}  // namespace

FillSnapshot BeginFill(const Context &) {
  AnotherMayChangeIt();
  return {.seq = Seq()};
}

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`.

// An absl::StatusOr<bool> as it lies in memory, with a value also beside an
// error: dcfs's code loads it before it looks, which crux refuses of a byte
// that nobody wrote. (No copy and no move: the caller gives the place.)
struct RawBoolOr {
  explicit RawBoolOr(Recording fill)
      : status(fill == Recording::kFailed
                   ? (static_cast<uintptr_t>(kCannotRecord) << 2) + 1
                   : 1),
        value(fill == Recording::kMade ? 1 : 0) {}
  RawBoolOr(const RawBoolOr &) = delete;
  RawBoolOr &operator=(const RawBoolOr &) = delete;
  RawBoolOr(RawBoolOr &&) = delete;
  RawBoolOr &operator=(RawBoolOr &&) = delete;
  ~RawBoolOr() = default;
  uintptr_t status;
  uint64_t value;
};

RawBoolOr
FillOne(Context &, FillSnapshot snapshot, InodeId id, std::string_view name, std::optional<std::string_view> value) __asm__(
    "_ZN4dcfs9FillXattrERNS_7ContextENS_12FillSnapshotElNSt3__117basic_string_"
    "viewIcNS3_11char_traitsIcEEEENS3_8optionalIS7_EE");
// Mutation::Owns, of one that is never looked into.
bool Owns(const void *absl_nonnull,
          InodeId id) __asm__("_ZNK4dcfs8Mutation4OwnsEl");
bool Owns(const void *absl_nonnull, InodeId id) {
  Check(id == kXattrInode, "owner-of-another");
  return g_xattr_record.owns;
}

RawBoolOr FillOne(Context &, FillSnapshot snapshot, InodeId id,
                  std::string_view name,
                  std::optional<std::string_view> value) {
  Recording fill = Fills(snapshot, id);
  if (fill == Recording::kMade) {
    // (Not copied: an empty one holds bytes that nobody wrote.)
    g_xattr_record.recorded[0] =
        value.has_value() ? Present(name, *value) : Absent(name);
    g_xattr_record.count = 1;
  }
  return RawBoolOr(fill);
}

RawBoolOr
FillAll(Context &, FillSnapshot snapshot, InodeId id, std::span<const std::pair<std::string, std::string>> xattrs) __asm__(
    "_ZN4dcfs10FillXattrsERNS_7ContextENS_12FillSnapshotElNSt3__14spanIKNS3_"
    "4pairINS3_12basic_stringIcNS3_11char_traitsIcEENS3_9allocatorIcEEEESB_"
    "EELm18446744073709551615EEE");
RawBoolOr FillAll(Context &, FillSnapshot snapshot, InodeId id,
                  std::span<const std::pair<std::string, std::string>> xattrs) {
  Recording fill = Fills(snapshot, id);
  if (fill == Recording::kMade) {
    Check(xattrs.size() <= kMostXattrs, "more-than-it-has");
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
    for (size_t i = 0; i < xattrs.size() && i < kMostXattrs; ++i) {
      g_xattr_record.recorded[i] = Present(xattrs[i].first, xattrs[i].second);
    }
    g_xattr_record.count = xattrs.size();
  }
  return RawBoolOr(fill);
}

// NOLINTEND(misc-use-internal-linkage)

absl::Status CachedSetXattr(Context &, InodeId id, std::string_view name,
                            std::string_view value) {
  return Records(id, Present(name, value));
}

absl::Status CachedRemoveXattr(Context &, InodeId id, std::string_view name) {
  return Records(id, Absent(name));
}

bool MayRecordCapability(const Context &, InodeId id, bool present,
                         CapabilityRecord record) {
  Check(id == kXattrInode, "capability-of-another");
  Check(record == CapabilityRecord::kPhase3, "capability-of-a-fill");
  Check(present == (g_xattr.xattrs[0].gone == 0), "capability-present");
  return g_xattr_record.may_record_capability;
}

absl::StatusOr<bool> XattrsRecordedWhole(Context &, InodeId id) {
  Check(id == kXattrInode, "whole-of-another");
  if (g_xattr_record.whole_fails) return CannotRecord();
  return g_xattr_record.whole;
}

void AnswerUnrecorded(Context &, InodeId, std::string_view,
                      const absl::Status &recorded) {
  g_xattr_record.told = !recorded.ok();
}

void WarnUncached(Context &, InodeId, const absl::Status &, std::string_view) {}

}  // namespace dcfs
