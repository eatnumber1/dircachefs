// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bedrock/proof/guid_list.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"

namespace bedrock {
namespace {

constexpr size_t kBitsPerByte = 8;

// The definition of the list's abbreviation, the one place that holds the
// record's code (LLVM 23, BitcodeWriter.cpp, writeGUIDList: a literal 20, an
// array, of 32-bit numbers), as the bitstream format writes it, each field's
// lowest bit first (https://llvm.org/docs/BitCodeFormat.html,
// "DEFINE_ABBREV"). The writer always makes the module block's codes 3 bits
// wide.
constexpr std::string_view kBeforeCode =
    "010"    // DEFINE_ABBREV, 3 bits
    "11000"  // three operands, vbr5
    "1";     // the first is a literal, a vbr8:
constexpr std::string_view kGuidListCode = "00101000";  // 20
constexpr std::string_view kHashCode = "10001000";      // 17
constexpr std::string_view kAfterCode =
    "0"       // the second is not a literal, but
    "110"     // an array (3), whose elements are
    "0"       // no literal, but
    "100"     // fixed (1), of a width, a vbr5, of
    "00001"   // 32: its low four bits, and more follows,
    "01000";  // its next four

bool BitAt(std::string_view bytes, size_t bit) {
  auto byte = static_cast<uint8_t>(bytes[bit / kBitsPerByte]);
  return ((byte >> (bit % kBitsPerByte)) & 1U) != 0;
}

bool HoldsAt(std::string_view bytes, size_t bit, std::string_view pattern) {
  for (size_t i = 0; i < pattern.size(); ++i) {
    if (BitAt(bytes, bit + i) != (pattern[i] == '1')) return false;
  }
  return true;
}

void WriteAt(std::string &bytes, size_t bit, std::string_view pattern) {
  for (size_t i = 0; i < pattern.size(); ++i) {
    if (BitAt(bytes, bit + i) == (pattern[i] == '1')) continue;
    char &byte = bytes[(bit + i) / kBitsPerByte];
    byte = static_cast<char>(static_cast<uint8_t>(byte) ^
                             (1U << ((bit + i) % kBitsPerByte)));
  }
}

}  // namespace

absl::StatusOr<std::string> HideGuidList(std::string bitcode) {
  std::string definition = absl::StrCat(kBeforeCode, kGuidListCode, kAfterCode);
  size_t bits = bitcode.size() * kBitsPerByte;
  for (size_t bit = 0; bit + definition.size() <= bits; ++bit) {
    if (!HoldsAt(bitcode, bit, definition)) continue;
    WriteAt(bitcode, bit + kBeforeCode.size(), kHashCode);
    return bitcode;
  }
  return FailedPreconditionErrorBuilder()
         << "no GUID list: not a module that LLVM 23 wrote";
}

}  // namespace bedrock
