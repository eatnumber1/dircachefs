// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The layout of the FUSE protocol header that dcfs depends on, as data
// (fuse_layout_facts.inc), one table per header: the vendored one dcfs
// compiles against and each built kernel's. fuse_layout_test compares them.
#ifndef FUSEWIRE_FUSE_LAYOUT_FACTS_H_
#define FUSEWIRE_FUSE_LAYOUT_FACTS_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <type_traits>

namespace dcfs {

// One fact of a header. `name` is the struct ("fuse_read_in"), the field
// ("fuse_read_in.offset") or the constant ("FUSE_READ").
struct Fact {
  enum class Kind : uint8_t { kStruct, kField, kConstant };
  std::string_view name;
  Kind kind = Kind::kConstant;
  size_t offset = 0;       // of a field
  size_t size = 0;         // of a struct or a field
  bool is_signed = false;  // of a field
  uint64_t value = 0;      // of a constant
  // A struct that may be larger in a kernel than in dcfs (see
  // fuse_layout_facts.inc).
  bool kernel_may_be_larger = false;
  // The protocol minor the entry appeared in: a header of an earlier minor
  // need not have it. 0 for what every built kernel has.
  uint32_t since_minor = 0;
};

constexpr Fact StructFact(std::string_view name, size_t size,
                          bool kernel_may_be_larger, uint32_t since_minor = 0) {
  return {.name = name,
          .kind = Fact::Kind::kStruct,
          .size = size,
          .kernel_may_be_larger = kernel_may_be_larger,
          .since_minor = since_minor};
}

// A field of type `Field` in `Struct`, at `offset` (offsetof, which needs the
// name as a token); its width and signedness are its type's.
template <typename Struct, typename Field>
constexpr Fact FieldFact(std::string_view name, size_t offset, Field Struct::*,
                         uint32_t since_minor = 0) {
  return {.name = name,
          .kind = Fact::Kind::kField,
          .offset = offset,
          .size = sizeof(Field),
          .is_signed = std::is_signed_v<Field>,
          .since_minor = since_minor};
}

// A member with no size of its own (a flexible array): only its place.
constexpr Fact OffsetFact(std::string_view name, size_t offset) {
  return {.name = name, .kind = Fact::Kind::kField, .offset = offset};
}

template <typename Value>
constexpr Fact ConstantFact(std::string_view name, Value value,
                            uint32_t since_minor = 0) {
  return {.name = name,
          .kind = Fact::Kind::kConstant,
          .value = static_cast<uint64_t>(value),
          .since_minor = since_minor};
}

// The tables, one pair of functions per header, each defined in its own
// translation unit (fuse_layout_facts_*.cc): the first of a pair is what
// every built kernel has, the second what a header of protocol 7.45 or later
// adds (empty for the others).
std::span<const Fact> VendoredFacts();
std::span<const Fact> VendoredLateFacts();
std::span<const Fact> Kernel6_12Facts();
std::span<const Fact> Kernel6_12LateFacts();
std::span<const Fact> Kernel6_18Facts();
std::span<const Fact> Kernel6_18LateFacts();
std::span<const Fact> KernelLatestFacts();
std::span<const Fact> KernelLatestLateFacts();

}  // namespace dcfs

#endif  // FUSEWIRE_FUSE_LAYOUT_FACTS_H_
