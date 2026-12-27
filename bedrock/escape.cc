// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bedrock/escape.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace bedrock {

namespace {

constexpr std::string_view kHexDigits = "0123456789abcdef";

// kHexDigits has 2^4 values per digit, so one digit uses four bits.
constexpr int kNibbleBits = 4;

// First printable ASCII byte, SPACE: ascii(7), DESCRIPTION, 040 octal.
constexpr unsigned char kFirstPrintableAscii = 0x20;
// Last printable ASCII byte, '~': ascii(7), DESCRIPTION, 176 octal.
constexpr unsigned char kLastPrintableAscii = 0x7e;

// The value of a lowercase hex digit, or -1.
int HexValue(char c) {
  // In kHexDigits above, 'a' follows the ten decimal digits.
  constexpr int kHexLetterBase = 10;
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + kHexLetterBase;
  return -1;
}

}  // namespace

std::string EscapeBytes(std::string_view bytes) {
  std::string out;
  out.reserve(bytes.size());
  AppendEscapedBytes(bytes, out);
  return out;
}

void AppendEscapedBytes(std::string_view bytes, std::string &out) {
  // Select the low hex digit using the shared digit width.
  constexpr unsigned int kNibbleMask = (1U << kNibbleBits) - 1;
  for (char ch : bytes) {
    unsigned char c = static_cast<unsigned char>(ch);
    switch (c) {
      case '\\':
        out += "\\\\";
        break;
      case '"':
        out += "\\\"";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        if (c >= kFirstPrintableAscii && c <= kLastPrintableAscii) {
          out += ch;
        } else {
          out += "\\x";
          out += kHexDigits[c >> kNibbleBits];
          out += kHexDigits[c & kNibbleMask];
        }
    }
  }
}

std::optional<std::string> UnescapeBytes(std::string_view escaped) {
  std::string out;
  out.reserve(escaped.size());
  if (!AppendUnescapedBytes(escaped, out)) return std::nullopt;
  return out;
}

bool AppendUnescapedBytes(std::string_view escaped, std::string &out) {
  // AppendEscapedBytes emits \xHH: from 'x', one marker plus two hex digits.
  constexpr size_t kHexEscapeTailSize = 3;
  for (size_t i = 0; i < escaped.size(); ++i) {
    unsigned char c = static_cast<unsigned char>(escaped[i]);
    if (c != '\\') {
      // EscapeBytes never leaves these bytes bare.
      if (c < kFirstPrintableAscii || c > kLastPrintableAscii || c == '"') {
        return false;
      }
      out += escaped[i];
      continue;
    }
    if (++i == escaped.size()) return false;
    switch (escaped[i]) {
      case '\\':
        out += '\\';
        break;
      case '"':
        out += '"';
        break;
      case 'n':
        out += '\n';
        break;
      case 'r':
        out += '\r';
        break;
      case 't':
        out += '\t';
        break;
      case 'x': {
        if (escaped.size() - i < kHexEscapeTailSize) return false;
        int hi = HexValue(escaped[i + 1]);
        int lo = HexValue(escaped[i + 2]);
        if (hi < 0 || lo < 0) return false;
        out += static_cast<char>((hi << kNibbleBits) | lo);
        i += 2;
        break;
      }
      default:
        return false;
    }
  }
  return true;
}

}  // namespace bedrock
