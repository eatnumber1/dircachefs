// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/hidden_names.h"

#include <climits>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"
#include "dcfs/file_handle.h"
#include "dcfs/sip_hash.h"

namespace dcfs {
namespace {

constexpr std::string_view kPrefix = ".dcfs-removed-";
constexpr size_t kHexDigits = 16;  // of a uint64_t

void Append(std::vector<uint8_t> &bytes, uint64_t value) {
  // The lowest byte first, whatever the machine's own order is.
  for (size_t i = 0; i < sizeof(value); ++i) {
    bytes.push_back(static_cast<uint8_t>(value >> (CHAR_BIT * i)));
  }
}

// With its length, so that no byte of one handle can count as another's.
void Append(std::vector<uint8_t> &bytes, const FileHandle &handle) {
  Append(bytes, static_cast<uint64_t>(handle.handle_type));
  Append(bytes, handle.bytes.size());
  bytes.insert(bytes.end(), handle.bytes.begin(), handle.bytes.end());
}

uint64_t Checksum(const HiddenNameKey &key, const HiddenNameFile &file,
                  uint64_t random) {
  std::vector<uint8_t> in;
  Append(in, file.ino);
  Append(in, random);
  Append(in, file.handle);
  Append(in, file.directory);
  return SipHash(key.bytes, in);
}

}  // namespace

std::string MakeHiddenName(const HiddenNameKey &key, const HiddenNameFile &file,
                           uint64_t random) {
  return absl::StrFormat("%s%016x-%016x-%016x", kPrefix, file.ino, random,
                         Checksum(key, file, random));
}

bool MayBeHiddenName(std::string_view name) {
  return name.starts_with(kPrefix);
}

bool IsHiddenName(const HiddenNameKey &key, std::string_view name,
                  const HiddenNameFile &file) {
  constexpr size_t kRandomAt = kPrefix.size() + kHexDigits + 1;
  uint64_t random = 0;
  return name.size() >= kRandomAt &&
         absl::SimpleHexAtoi(name.substr(kRandomAt, kHexDigits), &random) &&
         name == MakeHiddenName(key, file, random);
}

}  // namespace dcfs
