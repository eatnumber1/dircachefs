// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A line of /proc/PID/mountinfo, taken apart (bedrock/mountinfo.cc:
// ParseMountinfoLine, as it is), for crux-llvm.
//
// Proved, for any bytes but ' ' in the fields, which one ' ' parts:
// - a line of one to kMostFields fields of one byte is refused exactly if it
//   has no "-" after its first six fields, or fewer than three fields after the
//   first such one;
// - of any other each answer is its field, in its place in the line: the first,
//   third, fifth and sixth, and the three after that "-". So a "-" among the
//   first six, or after the separator (a source may be so named), is a field
//   like others, and so is each optional field;
// - the same of the shortest line that is not refused, and of one with an
//   optional field, when any one field but the separator is empty or has two
//   bytes. A source is empty for a mount that was made with "" as its source;
// - nothing outside the line is read.
//
// A line of the kernel has these fields and up to three optional ones, shared:,
// master: and propagate_from:, or unbindable, so its number of fields is among
// those proved. It escapes a ' ' in a mount point (seq_path_root) and in the
// name that a mount was given as its source (mangle; all in show_mountinfo,
// fs/proc_namespace.c, Linux v6.12, v6.18 and v7.3.9).
//
// Not covered: two or more fields that are not of one byte in one line, and any
// such field in a line that is refused, the empty line among them; longer
// fields (only the spaces between them count, and whether one is "-"); more
// fields; and how a text is cut into lines.

#include <array>
#include <cstddef>
#include <optional>
#include <string_view>
#include <utility>

#include "bedrock/mountinfo.h"
#include "tools/parser_proof/text_harness.h"

namespace dcfs {
namespace {

constexpr size_t kFixed = 6;  // the fields before the optional ones
constexpr size_t kAfter = 3;  // after the separator: type, source and options
constexpr size_t kLeastFields = kFixed + 1 + kAfter;
constexpr size_t kMostFields = kLeastFields + 3;  // with the optional ones

// Where a field stands in the line.
struct Place {
  size_t at;
  size_t size;
};

template <size_t kFields>
using Lengths = std::array<size_t, kFields>;

template <size_t kFields>
constexpr std::array<Place, kFields> PlacesOf(const Lengths<kFields> &lengths) {
  std::array<Place, kFields> places = {};
  size_t at = 0;
  for (size_t i = 0; i < kFields; ++i) {
    places[i] = {.at = at, .size = lengths[i]};
    at += lengths[i] + 1;
  }
  return places;
}

// Checks that `field` is the bytes of `line` at `place`, and no copy of them.
void CheckField(std::string_view field, std::string_view line, Place place,
                std::string_view what) {
  CheckText(field.size() == place.size &&
                field.data() == line.substr(place.at).data(),
            what);
}

// Lines of fields of kLengths, of which the first "-" after the fixed ones is
// the field `dash`, or none if that is their number.
template <size_t kFields, Lengths<kFields> kLengths>
void ProveLine(size_t dash) {
  constexpr std::array<Place, kFields> kPlaces = PlacesOf(kLengths);
  AnyText<kPlaces.back().at + kPlaces.back().size> text;
  for (size_t i = 0; i < kFields; ++i) {
    Place place = kPlaces[i];
    for (size_t j = 0; j < place.size; ++j) {
      AssumeText(text.bytes[place.at + j] != ' ');
    }
    if (i + 1 < kFields) AssumeText(text.bytes[place.at + place.size] == ' ');
    if (i >= kFixed && i <= dash && place.size == 1) {
      AssumeText((text.bytes[place.at] == '-') == (i == dash));
    }
  }
  std::string_view line = text.view();

  std::optional<MountinfoLine> mount = ParseMountinfoLine(line);

  bool whole = dash + kAfter < kFields;
  CheckText(mount.has_value() == whole, "mountinfo-verdict");
#ifdef VACUITY_ACCEPT
  CheckText(!mount.has_value(), "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  CheckText(mount.has_value(), "vacuity-refuse");
#endif
  if (!mount.has_value() || !whole) return;
  constexpr size_t kDevice = 2;
  constexpr size_t kMountPoint = 4;
  CheckField(mount->mount_id, line, kPlaces[0], "mountinfo-id");
  CheckField(mount->device, line, kPlaces[kDevice], "mountinfo-device");
  CheckField(mount->mount_point, line, kPlaces[kMountPoint],
             "mountinfo-mount-point");
  CheckField(mount->mount_options, line, kPlaces[kFixed - 1],
             "mountinfo-mount-options");
  CheckField(mount->type, line, kPlaces[dash + 1], "mountinfo-type");
  CheckField(mount->source, line, kPlaces[dash + 2], "mountinfo-source");
  CheckField(mount->superblock_options, line, kPlaces[dash + kAfter],
             "mountinfo-superblock-options");
}

// `kFields` fields of one byte, but of `length` that of number `other`.
template <size_t kFields>
constexpr Lengths<kFields> OneByteBut(size_t other, size_t length) {
  Lengths<kFields> lengths = {};
  for (size_t i = 0; i < kFields; ++i) lengths[i] = i == other ? length : 1;
  return lengths;
}

template <size_t kFields>
void ProveOneByteFields() {
  constexpr Lengths<kFields> kLengths = OneByteBut<kFields>(kFields, 0);
  for (size_t dash = kFixed; dash < kFields; ++dash) {
    ProveLine<kFields, kLengths>(dash);
  }
  ProveLine<kFields, kLengths>(kFields);
}

// The line whose separator is the field kDash, with each other field in turn
// empty and of two bytes.
template <size_t kDash>
void ProveOtherLengths() {
  constexpr size_t kFields = kDash + 1 + kAfter;
  auto prove = []<size_t kOther>() {
    if constexpr (kOther != kDash) {
      ProveLine<kFields, OneByteBut<kFields>(kOther, 0)>(kDash);
      ProveLine<kFields, OneByteBut<kFields>(kOther, 2)>(kDash);
    }
  };
  [&]<size_t... kOther>(std::index_sequence<kOther...>) {
    (prove.template operator()<kOther>(), ...);
  }(std::make_index_sequence<kFields>());
}

}  // namespace
}  // namespace dcfs

int main() {
  [&]<size_t... kMore>(std::index_sequence<kMore...>) {
    (dcfs::ProveOneByteFields<kMore + 1>(), ...);
  }(std::make_index_sequence<dcfs::kMostFields>());
  dcfs::ProveOtherLengths<dcfs::kFixed>();
  dcfs::ProveOtherLengths<dcfs::kFixed + 1>();
  return 0;
}
