// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/style/test_arguments.h"

#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"
#include "tools/style/tidy_output.h"

namespace dcfs {
namespace {

std::vector<std::string> &Arguments() {
  static absl::NoDestructor<std::vector<std::string>> arguments;
  return *arguments;
}

}  // namespace

void SetTestArguments(std::vector<std::string> arguments) {
  Arguments() = std::move(arguments);
}

std::vector<std::string> ArgumentsWithSuffix(
    std::span<const std::string_view> suffixes) {
  std::vector<std::string> found;
  absl::c_copy_if(Arguments(), std::back_inserter(found),
                  [suffixes](std::string_view argument) {
                    return absl::c_any_of(suffixes,
                                          [argument](std::string_view suffix) {
                                            return argument.ends_with(suffix);
                                          });
                  });
  return found;
}

absl::StatusOr<std::string> ArgumentText(std::string_view suffix) {
  std::vector<std::string> paths = ArgumentsWithSuffix({&suffix, 1});
  if (paths.size() != 1) {
    return NotFoundErrorBuilder()
           << paths.size() << " arguments end in " << suffix << ", not one";
  }
  return ReadFileToString(paths.front());
}

absl::StatusOr<absl::btree_map<std::string, std::string>> ArgumentTexts(
    std::span<const std::string_view> suffixes) {
  absl::btree_map<std::string, std::string> texts;
  for (const std::string &path : ArgumentsWithSuffix(suffixes)) {
    ASSIGN_OR_RETURN(std::string text, ReadFileToString(path));
    texts.try_emplace(WorkspacePath(path), std::move(text));
  }
  return texts;
}

}  // namespace dcfs
