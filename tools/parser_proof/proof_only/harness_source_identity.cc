// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The identity of a source, as the cache's database stores it
// (dcfs/device_id.cc: SourceIdentity::Parse and Serialize, as they are), for
// crux-llvm.
//
// Proved:
// - of any bytes, of each length from none to two more than an identity has,
//   Parse takes exactly one byte that says NFS, and 25 of which the first says
//   that a UUID follows; it refuses all others as an invalid argument;
// - what it takes is what the bytes say: the kind, the UUID, and the
//   subvolume's number, its lowest byte first;
// - Serialize writes the same bytes again, so no two texts are one identity;
// - of any identity with a UUID, and of the NFS identity without a UUID or a
//   subvolume (dcfs makes no other), Parse gives back what Serialize wrote;
// - Parse itself reads nothing outside the text.
//
// Not covered: longer texts (only the length decides), what the refusal says,
// with what absl::BytesToHexString reads for it (hex_text_stub.cc stands in for
// it), and ToString.

#include <cstddef>
#include <cstdint>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/proof/crucible.h"
#include "dcfs/device_id.h"
#include "tools/parser_proof/text_harness.h"

namespace dcfs {
namespace {

using Kind = SourceIdentity::Kind;

constexpr size_t kUuidAt = 1;
constexpr size_t kUuidSize = 16;
constexpr size_t kSubvolumeAt = kUuidAt + kUuidSize;
constexpr size_t kIdentitySize = kSubvolumeAt + sizeof(uint64_t);

// Whether `id` is what `text`, a UUID's identity, says.
bool Says(std::string_view text, const SourceIdentity &id) {
  constexpr size_t kByteBits = 8;
  bool same = id.kind == Kind::kFsUuid;
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < kUuidSize; ++i) {
    same &= id.uuid.at(i) == static_cast<uint8_t>(text[kUuidAt + i]);
  }
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < sizeof(uint64_t); ++i) {
    same &= static_cast<uint8_t>(id.subvol_id >> (i * kByteBits)) ==
            static_cast<uint8_t>(text[kSubvolumeAt + i]);
  }
  return same;
}

// What any bytes are taken for.
void ProveVerdict(std::string_view text) {
  bool nfs = text.size() == 1 && text[0] == static_cast<char>(Kind::kNfs);
  bool uuid = text.size() == kIdentitySize &&
              text[0] == static_cast<char>(Kind::kFsUuid);

  absl::StatusOr<SourceIdentity> id = SourceIdentity::Parse(text);

  CheckText(id.ok() == (nfs || uuid), "identity-verdict");
#ifdef VACUITY_ACCEPT
  CheckText(!id.ok(), "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  CheckText(id.ok(), "vacuity-refuse");
#endif
  if (!id.ok()) {
    CheckText(absl::IsInvalidArgument(id.status()), "identity-code");
  }
}

// What an identity's bytes say. The first is set, not assumed: crux would
// follow Serialize for a kind that is none, too.
template <Kind kKind, size_t kLength>
void ProveParts() {
  AnyText<kLength> bytes;
  bytes.bytes.front() = static_cast<char>(kKind);
  std::string_view text = bytes.view();
  absl::StatusOr<SourceIdentity> id = SourceIdentity::Parse(text);
  CheckText(id.ok(), "identity-taken");
  if (id.ok()) {
    if constexpr (kKind == Kind::kNfs) {
      CheckText(id->kind == Kind::kNfs, "identity-kind");
    } else {
      CheckText(Says(text, *id), "identity-parts");
    }
    CheckText(SameText(id->Serialize(), text), "identity-written-again");
  }
}

void ProveRoundTrip(Kind kind) {
  SourceIdentity id{.kind = kind};
  if (kind == Kind::kFsUuid) {
    CrucibleHavocMemory(id.uuid.data(), id.uuid.size());
    CrucibleHavocMemory(&id.subvol_id, sizeof(id.subvol_id));
  }
  absl::StatusOr<SourceIdentity> back = SourceIdentity::Parse(id.Serialize());
  CheckText(back.ok() && *back == id, "identity-round-trip");
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::ForEachLength<0, dcfs::kIdentitySize + 2>(
      [](std::string_view text) { dcfs::ProveVerdict(text); });
  dcfs::ProveParts<dcfs::Kind::kNfs, 1>();
  dcfs::ProveParts<dcfs::Kind::kFsUuid, dcfs::kIdentitySize>();
  dcfs::ProveRoundTrip(dcfs::Kind::kFsUuid);
  dcfs::ProveRoundTrip(dcfs::Kind::kNfs);
  return 0;
}
