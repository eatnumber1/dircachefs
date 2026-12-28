// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Which C and C++ files the pinned clang-format formats, and the runs of it.
#ifndef DCFS_TOOLS_FORMAT_H_
#define DCFS_TOOLS_FORMAT_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "weakens/command_runner.h"

namespace dcfs {

// A file that is not formatted on purpose, for //tools:format_test.
inline constexpr std::string_view kFormatFixture =
    "tools/format_bad_fixture.cc";

// Those of `paths` the formatter owns: every C and C++ file but the known-bad
// fixtures and the unmodified copies of third-party files. `carried_copies` is
// tools/carried_copies.txt; a modified copy is ours and is formatted.
std::vector<std::string> FilesToFormat(const std::vector<std::string> &paths,
                                       std::string_view carried_copies);

// The files below the checkout `root` that git tracks and the formatter owns.
absl::StatusOr<std::vector<std::string>> TrackedFilesToFormat(
    CommandRunner &runner, std::string_view root);

// Those of the checkout `root` that differ from the commit of main its branch
// began at, new ones that are not added yet too: main's own are formatted, as
// the history gate runs //tools:format_test. All of them if what formats them
// differs too, or if the checkout knows no origin/main.
absl::StatusOr<std::vector<std::string>> ChangedFilesToFormat(
    CommandRunner &runner, std::string_view root);

struct ClangFormat {
  std::string program;
  std::string style;  // the .clang-format file
};

struct FormatVerdict {
  // The files that would change, sorted.
  std::vector<std::string> unformatted;
  // What clang-format printed.
  std::string output;
};

// Whether each of `files`, below `root`, is formatted; changes nothing. An
// error if clang-format fails for another reason.
absl::StatusOr<FormatVerdict> CheckFormat(
    CommandRunner &runner, const ClangFormat &clang_format,
    std::string_view root, const std::vector<std::string> &files);

// Formats `files`, below `root`, in place.
absl::Status Format(CommandRunner &runner, const ClangFormat &clang_format,
                    std::string_view root,
                    const std::vector<std::string> &files);

}  // namespace dcfs

#endif  // DCFS_TOOLS_FORMAT_H_
