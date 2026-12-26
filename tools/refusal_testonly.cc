// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/refusal_testonly.h"

#include <sys/stat.h>

#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "gtest/gtest.h"
#include "tools/refusal.h"

namespace dcfs {

std::vector<std::string> TextsOfRealRules(
    const std::vector<Refusal> &refusals) {
  std::vector<std::string> texts;
  for (const Refusal &refusal : refusals) {
    absl::StatusOr<struct stat> found = syscalls::stat(refusal.rule());
    EXPECT_TRUE(found.ok() && S_ISREG(found->st_mode))
        << "the refusal cites " << refusal.rule()
        << ", which is no file of the tree in this test's data: "
        << refusal.text();
    texts.push_back(refusal.text());
  }
  return texts;
}

}  // namespace dcfs
