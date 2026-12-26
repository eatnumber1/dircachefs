// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The list of xattr names that a client gets from the cache's own rows
// (dcfs/backing.cc: XattrListBytes, as it is), for crux-llvm.
//
// Proved, for up to three names of one or two bytes, any bytes but NUL in them:
// the list is those names, each once and with its NUL, sorted as unsigned
// bytes. With harness_xattr_whole.cc: a list that is split and joined again is
// the same list, sorted.
//
// Not covered: more names or longer ones; std::sort itself, whose place a plain
// sort by the same `<` takes (exact_memory_stubs.cc).
// (VACUITY_REFUSE is the list of no names: there is no error.)

#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "dcfs/backing.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/xattr_ghost.h"

namespace dcfs {
namespace {

constexpr size_t kMostNames = 3;
using Lengths = std::array<size_t, kMostNames>;
using Order = std::array<size_t, kMostNames>;

// Whether `one` comes before `other`, or is the same, as unsigned bytes.
bool InOrder(const ShortBytes &one, const ShortBytes &other) {
  for (size_t i = 0; i < one.length; ++i) {
    if (i == other.length) return false;
    auto left = static_cast<unsigned char>(one.bytes[i]);
    auto right = static_cast<unsigned char>(other.bytes[i]);
    if (left != right) return left < right;
  }
  return true;
}

// Whether `list` is these names in this order.
bool IsTheList(std::string_view list,
               const std::array<ShortBytes, kMostNames> &names,
               const Order &order, size_t count) {
  size_t at = 0;
  bool same = true;
  for (size_t i = 0; i < count; ++i) {
    const ShortBytes &name = names[order[i]];
    for (size_t j = 0; j < name.length; ++j) {
      same &= list[at++] == name.bytes[j];
    }
    same &= list[at++] == '\0';
  }
  return same;
}

void ProveJoin(const Lengths &lengths) {
  std::array<ShortBytes, kMostNames> names;
  std::vector<std::string> strings;
  // Room for one more: crux compares no address at the end of an allocation.
  strings.reserve(lengths.size() + 1);
  size_t length = 0;
  size_t count = 0;
  for (size_t i = 0; i < lengths.size() && lengths[i] != 0; ++i) {
    names[i] = AnyName(lengths[i]);
    length += lengths[i] + 1;
    strings.emplace_back(names[i].view());
    ++count;
  }

  std::string list = XattrListBytes(std::move(strings));

  Check(list.size() == length, "list-length");
  bool found = false;
  constexpr auto kOrders = std::to_array<Order>(
      {{0, 1, 2}, {0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0}});
  for (const Order &order : kOrders) {
    bool first_ones = true;
    for (size_t i = 0; i < count; ++i) first_ones &= order[i] < count;
    if (!first_ones) continue;
    bool sorted = true;
    for (size_t i = 1; i < count; ++i) {
      sorted &= InOrder(names[order[i - 1]], names[order[i]]);
    }
    found |= sorted && IsTheList(list, names, order, count);
  }
  Check(found, "list-sorted");
#ifdef VACUITY_ACCEPT
  if (count == kMostNames) Check(false, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  if (count == 0) Check(false, "vacuity-refuse");
#endif
}

void ProveJoins() {
  ProveJoin({0, 0, 0});
  for (size_t first = 1; first <= 2; ++first) {
    ProveJoin({first, 0, 0});
    for (size_t second = 1; second <= 2; ++second) {
      ProveJoin({first, second, 0});
      for (size_t third = 1; third <= 2; ++third) {
        ProveJoin({first, second, third});
      }
    }
  }
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::ProveJoins();
  return 0;
}
