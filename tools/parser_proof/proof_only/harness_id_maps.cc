// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Whether an id is mapped, and whether an overlayfs is mounted with an id map
// (bedrock/proc_status.cc: IdMapMaps and ListsIdmappedOverlay, as they are),
// for crux-llvm.
//
// Proved of IdMapMaps, for any id:
// - for a map of none to two lines of three numbers, with the spaces that the
//   kernel pads them with (uid_m_show, kernel/user_namespace.c), the answer is
//   whether the id is in [outside, outside + count) of a line, also where that
//   ends at 2^32 or above it;
// - a line of another number of columns, up to four, one with a byte that is no
//   digit, or with a number above 2^32 - 1, is refused, unless a line before it
//   maps the id.
// Proved of ListsIdmappedOverlay, with OVERLAY:
// - a mount of any type of 6 to 8 bytes, with an option of 7 to 9 bytes, alone,
//   or after or before one of two bytes, is one exactly if the type is
//   "overlay" and the option is "idmapped";
// - so is any of two lines, and a line that is not one of mountinfo is refused,
//   unless one before it is such a mount.
// Of both, that nothing outside the text is read.
//
// Not covered: a sign in a number, white space in a map but ' ' and '\n', more
// lines, and more options. How a line of mountinfo is taken apart is
// harness_mountinfo_line.cc's to prove.

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "absl/status/statusor.h"
#include "bedrock/proc_status.h"
#include "tools/parser_proof/text_harness.h"
#include "tools/parser_proof/written_text.h"
#ifndef OVERLAY
#include "bedrock/proof/crucible.h"
#endif

namespace dcfs {
namespace {

// What the lines so far say: the first one that is not understood or that says
// yes has the last word.
struct Expected {
  bool refused = false;
  bool yes = false;

  void Line(bool understood, bool line_yes) {
    if (refused || yes) return;
    refused = !understood;
    yes = understood && line_yes;
  }
};

void Check(const absl::StatusOr<bool> &got, const Expected &want) {
  CheckText(got.ok() == !want.refused, "verdict");
  if (got.ok()) CheckText(*got == want.yes, "answer");
#ifdef VACUITY_ACCEPT
  if (got.ok()) CheckText(!*got, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  CheckText(got.ok(), "vacuity-refuse");
#endif
}

#ifndef OVERLAY

constexpr size_t kColumns = 3;

struct MapLine {
  size_t columns = kColumns;
  size_t digits = 1;
  // What stands before the digits of the outside column.
  std::string_view outside = {};
  bool wrong = false;  // Whether the last column has a byte that is no digit.
};

struct Map {
  uint32_t id = 0;
  WrittenText text;
  Expected want;

  Map() { CrucibleHavocMemory(&id, sizeof(id)); }

  void Add(const MapLine &line) {
    std::array<uint64_t, kColumns + 1> columns = {};
    bool understood = line.columns == kColumns && !line.wrong;
    for (size_t i = 0; i < line.columns; ++i) {
      text.Add("  ");
      columns[i] = i == 1 ? text.AddNumberAfter(line.outside, line.digits)
                          : text.AddNumber(line.digits);
      understood = understood && columns[i] <= UINT32_MAX;
    }
    if (line.wrong) text.AddNoDigit();
    text.Add('\n');
    want.Line(understood, id >= columns[1] && id - columns[1] < columns[2]);
  }

  void Prove() const { Check(IdMapMaps(ExactText(text).view(), id), want); }
};

void ProveOne(const MapLine &line) {
  Map map;
  map.Add(line);
  map.Prove();
}

void ProveTwo(const MapLine &first, const MapLine &second) {
  Map map;
  map.Add(first);
  map.Add(second);
  map.Prove();
}

void ProveAll() {
  Map().Prove();
  for (size_t columns = 1; columns <= kColumns + 1; ++columns) {
    ProveOne({.columns = columns});
  }
  ProveOne({.digits = 2});
  // From 5 below 2^32 - 1 to 4 above it.
  ProveOne({.outside = "429496729"});
  ProveOne({.wrong = true});
  ProveTwo({}, {});
  ProveTwo({}, {.wrong = true});
  ProveTwo({.columns = 2}, {});
}

#else

constexpr std::string_view kType = "overlay";
constexpr std::string_view kOption = "idmapped";

// How the options of a mount are written around the one of `option` bytes.
struct Mount {
  size_t type = kType.size();
  size_t option = kOption.size();
  std::string_view before = {};
  std::string_view after = {};
};

struct Mountinfo {
  WrittenText text;
  Expected want;

  // Adds any `size` bytes; whether they are `wanted`.
  bool AddAny(size_t size, std::string_view wanted) {
    size_t from = text.view().size();
    text.AddWord(size, ',');
    return SameText(text.view().substr(from), wanted);
  }

  void Add(const Mount &mount) {
    text.Add("1 2 0:3 / / ");
    text.Add(mount.before);
    bool idmapped = AddAny(mount.option, kOption);
    text.Add(mount.after);
    text.Add(" - ");
    bool overlay = AddAny(mount.type, kType);
    text.Add(" s o\n");
    want.Line(/*understood=*/true, idmapped && overlay);
  }

  void AddMalformed() {
    text.Add("1 2 0:3 / / rw\n");
    want.Line(/*understood=*/false, false);
  }

  void Prove() const {
    Check(ListsIdmappedOverlay(ExactText(text).view()), want);
  }
};

void ProveOne(const Mount &mount) {
  Mountinfo mountinfo;
  mountinfo.Add(mount);
  mountinfo.Prove();
}

void ProveAll() {
  Mountinfo().Prove();
  for (size_t size : {kType.size() - 1, kType.size(), kType.size() + 1}) {
    ProveOne({.type = size});
  }
  for (size_t size : {kOption.size() - 1, kOption.size() + 1}) {
    ProveOne({.option = size});
  }
  ProveOne({.before = "rw,"});
  ProveOne({.after = ",rw"});
  Mountinfo two;
  two.Add({});
  two.Add({});
  two.Prove();
  Mountinfo malformed_last;
  malformed_last.Add({});
  malformed_last.AddMalformed();
  malformed_last.Prove();
  Mountinfo malformed_first;
  malformed_first.AddMalformed();
  malformed_first.Add({});
  malformed_first.Prove();
}

#endif  // OVERLAY

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::ProveAll();
  return 0;
}
