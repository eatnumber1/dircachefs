// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The layers of an overlayfs, from the options that it shows in the text of
// /proc/self/mountinfo (dcfs/mounts_below.cc:OverlayLayers, AppendLowerdirs and
// OverlayUnescape, as they are, through StackDepthIn, which follows each layer
// with an absolute path), for crux-llvm.
//
// Proved, for any bytes that such an option can hold:
// - a lowerdir of up to MOST_BYTES bytes is split at each ':' that no backslash
//   escapes, a piece without a byte is no layer, and a layer is its piece
//   without the backslashes that escape;
// - an upperdir, a lowerdir+ or a datadir+ of up to three bytes is one layer,
// as
//   it is, but an upperdir with a backslash is one that is not known;
// - an octal escape of the kernel's (seq_show_option) is its byte before any of
//   this, and is undone once: an escaped backslash escapes, also before three
//   digits, and a ',' or a ' ' is in a layer;
// - of two options the layers are those of the first and then those of the
//   second, and a workdir, or a key of eight or nine bytes that is no other of
//   these, has none;
// - StackDepthIn asks for each layer that starts with '/', once and in order,
//   and for nothing else. Its answer is one, exact if each layer is absolute;
// - nothing outside the text is read.
//
// These are four proofs, to run beside each other. The first of the list is
// two, with MOST_BYTES: PART is 0 for the values that start with '/' or a
// backslash, and 1 for the rest. The second is that without a define, and the
// third and the fourth are that with OPTIONS.
//
// The reference is what overlayfs does with the string (ovl_unescape and
// ovl_parse_param_split_lowerdirs, fs/overlayfs/params.c, Linux v7.3-rc7), said
// of each byte: whether it is escaped, and so whether it parts two layers.
//
// Not covered: longer values (nothing is kept from one byte to the next but
// whether it is escaped, the layer so far and where it started), more options,
// an option without a '=', layers that are on a stacking filesystem themselves
// or whose mount cannot be told, and how an octal escape is read, which
// harness_mount_path.cc proves.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/container/fixed_array.h"
#include "absl/status/statusor.h"
#include "bedrock/proof/crucible.h"
#include "dcfs/mounts_below.h"
#include "tools/parser_proof/text_harness.h"

namespace dcfs {
namespace {

constexpr size_t kMostText = 160;  // chosen: room for any text of this proof
constexpr size_t kMostValue = 16;  // chosen: room for any value of it

// The mount that each layer is on, and the overlayfs, up to its options. They
// are the text's last bytes, so that a read past them is one past the text.
constexpr std::string_view kLines =
    "2 0 0:2 / / rw - ext4 e rw\n1 2 0:1 / /o rw - overlay o rw";
constexpr uint64_t kOverlayId = 1;
constexpr uint64_t kBelowId = 2;

// A value is written as its shape, a character for each byte:
//   '/', ':', '\\' and a digit are themselves;
//   'x' is any other byte, and 'y' any byte but ':' and '\\', that need no
//   escape of the kernel's in an option;
//   'B' is a backslash, and 'E' any other byte but '/' and ':', in the kernel's
//   octal.
constexpr char kOther = 'x';
constexpr char kOtherOrSlash = 'y';
constexpr char kOctalBackslash = 'B';
constexpr char kOctalOther = 'E';

char AnyByte() {
  char byte = 0;
  CrucibleHavocMemory(&byte, 1);
  return byte;
}

// Bytes at places that crux knows.
template <size_t kMost>
struct Bytes {
  std::array<char, kMost> bytes = {};
  size_t size = 0;

  void Add(char byte) { bytes[size++] = byte; }
  void Add(std::string_view more) {
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
    for (char byte : more) Add(byte);
  }
  std::string_view view() const { return {bytes.data(), size}; }
};

using Text = Bytes<kMostText>;
using Value = Bytes<kMostValue>;

// Adds any three octal digits after a backslash to `text`; their byte.
char AddOctal(Text &text) {
  constexpr int kDigits = 3;
  constexpr int kDigitBits = 3;
  constexpr char kMostFirst = '3';  // of a byte
  text.Add('\\');
  int value = 0;
  for (int i = 0; i < kDigits; ++i) {
    char digit = AnyByte();
    AssumeText(digit >= '0' && digit <= (i == 0 ? kMostFirst : '7'));
    text.Add(digit);
    value = (value << kDigitBits) + (digit - '0');
  }
  return static_cast<char>(value);
}

// Any byte of a kind that is not itself.
char AnyOther(char kind) {
  char byte = AnyByte();
  AssumeText(byte != ':' && byte != '\\' && byte != ',' && byte != ' ' &&
             byte != '\n');
  AssumeText(kind == kOtherOrSlash || byte != '/');
  return byte;
}

// Adds a byte of `kind` to `text`; the byte that it stands for.
char AddKind(char kind, Text &text) {
  if (kind == kOctalBackslash) {
    text.Add("\\134");
    return '\\';
  }
  if (kind == kOctalOther) {
    char byte = AddOctal(text);
    AssumeText(byte != '\\' && byte != ':' && byte != '/');
    return byte;
  }
  char byte = kind == kOther || kind == kOtherOrSlash ? AnyOther(kind) : kind;
  text.Add(byte);
  return byte;
}

// Assumes that the backslash at `at` of `text` starts no octal escape.
void AssumeNoOctal(const Text &text, size_t at) {
  constexpr size_t kDigits = 3;
  if (at + kDigits >= text.size) return;
  bool octal = true;
  for (size_t i = 1; i <= kDigits; ++i) {
    octal &= text.bytes[at + i] >= '0' && text.bytes[at + i] <= '7';
  }
  AssumeText(!octal);
}

// Adds a value of `shape` to `text`; the value that it stands for.
Value AddValue(std::string_view shape, Text &text) {
  Value value;
  std::array<size_t, kMostValue> places = {};
  for (size_t i = 0; i < shape.size(); ++i) {
    places[i] = text.size;
    value.Add(AddKind(shape[i], text));
  }
  for (size_t i = 0; i < shape.size(); ++i) {
    if (shape[i] == '\\') AssumeNoOctal(text, places[i]);
  }
  return value;
}

// The layers that the options name, by the plain reference.
struct Layers {
  std::array<Value, kMostValue> all;
  size_t count = 0;
};

enum class Key : uint8_t { kLowerdir, kUpperdir, kLowerdirPlus, kDatadirPlus };

// Whether a byte of a shape is a backslash in the value.
bool IsBackslash(char kind) { return kind == '\\' || kind == kOctalBackslash; }

// The layers of a lowerdir of `shape`: its pieces between the ':' that no
// backslash escapes. An empty piece is no layer.
void AddPieces(std::string_view shape, const Value &value, Layers &layers) {
  Value layer;
  bool empty = true;  // Whether the piece has no byte, of either kind.
  bool escaped = false;
  for (size_t i = 0; i < shape.size(); ++i) {
    bool escapes = IsBackslash(shape[i]) && !escaped;
    if (shape[i] == ':' && !escaped) {
      if (!empty) layers.all[layers.count++] = layer;
      layer = {};
      empty = true;
    } else {
      if (!escapes) layer.Add(value.bytes[i]);
      empty = false;
    }
    escaped = escapes;
  }
  if (!empty) layers.all[layers.count++] = layer;
}

void AddLayers(Key key, std::string_view shape, const Value &value,
               Layers &layers) {
  if (key == Key::kLowerdir) {
    AddPieces(shape, value, layers);
    return;
  }
  // An empty path stands for a layer that is not known.
  bool known =
      key != Key::kUpperdir || !std::ranges::any_of(shape, IsBackslash);
  layers.all[layers.count++] = known ? value : Value();
}

constexpr std::string_view NameOf(Key key) {
  switch (key) {
    case Key::kLowerdir:
      return "lowerdir";
    case Key::kUpperdir:
      return "upperdir";
    case Key::kLowerdirPlus:
      return "lowerdir+";
    case Key::kDatadirPlus:
      return "datadir+";
  }
}

// An overlayfs whose options are being written.
struct Overlay {
  Text text;
  Layers layers;

  Overlay() { text.Add(kLines); }

  void Add(Key key, std::string_view shape) {
    text.Add(',');
    text.Add(NameOf(key));
    text.Add('=');
    Value value = AddValue(shape, text);
    AddLayers(key, shape, value, layers);
  }

#ifdef OPTIONS
  // An option that names no layer.
  void AddOther(std::string_view key) {
    text.Add(',');
    text.Add(key);
    text.Add('=');
    AddValue("/y", text);
  }
#endif

  void Prove();
};

bool IsAbsolute(const Value &layer) {
  return layer.size != 0 && layer.bytes[0] == '/';
}

// The mounts of the layers, asked for in order: a relative one is skipped.
struct Asked {
  const Layers &layers;
  size_t next = 0;
  bool relative = false;  // Whether one was skipped.

  void SkipRelative() {
    while (next < layers.count && !IsAbsolute(layers.all[next])) {
      relative = true;
      ++next;
    }
  }

  absl::StatusOr<uint64_t> operator()(const std::string &path) {
    SkipRelative();
    CheckText(next < layers.count, "layers-more");
    if (next < layers.count) {
      CheckText(SameText(path, layers.all[next].view()), "layers-path");
      ++next;
    }
    return kBelowId;
  }
};

void Overlay::Prove() {
  // Of its own size, and all of it on the heap (the 0), so that a read past its
  // end is an error of crux's.
  absl::FixedArray<char, 0> whole(text.size);
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < text.size; ++i) whole[i] = text.bytes[i];

  Asked asked{.layers = layers};
  StackDepth depth =
      StackDepthIn({whole.data(), whole.size()}, kOverlayId, asked);
  asked.SkipRelative();
  CheckText(asked.next == layers.count, "layers-fewer");
  CheckText(depth.at_least == 1, "layers-depth");
  CheckText(depth.exact == !asked.relative, "layers-exact");
#ifdef VACUITY_ACCEPT
  CheckText(!depth.exact, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  CheckText(depth.exact, "vacuity-refuse");
#endif
}

void ProveOne(Key key, std::string_view shape) {
  Overlay overlay;
  overlay.Add(key, shape);
  overlay.Prove();
}

#ifndef OPTIONS

constexpr std::string_view kKinds = "/x\\:";

// The shape of `size` bytes with this number, whose lowest digit is the kind of
// the first byte; empty if another number has the shape too. The byte that may
// start a layer is a '/' or any other, so that crux knows whether the layer is
// absolute, and a later one is any but a ':' or a backslash.
Value ShapeOf(size_t number, size_t size) {
  Value shape;
  bool escaped = false;
  bool started = false;  // Whether the layer has a byte.
  for (; shape.size < size; number /= kKinds.size()) {
    char kind = kKinds[number % kKinds.size()];
    if (started && kind == '/') return {};
    shape.Add(started && kind == kOther ? kOtherOrSlash : kind);
    bool escapes = kind == '\\' && !escaped;
    bool parts = kind == ':' && !escaped;
    if (!escapes) started = !parts;
    escaped = escapes;
  }
  return shape;
}

// The shapes of `size` bytes: every `step`th number from `first` on.
void ProveShapes(Key key, size_t size, size_t first = 0, size_t step = 1) {
  size_t count = 1;
  for (size_t i = 0; i < size; ++i) count *= kKinds.size();
  for (size_t number = first; number < count; number += step) {
    Value shape = ShapeOf(number, size);
    if (shape.size == size) ProveOne(key, shape.view());
  }
}

#else

// "/B101" has digits that crux knows after the backslash, though any three
// bytes would say more: with those crux does not find within nine minutes the
// planted mistake of undoing the escapes twice, and with these it does in one.
void ProveOctal() {
  for (std::string_view shape :
       {"/B:y", "/BBy", "/B:B:", "B/y", "B:y", "/yB", "/BB:/", "/E:/E", "E/",
        "/BE", "\\B/", "/\\B:/", "/B101"}) {
    ProveOne(Key::kLowerdir, shape);
    ProveOne(Key::kUpperdir, shape);
    ProveOne(Key::kLowerdirPlus, shape);
  }
}

constexpr std::array kKeys = {Key::kLowerdir, Key::kUpperdir,
                              Key::kLowerdirPlus, Key::kDatadirPlus};

// Two options, of any two keys.
void ProvePairs() {
  for (Key first : kKeys) {
    for (Key second : kKeys) {
      Overlay overlay;
      overlay.Add(first, "/y");
      overlay.Add(second, "/y");
      overlay.Prove();
    }
  }
}

// An option that names no layer, before one that does and after it.
void ProveOtherKey(std::string_view key) {
  for (bool before : {false, true}) {
    Overlay overlay;
    if (before) overlay.AddOther(key);
    overlay.Add(Key::kUpperdir, "/y");
    if (!before) overlay.AddOther(key);
    overlay.Prove();
  }
}

template <size_t kBytes>
void ProveAnyOtherKey() {
  AnyText<kBytes> key;
  for (char byte : key.bytes) {
    AssumeText(byte != '=' && byte != ',' && byte != ' ' && byte != '\n');
  }
  for (Key known : kKeys) AssumeText(!SameText(key.view(), NameOf(known)));
  ProveOtherKey(key.view());
}

#endif  // OPTIONS

}  // namespace
}  // namespace dcfs

int main() {
  using dcfs::Key;
#ifdef MOST_BYTES
  for (size_t size = 0; size <= MOST_BYTES; ++size) {
    dcfs::ProveShapes(Key::kLowerdir, size, PART, /*step=*/2);
  }
#elif defined(OPTIONS)
  dcfs::ProveOctal();
  dcfs::ProvePairs();
  dcfs::ProveOtherKey("workdir");
  dcfs::ProveAnyOtherKey<dcfs::NameOf(Key::kLowerdir).size()>();
  dcfs::ProveAnyOtherKey<dcfs::NameOf(Key::kLowerdirPlus).size()>();
#else
  constexpr size_t kFewBytes = 3;  // chosen: each kind of byte beside each
  for (size_t size = 0; size <= kFewBytes; ++size) {
    dcfs::ProveShapes(Key::kUpperdir, size);
    dcfs::ProveShapes(Key::kLowerdirPlus, size);
    dcfs::ProveShapes(Key::kDatadirPlus, size);
  }
#endif
  return 0;
}
