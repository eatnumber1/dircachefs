// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The escaping of names for logs and messages (bedrock/escape.cc, as it is),
// for crux-llvm. Three proofs: of EscapeBytes, for every text of MOST_BYTES
// bytes or fewer; with LONG, of it for longer ones; and with UNESCAPE, of
// UnescapeBytes, for every text of LEAST_BYTES to MOST_BYTES bytes.
//
// Proved, for any bytes:
// - EscapeBytes: the answer is the form that bedrock/escape.h gives each byte,
//   one after another, and nothing else; UnescapeBytes of it is the text;
// - LONG: the same for a text of 23 bytes that are their own form and for one
//   of 7 with a form of four characters, whose answers outgrow the string's own
//   22 bytes;
// - UnescapeBytes: it takes exactly the texts that are such forms one after
//   another, with \xNN for any byte, and answers their bytes; EscapeBytes of
//   the answer is the text, but where a \xNN stands for a byte that has a
//   shorter form;
// - neither reads outside the text.
//
// Not covered: longer texts and other mixes of long ones (neither function
// keeps anything from one form to the next but its place and the answer so
// far); AppendEscapedBytes and AppendUnescapedBytes on a string that is not
// empty.

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

#include "bedrock/escape.h"
#include "tools/parser_proof/text_harness.h"

namespace dcfs {
namespace {

constexpr int kHex = 16;

bool IsPrintable(unsigned char byte) { return byte >= ' ' && byte <= '~'; }

// The letter after the backslash for the five bytes that have one, else 0.
char LetterOf(unsigned char byte) {
  if (byte == '\\' || byte == '"') return static_cast<char>(byte);
  if (byte == '\n') return 'n';
  if (byte == '\r') return 'r';
  if (byte == '\t') return 't';
  return 0;
}

char HexDigit(int value) {
  constexpr int kDecimal = 10;
  return static_cast<char>(value < kDecimal ? '0' + value
                                            : 'a' + value - kDecimal);
}

#ifndef UNESCAPE

// How many characters a form has: the byte itself; a backslash and a letter;
// \xNN.
constexpr size_t kBareForm = 1;
constexpr size_t kLetterForm = 2;
constexpr size_t kHexForm = 4;

// How many characters the form of `byte` has.
size_t FormSize(unsigned char byte) {
  if (LetterOf(byte) != 0) return kLetterForm;
  return IsPrintable(byte) ? kBareForm : kHexForm;
}

// Whether `form` is the form of `c`.
bool IsFormOf(std::string_view form, char c) {
  auto byte = static_cast<unsigned char>(c);
  auto is = [&](const auto &expected) {
    return SameText(form, {expected.data(), expected.size()});
  };
  if (form.size() == kBareForm) return is(std::to_array({c}));
  if (form.size() == kLetterForm) {
    return is(std::to_array({'\\', LetterOf(byte)}));
  }
  return is(
      std::to_array({'\\', 'x', HexDigit(byte / kHex), HexDigit(byte % kHex)}));
}

// A text whose bytes have forms of these sizes: which sizes is known to crux in
// each case, so that it knows the place of each form.
template <size_t kLength>
void ProveForms(const std::array<size_t, kLength> &sizes) {
  AnyText<kLength> text;
  size_t whole = 0;
  for (size_t i = 0; i < kLength; ++i) {
    AssumeText(FormSize(static_cast<unsigned char>(text.bytes[i])) == sizes[i]);
    whole += sizes[i];
  }

  std::string escaped = EscapeBytes(text.view());

  CheckText(escaped.size() == whole, "escape-length");
  if (escaped.size() != whole) return;
  size_t at = 0;
  for (size_t i = 0; i < kLength; ++i) {
    CheckText(
        IsFormOf(std::string_view(escaped).substr(at, sizes[i]), text.bytes[i]),
        "escape-form");
    at += sizes[i];
  }

  std::optional<std::string> back = UnescapeBytes(escaped);

  CheckText(back.has_value() && SameText(*back, text.view()), "round-trip");
#ifdef VACUITY_ACCEPT
  CheckText(whole != kLength, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  CheckText(whole == kLength, "vacuity-refuse");
#endif
}

#ifndef LONG

// Every text of `kLength` bytes: each byte has a form of one of three sizes.
template <size_t kLength, typename... Sizes>
void ProveEvery(Sizes... sizes) {
  if constexpr (sizeof...(sizes) == kLength) {
    ProveForms<kLength>({sizes...});
  } else {
    for (size_t size : {kBareForm, kLetterForm, kHexForm}) {
      ProveEvery<kLength>(sizes..., size);
    }
  }
}

// Every text of `kMost` bytes or fewer.
template <size_t kMost>
void ProveUpTo() {
  if constexpr (kMost != 0) ProveUpTo<kMost - 1>();
  ProveEvery<kMost>();
}

#else

// Texts for which the string outgrows its own 22 bytes: at once, and on the
// way.
void ProveLong() {
  constexpr size_t kPastOwn = 23;
  std::array<size_t, kPastOwn> bare;
  bare.fill(kBareForm);
  ProveForms(bare);
  constexpr size_t kPastOwnOnTheWay = 7;
  std::array<size_t, kPastOwnOnTheWay> hex;
  hex.fill(kHexForm);
  ProveForms(hex);
}

#endif

#else

// The reference: what a reader that sees one character at a time has made of a
// text.
struct Read {
  enum { kBare, kAfterBackslash, kAfterX, kAfterDigit } state = kBare;
  bool refused = false;
  std::array<unsigned char, MOST_BYTES> bytes = {};
  size_t count = 0;
  int digit = 0;
  // Whether a \xNN stood for a byte that has a shorter form.
  bool longer = false;
};

void Take(Read &read, unsigned char byte) { read.bytes[read.count++] = byte; }

int ValueOf(char c) {
  for (int value = 0; value < kHex; ++value) {
    if (HexDigit(value) == c) return value;
  }
  return -1;
}

void Step(Read &read, char c) {
  auto byte = static_cast<unsigned char>(c);
  switch (read.state) {
    case Read::kBare:
      if (c == '\\') {
        read.state = Read::kAfterBackslash;
      } else {
        read.refused |= !IsPrintable(byte) || c == '"';
        Take(read, byte);
      }
      return;
    case Read::kAfterBackslash:
      read.state = Read::kBare;
      if (c == 'x') {
        read.state = Read::kAfterX;
      } else if (c == '\\' || c == '"') {
        Take(read, byte);
      } else if (c == 'n') {
        Take(read, '\n');
      } else if (c == 'r') {
        Take(read, '\r');
      } else if (c == 't') {
        Take(read, '\t');
      } else {
        read.refused = true;
      }
      return;
    case Read::kAfterX:
      read.digit = ValueOf(c);
      read.refused |= read.digit < 0;
      read.state = Read::kAfterDigit;
      return;
    case Read::kAfterDigit:
      int low = ValueOf(c);
      read.refused |= low < 0;
      if (read.refused) return;
      auto whole = static_cast<unsigned char>((read.digit * kHex) + low);
      read.longer |= LetterOf(whole) != 0 || IsPrintable(whole);
      Take(read, whole);
      read.state = Read::kBare;
      return;
  }
}

void Prove(std::string_view text) {
  Read read;
  for (char c : text) {
    Step(read, c);
    if (read.refused) break;
  }
  bool taken = !read.refused && read.state == Read::kBare;

  std::optional<std::string> answer = UnescapeBytes(text);

  CheckText(answer.has_value() == taken, "unescape-verdict");
#ifdef VACUITY_REFUSE
  if (!answer.has_value()) CheckText(false, "vacuity-refuse");
#endif
  if (!answer.has_value() || !taken) return;
  CheckText(answer->size() == read.count, "unescape-length");
  if (answer->size() != read.count) return;
  bool same = true;
  for (size_t i = 0; i < read.count; ++i) {
    same &= static_cast<unsigned char>((*answer)[i]) == read.bytes[i];
  }
  CheckText(same, "unescape-bytes");
  if (!read.longer)
    CheckText(SameText(EscapeBytes(*answer), text), "escaped-again");
#ifdef VACUITY_ACCEPT
  CheckText(false, "vacuity-accept");
#endif
}

#endif

}  // namespace
}  // namespace dcfs

int main() {
#ifdef UNESCAPE
  dcfs::ForEachLength<LEAST_BYTES, MOST_BYTES>(dcfs::Prove);
#elif defined(LONG)
  dcfs::ProveLong();
#else
  dcfs::ProveUpTo<MOST_BYTES>();
#endif
  return 0;
}
