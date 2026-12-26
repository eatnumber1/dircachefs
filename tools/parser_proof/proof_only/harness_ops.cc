// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// crux-llvm harness for one opcode (OPCODE): the decoder accepts exactly the
// messages the header lets through and the table's row places (by
// decoder_reference, shape from row_shapes.h), and decodes each part to what
// the message holds there (expectations.h, one line a field). VACUITY_ACCEPT /
// VACUITY_REFUSE add a failed check on one side, which the tool must find: a
// proof with no message on a side is not one. VACUOUS assumes the impossible.
#include <linux/fuse.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include "fusewire/fuse_wire.h"
#include "tools/fuse_extract/decoder_reference.h"
#include "tools/parser_proof/crucible.h"
#include "tools/parser_proof/expectations.h"
#include "tools/parser_proof/harness_common.h"

namespace dcfs {
namespace {

constexpr uint32_t kOpcode = OPCODE;
constexpr std::span<const RowItem> kRow = Row(kOpcode);
static_assert(!kRow.empty() || kOpcode == FUSE_DESTROY ||
                  kOpcode == FUSE_READLINK || kOpcode == FUSE_STATFS,
              "an opcode with no row");

constexpr size_t kTail = 8;  // bytes a struct row may be followed by

// The most a part of a row takes: a struct as it is, a name of NAME_MAX_LEN
// bytes and its NUL, or a payload of that many items (bytes, or
// BATCH_FORGET's 16-byte forgets).
constexpr size_t Room(const RowItem &item) {
  switch (item.kind) {
    case RowItemKind::kStruct:
      return item.size;
    case RowItemKind::kString:
      return NAME_MAX_LEN + 1;
    case RowItemKind::kPayload:
    case RowItemKind::kExtension:
    case RowItemKind::kUnsaid:
      return NAME_MAX_LEN * item.size;
  }
  return 0;
}

// The longest message of the run: the header, the row's parts, and a tail that
// may be ignored.
constexpr size_t Capacity() {
  size_t total = kHeader + kTail;
  for (const RowItem &item : kRow) total += Room(item);
  return total;
}
constexpr size_t kMax = Capacity();

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::RowShape shape;
  shape.items.reserve(dcfs::kRow.size());
  for (const dcfs::RowItem &item : dcfs::kRow) shape.items.push_back(item);
  dcfs::Symbolic<dcfs::kMax> symbolic;
#ifdef VACUOUS
  dcfs::Assume(false);
#endif
  bool initialized = (dcfs::CrucibleInt8("state") & 1) != 0;
  for (size_t n = dcfs::FirstLength(0, dcfs::kMax); n <= dcfs::LastLength();
       ++n) {
    std::span<const char> message = symbolic.Message(n);
    dcfs::AssumeOpcode(message, dcfs::kOpcode);
    auto decoded = dcfs::Decode(message, dcfs::StateOf(initialized));
    std::optional<dcfs::RowLayout> layout;
    if (n >= dcfs::kHeader) {
      std::span<const char> args = message.subspan(dcfs::kHeader);
      layout =
          dcfs::PlaceInRow(shape, std::string_view(args.data(), args.size()));
    }
    bool expect = dcfs::ExpectedByHeader(message, dcfs::kOpcode, initialized) &&
                  layout.has_value();
    dcfs::Check(decoded.ok() == expect, "verdict");
#ifdef VACUITY_ACCEPT
    if (decoded.ok()) dcfs::Check(false, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
    if (!decoded.ok()) dcfs::Check(false, "vacuity-refuse");
#endif
    if (decoded.ok() && layout.has_value()) {
      dcfs::CheckHeader(decoded->header, message);
      dcfs::CheckFields<dcfs::kOpcode>(dcfs::Disproof{}, decoded->body,
                                       message.subspan(dcfs::kHeader), *layout);
    }
  }
  return 0;
}
