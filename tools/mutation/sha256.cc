// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/sha256.h"

#include <string>
#include <string_view>

#include "absl/strings/escaping.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/SHA256.h"

namespace dcfs {

std::string Sha256Hex(std::string_view text) {
  llvm::SHA256 hash;
  hash.update(llvm::StringRef(text));
  auto digest = hash.final();
  return absl::BytesToHexString(std::string(digest.begin(), digest.end()));
}

}  // namespace dcfs
