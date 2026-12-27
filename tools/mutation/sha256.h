// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TOOLS_MUTATION_SHA256_H_
#define DCFS_TOOLS_MUTATION_SHA256_H_

#include <string>
#include <string_view>

namespace dcfs {

// The SHA-256 digest of `text`, as 64 lowercase hex digits.
std::string Sha256Hex(std::string_view text);

}  // namespace dcfs

#endif  // DCFS_TOOLS_MUTATION_SHA256_H_
