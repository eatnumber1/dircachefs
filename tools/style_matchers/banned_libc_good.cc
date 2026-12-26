// Known-good input of banned_libc.query: Abseil's functions, and the parts of
// <cstring> it has no substitute for.
#include <cstddef>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"

namespace dcfs {

bool Parsed(std::string_view text, int *value) {
  return absl::SimpleAtoi(text, value);
}

std::string Joined(std::string_view a, std::string_view b) {
  return absl::StrCat(a, b);
}

std::vector<std::string> Words(std::string_view text) {
  return absl::StrSplit(text, ' ');
}

void Copied(void *out, const void *in, std::size_t size) {
  std::memcpy(out, in, size);
}

// A function of ours that shares the name is not libc's.
int atoi(std::string_view text) { return static_cast<int>(text.size()); }
int Ours(std::string_view text) { return dcfs::atoi(text); }

}  // namespace dcfs
