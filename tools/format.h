// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Which files the pinned clang-format (C and C++) and the pinned buildifier
// (Bazel) format, and the runs of them.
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

// Whether the file at `path` is one that buildifier formats: a BUILD file,
// under any of its names, a MODULE.bazel or a .bzl file.
bool IsBazelFile(std::string_view path);

// Those of `paths` the formatters own: every C, C++ and Bazel file but the
// known-bad fixtures and the unmodified copies of third-party files.
// `carried_copies` is tools/carried_copies.txt; a modified copy is ours and is
// formatted.
std::vector<std::string> FilesToFormat(const std::vector<std::string> &paths,
                                       std::string_view carried_copies);

// The files below the checkout `root` that git tracks and the formatters own.
absl::StatusOr<std::vector<std::string>> TrackedFilesToFormat(
    CommandRunner &runner, std::string_view root);

// Those of the checkout `root` that differ from the commit of main its branch
// began at, new ones that are not added yet too: main's own are formatted, as
// the history gate runs //tools:format_test. All of them if what formats them
// differs too, or if the checkout knows no origin/main.
absl::StatusOr<std::vector<std::string>> ChangedFilesToFormat(
    CommandRunner &runner, std::string_view root);

struct Formatters {
  std::string clang_format;  // the program
  std::string style;         // its .clang-format file
  std::string buildifier;    // the program
};

struct FormatVerdict {
  // The files that would change, sorted.
  std::vector<std::string> unformatted;
  // What the formatters printed.
  std::string output;
};

// Whether each of `files`, below `root`, is formatted; changes nothing. An
// error if a formatter fails for another reason.
absl::StatusOr<FormatVerdict> CheckFormat(
    CommandRunner &runner, const Formatters &formatters, std::string_view root,
    const std::vector<std::string> &files);

// Formats `files`, below `root`, in place.
absl::Status Format(CommandRunner &runner, const Formatters &formatters,
                    std::string_view root,
                    const std::vector<std::string> &files);

}  // namespace dcfs

#endif  // DCFS_TOOLS_FORMAT_H_
