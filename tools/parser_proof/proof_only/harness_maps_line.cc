// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Whether a line of /proc/PID/maps is of a file on a device
// (dcfs/mount_holders.cc: MapsLineIsOn, as it is), for crux-llvm.
//
// Proved, for any bytes, any connection, and a line of a device after three
// fields of one byte, each with one space after it:
// - a device of two hex numbers with a ':' between them, of the lengths that
//   the kernel writes, is the connection's exactly if the first number is 0 and
//   the second is the connection's (show_vma_header_prefix, fs/proc/task_mmu.c:
//   two digits or more of a major of 12 bits and a minor of 20, Linux v6.12,
//   v6.18 and v7.3.9); a space and two bytes that are no spaces follow it;
// - any other device of up to MOST_BYTES bytes, with nothing after it, is
//   judged so too: it is refused unless it is one ':' between two numbers of
//   hex digits, of either case;
// - a line of up to kMostShort bytes, which has no fourth field, is refused;
// - nothing outside the line is read.
//
// Not covered: a device with a sign, an 'x' or white space other than ' ' in
// it, which absl::SimpleHexAtoi takes in some places ("+0", "0x0") and the
// kernel never writes; more than one space between two fields, or one before
// the first, in a line that has a device; longer fields before the device (only
// the spaces between them count) and more after it; a line of more than
// kMostShort bytes without a fourth field; and how a text is cut into lines.

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <utility>

#include "bedrock/proof/crucible.h"
#include "dcfs/mount_holders.h"
#include "tools/parser_proof/part.h"
#include "tools/parser_proof/text_harness.h"

namespace dcfs {
namespace {

constexpr size_t kMostShort = 5;     // of "a b c", the most without a device
constexpr size_t kMostMajor = 3;     // hex digits: a major has 12 bits
constexpr size_t kMinorLengths = 4;  // 2 to 5 digits: a minor has 20 bits
constexpr uint32_t kHexBase = 16;
constexpr uint32_t kTen = 10;

bool IsHex(char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
         (c >= 'A' && c <= 'F');
}

uint32_t HexDigit(char c) {
  if (c <= '9') return static_cast<uint32_t>(c - '0');
  if (c <= 'F') return static_cast<uint32_t>(c - 'A') + kTen;
  return static_cast<uint32_t>(c - 'a') + kTen;
}

// Whether `c` is neither the space between two fields nor one of the
// characters that this proof leaves out.
bool IsPlain(char c) {
  return c != ' ' && (c < '\t' || c > '\r') && c != '+' && c != '-' &&
         c != 'x' && c != 'X';
}

bool At(size_t places, size_t i) { return ((places >> i) & 1) != 0; }

// The device `text`, of which bit i of `colons` says that byte i is a ':': is
// it 0:`connection`, in hex? The plain reference.
bool DeviceIs(std::string_view text, size_t colons, uint32_t connection) {
  bool numbers = true;
  size_t colons_seen = 0;
  size_t digits = 0;
  std::array<uint32_t, 2> number = {};
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < text.size(); ++i) {
    if (At(colons, i)) {
      if (digits == 0) return false;
      digits = 0;
      if (++colons_seen == number.size()) return false;
      continue;
    }
    ++digits;
    numbers = numbers && IsHex(text[i]);
    number[colons_seen] = (number[colons_seen] * kHexBase) + HexDigit(text[i]);
  }
  return colons_seen == 1 && digits != 0 && numbers && number[0] == 0 &&
         number[1] == connection;
}

// A line whose device has kDevice bytes and its ':' at `colons`, and kRest
// bytes after it.
template <size_t kDevice, size_t kRest>
void ProveDevice(size_t colons) {
  if (!IsOfPart<PART, PARTS>()) return;
  constexpr size_t kBefore = 6;  // "a b c "
  AnyText<kBefore + kDevice + kRest> line;
  for (size_t i = 0; i < kBefore; ++i) {
    AssumeText((line.bytes[i] == ' ') == (i % 2 == 1));
  }
  for (size_t i = 0; i < kDevice; ++i) {
    char c = line.bytes[kBefore + i];
    AssumeText(IsPlain(c));
    AssumeText((c == ':') == At(colons, i));
  }
  if constexpr (kRest != 0) {
    AssumeText(line.bytes[kBefore + kDevice] == ' ');
    for (size_t i = 1; i < kRest; ++i) {
      AssumeText(line.bytes[kBefore + kDevice + i] != ' ');
    }
  }
  uint32_t connection = 0;
  CrucibleHavocMemory(&connection, sizeof(connection));

  bool is_on = MapsLineIsOn(line.view(), connection);

  CheckText(is_on == DeviceIs(line.view().substr(kBefore, kDevice), colons,
                              connection),
            "maps-device");
#ifdef VACUITY_ACCEPT
  CheckText(!is_on, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  CheckText(is_on, "vacuity-refuse");
#endif
}

// Each device of up to kDevice bytes, by where its ':' are, which crux then
// knows.
template <size_t kDevice>
void ProveDevicesUpTo() {
  if constexpr (kDevice > 1) ProveDevicesUpTo<kDevice - 1>();
  for (size_t colons = 0; colons < (size_t{1} << kDevice); ++colons) {
    ProveDevice<kDevice, 0>(colons);
  }
}

// The devices of the kernel's lengths.
template <size_t kMajor, size_t... kMoreMinor>
void ProveKernelDevices(std::index_sequence<kMoreMinor...>) {
  constexpr size_t kRest = 3;
  (ProveDevice<kMajor + 1 + 2 + kMoreMinor, kRest>(size_t{1} << kMajor), ...);
}

// A line of kLength bytes, too short for a device, by where its spaces are.
template <size_t kLength>
void ProveShortUpTo() {
  if constexpr (kLength != 0) ProveShortUpTo<kLength - 1>();
  for (size_t spaces = 0; spaces < (size_t{1} << kLength); ++spaces) {
    if (!IsOfPart<PART, PARTS>()) continue;
    AnyText<kLength> line;
    for (size_t i = 0; i < kLength; ++i) {
      AssumeText((line.bytes[i] == ' ') == At(spaces, i));
    }
    uint32_t connection = 0;
    CrucibleHavocMemory(&connection, sizeof(connection));
    CheckText(!MapsLineIsOn(line.view(), connection), "maps-short");
  }
}

}  // namespace
}  // namespace dcfs

int main() {
  constexpr std::make_index_sequence<dcfs::kMinorLengths> kMoreMinor;
  dcfs::ProveKernelDevices<2>(kMoreMinor);
  dcfs::ProveKernelDevices<dcfs::kMostMajor>(kMoreMinor);
  dcfs::ProveDevicesUpTo<MOST_BYTES>();
  dcfs::ProveShortUpTo<dcfs::kMostShort>();
  return 0;
}
