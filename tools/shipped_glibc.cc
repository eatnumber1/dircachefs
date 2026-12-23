// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/shipped_glibc.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"

namespace dcfs {

std::vector<std::string> NeededLibraries(std::string_view dynamic_table) {
  std::vector<std::string> sonames;
  for (std::string_view line : absl::StrSplit(dynamic_table, '\n')) {
    if (!absl::StrContains(line, "(NEEDED)")) continue;
    size_t open = line.find('[');
    size_t close = line.find(']', open);
    if (open == std::string_view::npos || close == std::string_view::npos) {
      continue;
    }
    sonames.emplace_back(line.substr(open + 1, close - open - 1));
  }
  return sonames;
}

bool IsGlibcLibrary(std::string_view soname) {
  return soname == "libc.so.6" || soname == "libm.so.6" ||
         (absl::StartsWith(soname, "ld-linux-") &&
          absl::StrContains(soname, ".so."));
}

std::vector<std::string> ForeignLibraries(
    const std::vector<std::string> &sonames) {
  std::vector<std::string> foreign;
  for (const std::string &soname : sonames) {
    if (!IsGlibcLibrary(soname)) foreign.push_back(soname);
  }
  return foreign;
}

std::string HighestGlibcVersion(std::string_view dyn_syms) {
  constexpr std::string_view kTag = "@GLIBC_";
  std::vector<int> highest;
  for (size_t at = dyn_syms.find(kTag); at != std::string_view::npos;
       at = dyn_syms.find(kTag, at + 1)) {
    std::string_view rest = dyn_syms.substr(at + kTag.size());
    size_t end = rest.find_first_not_of("0123456789.");
    rest = rest.substr(0, end);
    std::vector<int> version;
    for (std::string_view part : absl::StrSplit(rest, '.')) {
      int number = 0;
      if (!absl::SimpleAtoi(part, &number)) {
        version.clear();
        break;
      }
      version.push_back(number);
    }
    if (!version.empty() && version > highest) highest = version;
  }
  std::vector<std::string> parts;
  parts.reserve(highest.size());
  for (int number : highest) parts.push_back(absl::StrCat(number));
  return absl::StrJoin(parts, ".");
}

}  // namespace dcfs
