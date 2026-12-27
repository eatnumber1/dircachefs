// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TOOLS_PARSER_PROOF_ACL_NUMBER_H_
#define TOOLS_PARSER_PROOF_ACL_NUMBER_H_

#include <array>
#include <cstddef>

namespace dcfs {

// What absl::SimpleAtoi answers in the proof of dcfs/nfs4_acl.cc over any bytes
// (proof_only/acl_number_stub.cc): of the numbers that it is asked for, in
// their order, whether each fits in 32 bits. The harness says so of each before
// the run, and counts them in `numbers`.
struct NumberGhost {
  static constexpr size_t kMost = 2;
  std::array<bool, kMost> fits = {};
  size_t numbers = 0;
  size_t asked = 0;
  unsigned char read = 0;  // of all the characters, so that each is read
};
extern NumberGhost g_number;

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_ACL_NUMBER_H_
