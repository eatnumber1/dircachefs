// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The file sets of @llvm_toolchain's cc_toolchain that run a tool each reach
// every file of @dcfs_llvm's runtime_libs: RUNTIME is the file of the labels
// of runtime_libs and FILE_SETS the `NAME=FILE` of each file set
// (//tools:toolchain_files_*, genquery outputs), separated by spaces.
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/strings/str_split.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/toolchain_hermetic.h"

namespace dcfs {
namespace {

using ::testing::IsEmpty;

TEST(ToolchainLibsDeclaredTest, EveryFileSetHasTheRuntimeLibraries) {
  std::string runtime =
      ToolchainReadFileOrEmpty(ToolchainEnvOrEmpty("RUNTIME"));
  std::vector<std::pair<std::string, std::string>> file_sets;
  for (std::string_view arg :
       absl::StrSplit(ToolchainEnvOrEmpty("FILE_SETS"), ' ')) {
    std::pair<std::string, std::string> name_and_file =
        absl::StrSplit(arg, absl::MaxSplits('=', 1));
    file_sets.emplace_back(name_and_file.first,
                           ToolchainReadFileOrEmpty(name_and_file.second));
  }
  EXPECT_THAT(CheckToolchainDeclared(runtime, file_sets), IsEmpty());
}

}  // namespace
}  // namespace dcfs
