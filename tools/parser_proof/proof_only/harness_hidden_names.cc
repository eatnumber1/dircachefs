// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a hidden name's checksum is of (dcfs/hidden_names.cc, as it is), for
// crux-llvm, over a SipHash that keeps what it is given (sip_hash_stub.cc).
//
// Proved, for two files with any numbers, types and bytes, and handles of up to
// kMostBytes bytes each:
// - SipHash is given the key;
// - what it is given for one file is what it is given for the other only if the
//   two have the same inode number, handle and directory, and the same random
//   number. So no other file's name is this one's, as far as two texts of one
//   key have two hashes.
//
// Not covered: the text of the name and the reading of its random number, which
// absl::StrFormat makes (format_stub.cc) and hidden_names_test.cc tests: crux
// ends on no proof that formats a number of 64 bits; and longer handles, whose
// bytes are added in the same loop.

#include <cstddef>
#include <cstdint>
#include <utility>

#include "bedrock/proof/crucible.h"
#include "dcfs/file_handle.h"
#include "dcfs/hidden_names.h"
#include "dcfs/sip_hash.h"
#include "tools/parser_proof/io_ghost.h"  // IWYU pragma: keep (for an end)
#include "tools/parser_proof/sip_hash_ghost.h"
#include "tools/parser_proof/text_harness.h"

namespace dcfs {
namespace {

constexpr size_t kMostBytes = 2;

uint8_t AnyByte() { return static_cast<uint8_t>(AnyText<1>().bytes[0]); }

uint64_t AnyWord() {
  uint64_t word = 0;
  CrucibleHavocMemory(&word, sizeof(word));
  return word;
}

template <size_t kLength>
FileHandle AnyHandle() {
  FileHandle handle;
  handle.handle_type = static_cast<int>(AnyWord());
  handle.bytes.reserve(kMostBytes);
  for (size_t i = 0; i < kLength; ++i) handle.bytes.push_back(AnyByte());
  return handle;
}

bool Same(const FileHandle &one, const FileHandle &other) {
  if (one.bytes.size() != other.bytes.size()) return false;
  bool same = one.handle_type == other.handle_type;
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < one.bytes.size(); ++i) {
    same &= one.bytes[i] == other.bytes[i];
  }
  return same;
}

// What SipHash is given for `file`.
Hashed HashedOf(const HiddenNameKey &key, const HiddenNameFile &file,
                uint64_t random) {
  g_hashed = {};
  MakeHiddenName(key, file, random);
  CheckText(g_hashed.calls == 1, "one-checksum");
  bool same_key = true;
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < kSipHashKeyBytes; ++i) {
    same_key &= g_hashed.key[i] == key.bytes[i];
  }
  CheckText(same_key, "key");
  return g_hashed;
}

bool Same(const Hashed &one, const Hashed &other) {
  if (one.size != other.size) return false;
  bool same = true;
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < one.size; ++i) same &= one.bytes[i] == other.bytes[i];
  return same;
}

template <size_t kHandle, size_t kDirectory, size_t kOther,
          size_t kOtherDirectory>
[[clang::noinline]] void ProveOne() {
  HiddenNameKey key;
  for (uint8_t &byte : key.bytes) byte = AnyByte();
  HiddenNameFile file = {.ino = AnyWord(),
                         .handle = AnyHandle<kHandle>(),
                         .directory = AnyHandle<kDirectory>()};
  HiddenNameFile other = {.ino = AnyWord(),
                          .handle = AnyHandle<kOther>(),
                          .directory = AnyHandle<kOtherDirectory>()};
  uint64_t random = AnyWord();
  uint64_t other_random = AnyWord();
  bool same_input =
      Same(HashedOf(key, file, random), HashedOf(key, other, other_random));
  bool same_file = file.ino == other.ino && random == other_random &&
                   Same(file.handle, other.handle) &&
                   Same(file.directory, other.directory);
  CheckText(same_input == same_file, "another-file");
#ifdef VACUITY_ACCEPT
  Check(!same_input, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  Check(same_input, "vacuity-refuse");
#endif
}

// The lengths are the digits of kCase to the base of kLengths.
template <size_t kCase>
void ProveCase() {
  constexpr size_t kLengths = kMostBytes + 1;
  ProveOne<kCase % kLengths, kCase / kLengths % kLengths,
           kCase / kLengths / kLengths % kLengths,
           kCase / kLengths / kLengths / kLengths>();
}

template <size_t... kCases>
void ProveAll(std::index_sequence<kCases...>) {
  (ProveCase<kCases>(), ...);
}

}  // namespace
}  // namespace dcfs

int main() {
  constexpr size_t kCases = 81;  // three lengths of each of four handles
  dcfs::ProveAll(std::make_index_sequence<kCases>());
  return 0;
}
