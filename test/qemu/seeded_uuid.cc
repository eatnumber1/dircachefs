// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/seeded_uuid.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"

namespace dcfs {
namespace {

// FNV-1a's parameters (the 64-bit prime of the algorithm's specification),
// and the two bases of the halves of a UUID: the specification's offset basis
// and its halves swapped.
constexpr std::uint64_t kFnvPrime = 0x100000001b3ULL;
constexpr std::uint64_t kBasisHigh = 0xcbf29ce484222325ULL;
constexpr std::uint64_t kBasisLow = 0x84222325cbf29ce4ULL;

// A UUID's text: 32 hex digits in groups of these sizes, joined by dashes
// (RFC 9562, section 4). The digit that holds the version, and the one whose
// top two bits are the variant.
constexpr std::array<std::size_t, 5> kUuidGroups = {8, 4, 4, 4, 12};
constexpr std::size_t kVersionDigit = 12;
constexpr std::size_t kVariantDigit = 16;
constexpr char kVersion4 = '4';
// The variant digits 8, 9, a and b: binary 10xx.
constexpr std::string_view kVariantDigits = "89ab";
constexpr std::uint64_t kVariantMask = 3;

// FNV-1a over `text` from `basis`: the same on every run and machine, unlike
// absl::Hash, which is salted per process.
std::uint64_t Fnv1a(std::string_view text, std::uint64_t basis) {
  std::uint64_t hash = basis;
  for (char byte : text) {
    hash ^= static_cast<unsigned char>(byte);
    hash *= kFnvPrime;
  }
  return hash;
}

}  // namespace

std::string UmlSeededUuid(std::string_view seed, char disk_letter,
                          std::string_view purpose) {
  return UmlSeededUuid(seed, std::string_view(&disk_letter, 1), purpose);
}

std::string UmlSeededUuid(std::string_view seed, std::string_view disk,
                          std::string_view purpose) {
  std::string text = absl::StrCat(seed, "/", disk, "/", purpose);
  std::uint64_t low = Fnv1a(text, kBasisLow);
  std::string digits =
      absl::StrFormat("%016x%016x", Fnv1a(text, kBasisHigh), low);
  digits[kVersionDigit] = kVersion4;
  digits[kVariantDigit] = kVariantDigits[low & kVariantMask];
  std::string uuid;
  std::size_t at = 0;
  for (std::size_t size : kUuidGroups) {
    absl::StrAppend(&uuid, uuid.empty() ? "" : "-", digits.substr(at, size));
    at += size;
  }
  return uuid;
}

std::vector<std::string> UmlExt4Pins(std::string_view seed, char disk_letter) {
  if (seed.empty()) return {};
  return {"-U", UmlSeededUuid(seed, disk_letter, "uuid"), "-E",
          absl::StrCat("hash_seed=",
                       UmlSeededUuid(seed, disk_letter, "hash_seed"))};
}

std::vector<std::string> UmlExt4Words(std::string_view seed,
                                      std::string_view disk,
                                      std::vector<std::string> words) {
  if (seed.empty()) return words;
  std::string hash_seed =
      absl::StrCat("hash_seed=", UmlSeededUuid(seed, disk, "hash_seed"));
  bool merged = false;
  for (std::size_t at = 0; at + 1 < words.size() && !merged; ++at) {
    if (words[at] == "-E") {
      words[at + 1] = absl::StrCat(hash_seed, ",", words[at + 1]);
      merged = true;
    }
  }
  if (!merged) {
    words.emplace_back("-E");
    words.push_back(hash_seed);
  }
  words.insert(words.begin(), {"-U", UmlSeededUuid(seed, disk, "uuid")});
  return words;
}

namespace {

// xfs: the words are the comma lists of the dcfs_xfs_mkfs= word.
std::vector<std::string> XfsWords(std::string_view uuid,
                                  const std::vector<std::string> &words) {
  std::vector<std::string> result = {"-q", "-f"};
  for (const std::string &list : words) {
    for (std::string_view word : absl::StrSplit(list, ',')) {
      result.emplace_back(word);
    }
  }
  if (!uuid.empty()) {
    result.insert(result.end(), {"-m", absl::StrCat("uuid=", uuid)});
  }
  return result;
}

std::vector<std::string> BtrfsWords(std::string_view uuid,
                                    const std::vector<std::string> &words) {
  std::vector<std::string> result = {"-q", "-f"};
  result.insert(result.end(), words.begin(), words.end());
  if (!uuid.empty()) result.insert(result.end(), {"-U", std::string(uuid)});
  return result;
}

}  // namespace

std::optional<std::vector<std::string>> UmlMkfsWords(
    std::string_view seed, std::string_view fstype, std::string_view disk,
    const std::vector<std::string> &words) {
  std::string uuid = seed.empty() ? "" : UmlSeededUuid(seed, disk, "uuid");
  if (fstype == "xfs") return XfsWords(uuid, words);
  if (fstype == "btrfs") return BtrfsWords(uuid, words);
  if (fstype != "ext4") return std::nullopt;
  std::vector<std::string> result = {"-q", "-F", "-t", "ext4"};
  for (std::string &word : UmlExt4Words(seed, disk, words)) {
    result.push_back(std::move(word));
  }
  return result;
}

}  // namespace dcfs
