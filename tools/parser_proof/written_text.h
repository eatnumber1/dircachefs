// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A text that a harness writes piece by piece, for the readers of numbers: how
// long each piece is, crux knows; which digits a number has, it does not.
#ifndef TOOLS_PARSER_PROOF_WRITTEN_TEXT_H_
#define TOOLS_PARSER_PROOF_WRITTEN_TEXT_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "absl/container/fixed_array.h"
#include "bedrock/proof/crucible.h"
#include "tools/parser_proof/text_harness.h"

namespace dcfs {

inline constexpr uint32_t kDecimal = 10;
inline constexpr uint32_t kHex = 16;

inline char AnyByte() {
  char byte = 0;
  CrucibleHavocMemory(&byte, 1);
  return byte;
}

inline bool IsDecimalDigit(char c) { return c >= '0' && c <= '9'; }

inline bool IsHexDigit(char c) {
  return IsDecimalDigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

// White space, as absl::ascii_isspace has it.
inline bool IsWhite(char c) { return c == ' ' || (c >= '\t' && c <= '\r'); }

// The value of a digit of either base.
inline uint32_t DigitValue(char c) {
  if (c <= '9') return static_cast<uint32_t>(c - '0');
  if (c <= 'F') return static_cast<uint32_t>(c - 'A') + kDecimal;
  return static_cast<uint32_t>(c - 'a') + kDecimal;
}

class WrittenText {
 public:
  void Add(char byte) { bytes_[size_++] = byte; }
  void Add(std::string_view more) {
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
    for (char byte : more) Add(byte);
  }

  // Any `count` digits; the number that they are.
  uint64_t AddNumber(size_t count, uint32_t base = kDecimal) {
    uint64_t value = 0;
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
    for (size_t i = 0; i < count; ++i) {
      char digit = AnyByte();
      AssumeText(base == kHex ? IsHexDigit(digit) : IsDecimalDigit(digit));
      Add(digit);
      value = (value * base) + DigitValue(digit);
    }
    return value;
  }

  // The digits `first` and then any `count`; the number that they are.
  uint64_t AddNumberAfter(std::string_view first, size_t count,
                          uint32_t base = kDecimal) {
    uint64_t value = 0;
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
    for (char digit : first) {
      Add(digit);
      value = (value * base) + DigitValue(digit);
    }
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
    for (size_t i = 0; i < count; ++i) {
      value = (value * base) + AddNumber(1, base);
    }
    return value;
  }

  // Any byte that no number of `base` has in it: no digit, and none of those
  // that absl's readers of numbers take or pass over in some places, which are
  // white space, a sign and, in base 16 alone, the 'x' of "0x".
  void AddNoDigit(uint32_t base = kDecimal) {
    char byte = AnyByte();
    AssumeText(!IsWhite(byte) && byte != '+' && byte != '-');
    AssumeText(base == kHex ? !IsHexDigit(byte) && byte != 'x' && byte != 'X'
                            : !IsDecimalDigit(byte));
    Add(byte);
  }

  // Any `count` bytes but white space and `other`.
  void AddWord(size_t count, char other = ' ') {
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
    for (size_t i = 0; i < count; ++i) {
      char byte = AnyByte();
      AssumeText(!IsWhite(byte) && byte != other);
      Add(byte);
    }
  }

  std::string_view view() const { return {bytes_.data(), size_}; }

 private:
  static constexpr size_t kMost = 256;  // chosen: room for any of the proofs'
  std::array<char, kMost> bytes_ = {};
  size_t size_ = 0;
};

// The text in memory of its own size, all of it on the heap (the 0), so that a
// read outside it is an error of crux's. A text of no byte stands past the end
// of one, as that of a std::string stands somewhere too: a string_view without
// an address is another value to absl::StrSplit.
class ExactText {
 public:
  explicit ExactText(const WrittenText &text)
      : ahead_(text.view().empty() ? 1 : 0),
        bytes_(text.view().size() + ahead_) {
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
    for (size_t i = 0; i < text.view().size(); ++i) bytes_[i] = text.view()[i];
  }
  std::string_view view() const {
    return std::string_view(bytes_.data(), bytes_.size()).substr(ahead_);
  }

 private:
  size_t ahead_;
  absl::FixedArray<char, 0> bytes_;
};

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_WRITTEN_TEXT_H_
