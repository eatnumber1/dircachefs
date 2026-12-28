// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// .bazelrc ($BAZELRC) enables the downloader's configuration
// ($DOWNLOADER_CONFIG), which rewrites the registry host of libpfm, which did
// not resolve on 2026-10-21, and gives libaio a second address. Without this
// test a line dropped from .bazelrc passes every run with a warm cache.
//
// Also .bazelrc's bounds on a Bazel server's memory (2026-12-19: 25 servers
// held 23 GB with no maximum heap).
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "re2/re2.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

using ::absl_testing::StatusIs;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::MatchesRegex;

struct RewriteRule {
  std::string pattern;
  std::string replacement;
};

// The `rewrite` lines of a configuration, in order. As in Bazel 9.2.0, a line
// is split at white space, and one that starts with `#` is skipped.
absl::StatusOr<std::vector<RewriteRule>> RewriteRules(std::string_view config) {
  // The directive, a pattern and a replacement.
  constexpr size_t kRewriteParts = 3;
  std::vector<RewriteRule> rules;
  for (std::string_view line : absl::StrSplit(config, '\n')) {
    std::vector<std::string> parts =
        absl::StrSplit(line, absl::ByAnyChar(" \t\r"), absl::SkipEmpty());
    if (parts.empty() || parts[0].starts_with('#')) continue;
    if (parts[0] == "allow" || parts[0] == "block" ||
        parts[0] == "all_blocked_message") {
      continue;
    }
    if (parts[0] != "rewrite" || parts.size() != kRewriteParts) {
      return InvalidArgumentErrorBuilder() << "not a directive: " << line;
    }
    // RE2 writes a group in a replacement as a backslash and its number.
    RE2::GlobalReplace(&parts[2], R"(\$(\d+))", R"(\\\1)");
    std::string pattern = absl::StrCat("^(?:", parts[1], ")$");
    RE2 compiled(pattern, RE2::Quiet);
    std::string error = compiled.error();
    if (!compiled.ok() || !compiled.CheckRewriteString(parts[2], &error)) {
      return InvalidArgumentErrorBuilder() << error << ": " << line;
    }
    rules.push_back({.pattern = pattern, .replacement = parts[2]});
  }
  return rules;
}

// The addresses Bazel tries for `url`, without a scheme, in order. As in Bazel
// 9.2.0, a pattern must match all of the URL but its scheme.
std::vector<std::string> Addresses(const std::vector<RewriteRule> &rules,
                                   std::string_view url) {
  absl::ConsumePrefix(&url, "https://");
  std::vector<std::string> addresses;
  for (const RewriteRule &rule : rules) {
    std::string address;
    if (RE2::Extract(url, rule.pattern, rule.replacement, &address)) {
      addresses.push_back(address);
    }
  }
  if (addresses.empty()) addresses.emplace_back(url);
  return addresses;
}

TEST(RewriteRulesTest, ALineBazelWouldRefuseIsAnError) {
  EXPECT_THAT(RewriteRules("rewrite only_a_pattern\n"),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(RewriteRules("rewrit a b\n"),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(RewriteRules("rewrite a( b\n"),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(RewriteRules("rewrite (a) $2\n"),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

class DownloaderConfigTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        std::string config,
        ReadFileToString(RequiredVariable("DOWNLOADER_CONFIG")));
    ASSERT_OK_AND_ASSIGN(rules_, RewriteRules(config));
  }

  std::vector<RewriteRule> rules_;
};

// The addresses in the registry are those of the `source.json` files that
// MODULE.bazel.lock pins, under https://bcr.bazel.build/modules/.

TEST_F(DownloaderConfigTest, TheDeadMirrorOfLibpfmIsRewritten) {
  // libpfm/4.11.0.bcr.1
  EXPECT_THAT(Addresses(rules_,
                        "https://netcologne.dl.sourceforge.net/project/"
                        "perfmon2/libpfm4/libpfm-4.11.0.tar.gz"),
              ElementsAre("downloads.sourceforge.net/project/perfmon2/libpfm4/"
                          "libpfm-4.11.0.tar.gz"));
}

TEST_F(DownloaderConfigTest, LibaioHasASecondAddress) {
  // libaio/0.3.113.bcr.2
  EXPECT_THAT(
      Addresses(rules_,
                "https://codeberg.org/jmoyer/libaio/releases/download/"
                "libaio-0.3.113/libaio-0.3.113.tar.gz"),
      ElementsAre("snapshot.debian.org/archive/debian/20261006T082722Z/pool/"
                  "main/liba/libaio/libaio_0.3.113.orig.tar.gz",
                  "codeberg.org/jmoyer/libaio/releases/download/libaio-0.3.113/"
                  "libaio-0.3.113.tar.gz"));
}

TEST_F(DownloaderConfigTest, OtherAddressesAreLeftAlone) {
  EXPECT_THAT(
      Addresses(rules_,
                "https://github.com/google/benchmark/archive/v1.tar.gz"),
      ElementsAre("github.com/google/benchmark/archive/v1.tar.gz"));
}

class BazelrcTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(std::string bazelrc,
                         ReadFileToString(RequiredVariable("BAZELRC")));
    lines_ = absl::StrSplit(bazelrc, '\n');
  }

  // The options of the server's Java that contain `text`.
  std::vector<std::string> JavaOptions(std::string_view text) const {
    std::vector<std::string> options;
    for (std::string_view line : lines_) {
      if (absl::ConsumePrefix(&line, "startup --host_jvm_args=") &&
          absl::StrContains(line, text)) {
        options.emplace_back(line);
      }
    }
    return options;
  }

  std::vector<std::string> lines_;
};

TEST_F(BazelrcTest, TheDownloadersConfigurationIsEnabled) {
  EXPECT_THAT(lines_,
              Contains(absl::StrCat("common --downloader_config=",
                                    RequiredVariable("DOWNLOADER_CONFIG"))));
}

TEST_F(BazelrcTest, ManyRemoteActionsAreSentAtOnce) {
  EXPECT_THAT(lines_, Contains("common:remote "
                               "--noexperimental_throttle_remote_action_"
                               "building"));
}

TEST_F(BazelrcTest, TheHeapHasOneMaximum) {
  EXPECT_THAT(JavaOptions("-Xmx"),
              ElementsAre(MatchesRegex("-Xmx[0-9]+[gGmM]")));
}

TEST_F(BazelrcTest, TheCollectorIsTheParallelOne) {
  // With two collectors chosen the server does not start, and an option of
  // another collector does nothing.
  EXPECT_THAT(JavaOptions("GC"),
              ElementsAre("-XX:+UseParallelGC", "-XX:ParallelGCThreads=2"));
}

TEST_F(BazelrcTest, AnIdleServerExits) {
  EXPECT_THAT(lines_, Contains("startup --max_idle_secs=2700"));
}

}  // namespace
}  // namespace dcfs
