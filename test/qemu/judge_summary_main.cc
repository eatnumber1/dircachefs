// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/judge_summary_main.h"

#include <cstddef>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_split.h"
#include "test/qemu/judge_summary.h"

int JudgeSummaryMain(const void *args, size_t size) {
  std::string_view joined(static_cast<const char *>(args), size);
  std::vector<std::string> split;
  for (std::string_view arg : absl::StrSplit(joined, '\0')) {
    split.emplace_back(arg);
  }
  // Each argument ends in a NUL, so the last piece is empty.
  if (!split.empty()) split.pop_back();
  return dcfs::testonly::RunJudgeSummary(split, std::cout, std::cerr);
}
