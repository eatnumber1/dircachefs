// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the harnesses of dcfs/nfs4_acl.cc (acl_proofs.bzl) share.
#ifndef TOOLS_PARSER_PROOF_ACL_COMMON_H_
#define TOOLS_PARSER_PROOF_ACL_COMMON_H_

#include <cstddef>
#include <cstdint>
#include <source_location>
#include <span>
#include <string_view>

#include "bedrock/proof/crucible.h"

namespace dcfs {

inline void Assume(bool condition, std::source_location where =
                                       std::source_location::current()) {
  CrucibleAssume(static_cast<uint8_t>(condition), where.file_name(),
                 static_cast<int>(where.line()));
}

// `what` is a literal, which is a C string: crux names it when it disproves the
// condition, and a planted mistake expects it.
inline void Check(bool condition, std::string_view what) {
  CrucibleAssert(static_cast<uint8_t>(condition), what.data(), 0);
}

inline bool Either(std::string_view name) {
  return (CrucibleInt8(name.data()) & 1) != 0;
}

inline uint32_t Any32(std::string_view name) {
  return static_cast<uint32_t>(CrucibleInt64(name.data()));
}

// Of the XDR of a list: a word, and the four before an entry's name.
constexpr size_t kWord = 4;
constexpr size_t kEntryHead = 4 * kWord;
constexpr size_t kTypeAt = 0;
constexpr size_t kFlagsAt = kWord;
constexpr size_t kRightsAt = 2 * kWord;
constexpr size_t kLengthAt = 3 * kWord;

constexpr size_t Padded(size_t length) {
  return (length + kWord - 1) / kWord * kWord;
}

// (No loop here is made wide: that would first compare pointers into different
// objects, which crux refuses.)
inline void PutWord(std::span<char> bytes, size_t at, uint32_t word) {
  constexpr unsigned kByte = 8;
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < kWord; ++i) {
    bytes[at + i] = static_cast<char>(word >> (kByte * (kWord - 1 - i)));
  }
}

inline void PutText(std::span<char> bytes, size_t at, std::string_view text) {
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < text.size(); ++i) bytes[at + i] = text[i];
}

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_ACL_COMMON_H_
