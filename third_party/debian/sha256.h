// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_THIRD_PARTY_DEBIAN_SHA256_H_
#define DCFS_THIRD_PARTY_DEBIAN_SHA256_H_

#include <string>
#include <string_view>

namespace dcfs::sha256 {

// The SHA-256 digest of `data` (FIPS 180-4) as 64 lower-case hex digits.
// Nothing pinned in MODULE.bazel hashes (Abseil has no SHA-2 and BoringSSL is
// not a dependency), and adding one for the key of a cache directory is not
// worth it.
std::string Hex(std::string_view data);

}  // namespace dcfs::sha256

#endif  // DCFS_THIRD_PARTY_DEBIAN_SHA256_H_
