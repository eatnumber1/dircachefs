// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The layout of a time-travel=ext guest's memory (row F1540): MemTotal and the
// spans of the zones followed the host's randomized brk (um_arch.c, Linux
// v6.18) until third_party/linux/0003-um-no-exec-shield-gap.patch. The guest
// logs them as `TT-LOG` lines and uml_runner fails unless two boots agree.
#include <string>
#include <string_view>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "dcfs/proc_file.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

TEST(TimeTravelMemoryTest, MemTotalIsLogged) {
  ASSERT_OK_AND_ASSIGN(std::string meminfo, ReadProcFile("/proc/meminfo"));
  std::string total;
  for (std::string_view line : absl::StrSplit(meminfo, '\n')) {
    if (absl::StartsWith(line, "MemTotal:")) total = std::string(line);
  }
  ASSERT_FALSE(total.empty());
  absl::PrintF("TT-LOG %s\n", total);
}

TEST(TimeTravelMemoryTest, ZoneSpansAreLogged) {
  ASSERT_OK_AND_ASSIGN(std::string zoneinfo, ReadProcFile("/proc/zoneinfo"));
  int logged = 0;
  for (std::string_view line : absl::StrSplit(zoneinfo, '\n')) {
    std::string_view word = absl::StripLeadingAsciiWhitespace(line);
    if (absl::StartsWith(word, "Node ") || absl::StartsWith(word, "spanned ") ||
        absl::StartsWith(word, "present ")) {
      absl::PrintF("TT-LOG zoneinfo: %s\n", word);
      ++logged;
    }
  }
  EXPECT_GE(logged, 3);
}

}  // namespace
}  // namespace dcfs

int main(int argc, char **argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
