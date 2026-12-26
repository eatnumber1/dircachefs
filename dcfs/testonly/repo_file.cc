// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/repo_file.h"

#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/testonly/files.h"
#include "gtest/gtest.h"

namespace dcfs {

std::optional<std::string> ReadRepoFile(std::string_view path) {
  absl::StatusOr<std::string> text = ReadFileToString(path);
  if (text.ok()) {
    return *std::move(text);
  }
  EXPECT_TRUE(absl::IsNotFound(text.status())) << path << ": " << text.status();
  return std::nullopt;
}

}  // namespace dcfs
