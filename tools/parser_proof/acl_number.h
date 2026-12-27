// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TOOLS_PARSER_PROOF_ACL_NUMBER_H_
#define TOOLS_PARSER_PROOF_ACL_NUMBER_H_

#include <array>
#include <cstddef>
#include <cstdint>

namespace dcfs {

// What absl::SimpleAtoi answers in the proof of dcfs/nfs4_acl.cc over any bytes
// (proof_only/acl_number_stub.cc): of the numbers that it is asked for, in
// their order, which each is. The harness says so of each before the run, and
// counts them in `numbers`.
enum class Number : uint8_t {
  kTooLarge,  // it does not fit in 32 bits
  kNoId,      // the one that is no user's and no group's, ACL_UNDEFINED_ID
  kId,        // any other
};
struct NumberGhost {
  static constexpr size_t kMost = 2;
  std::array<Number, kMost> are = {};
  size_t numbers = 0;
  size_t asked = 0;
  unsigned char read = 0;  // of all the characters, so that each is read
};
extern NumberGhost g_number;

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_ACL_NUMBER_H_
