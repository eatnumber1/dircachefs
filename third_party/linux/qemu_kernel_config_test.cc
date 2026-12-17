// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The .config of a QEMU guest kernel has the options of the needs it provides
// and of the runner (need_fragment --check), and every option of
// required_options.txt but the ones its exception files list with a reason.
// tinyconfig drops what is not asked for (CONFIG_UNIX, CONFIG_SIGNALFD), and
// every guest that starts the daemon then fails.
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace {

using ::dcfs::ScriptEnv;
using ::dcfs::ScriptPathFromEnv;
using ::testing::IsEmpty;

// The text of the file at `path`.
std::string ReadOrFail(const std::string &path) {
  absl::StatusOr<std::string> text = dcfs::ScriptReadFile(path);
  EXPECT_THAT(text, ::absl_testing::IsOk()) << path;
  return text.ok() ? *text : std::string();
}

// The lines of `text` that are not comments or empty, stripped.
std::vector<std::string_view> Rows(std::string_view text) {
  std::vector<std::string_view> rows;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    line = absl::StripAsciiWhitespace(line);
    if (!line.empty() && line.front() != '#') rows.push_back(line);
  }
  return rows;
}

// The names of the options the config has built in.
absl::flat_hash_set<std::string> BuiltIn(std::string_view config) {
  absl::flat_hash_set<std::string> built;
  for (std::string_view line : absl::StrSplit(config, '\n')) {
    if (absl::EndsWith(line, "=y")) {
      built.emplace(line.substr(0, line.size() - 2));
    }
  }
  return built;
}

// The option names of the exception files (EXCEPTIONS, their paths separated
// by spaces), and the rows that lack a reason.
struct Exceptions {
  absl::flat_hash_set<std::string> names;
  std::vector<std::string> without_reason;
};

Exceptions ReadExceptions() {
  Exceptions exceptions;
  for (std::string_view file :
       absl::StrSplit(ScriptEnv("EXCEPTIONS"), ' ', absl::SkipEmpty())) {
    std::string text = ReadOrFail(std::string(file));
    for (std::string_view row : Rows(text)) {
      std::vector<std::string_view> fields = absl::StrSplit(row, '|');
      if (fields.size() != 2 || absl::StripAsciiWhitespace(fields[1]).empty()) {
        exceptions.without_reason.emplace_back(row);
      } else {
        exceptions.names.emplace(absl::StripAsciiWhitespace(fields[0]));
      }
    }
  }
  return exceptions;
}

TEST(QemuKernelConfigTest, TheBuiltConfigHasEveryProvidedOption) {
  std::vector<std::string> args = {
      absl::StrCat("--table=", ScriptPathFromEnv("NEED_TABLE")),
      absl::StrCat("--runner=", ScriptPathFromEnv("RUNNER_CONFIG")),
      absl::StrCat("--provides_file=", ScriptPathFromEnv("PROVIDES_FILE")),
      absl::StrCat("--check=", ScriptPathFromEnv("KERNEL_CONFIG"))};
  if (!ScriptEnv("GONE").empty()) {
    args.push_back(absl::StrCat("--gone=", ScriptPathFromEnv("GONE")));
  }
  absl::StatusOr<dcfs::ScriptOutcome> outcome =
      dcfs::RunScript(ScriptPathFromEnv("NEED_FRAGMENT"), args);
  ASSERT_THAT(outcome, ::absl_testing::IsOk());
  // The output is one line for each option the config lacks.
  EXPECT_EQ(outcome->output, "");
  EXPECT_EQ(outcome->exit_code, 0);
}

// The options of the kernel's gone file (GONE) are the ones its Kconfig no
// longer has: the built .config names none of them, so the list cannot go
// stale when a release brings one back.
TEST(QemuKernelConfigTest, NoGoneOptionIsInTheBuiltConfig) {
  if (ScriptEnv("GONE").empty()) GTEST_SKIP() << "the kernel has no gone file";
  std::string config = ReadOrFail(ScriptPathFromEnv("KERNEL_CONFIG"));
  std::vector<std::string> present;
  for (std::string_view row : Rows(ReadOrFail(ScriptPathFromEnv("GONE")))) {
    std::string name(absl::StripAsciiWhitespace(row.substr(0, row.find('|'))));
    if (absl::StrContains(config, absl::StrCat(name, "=")) ||
        absl::StrContains(config, absl::StrCat("# ", name, " is not set"))) {
      present.push_back(name);
    }
  }
  EXPECT_THAT(present, IsEmpty()) << "the config names these: drop them";
}

TEST(QemuKernelConfigTest, EveryExceptionHasAReason) {
  EXPECT_THAT(ReadExceptions().without_reason, IsEmpty())
      << "want `CONFIG_X | the reason`";
}

TEST(QemuKernelConfigTest, TheBuiltConfigHasEveryRequiredOptionButTheExcepted) {
  absl::flat_hash_set<std::string> built =
      BuiltIn(ReadOrFail(ScriptPathFromEnv("KERNEL_CONFIG")));
  Exceptions exceptions = ReadExceptions();
  std::vector<std::string> missing;
  std::string required_text = ReadOrFail(ScriptPathFromEnv("REQUIRED_OPTIONS"));
  for (std::string_view row : Rows(required_text)) {
    std::string name(row.substr(0, row.find('=')));
    if (!built.contains(name) && !exceptions.names.contains(name)) {
      missing.emplace_back(row);
    }
  }
  EXPECT_THAT(missing, IsEmpty())
      << "required_options.txt lists these and the kernel lacks them: add "
         "each to the baseline or a need row of need_kernel_config.txt, to "
         "qemu/runner.config, or to an exceptions file with its reason";
}

TEST(QemuKernelConfigTest, NoExceptionIsAnOptionTheKernelHas) {
  absl::flat_hash_set<std::string> built =
      BuiltIn(ReadOrFail(ScriptPathFromEnv("KERNEL_CONFIG")));
  std::vector<std::string> stale;
  for (const std::string &name : ReadExceptions().names) {
    if (built.contains(name)) stale.push_back(name);
  }
  EXPECT_THAT(stale, IsEmpty()) << "the kernel has these: drop the exceptions";
}

}  // namespace
