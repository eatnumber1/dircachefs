// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/build_text_checks.h"

#include <string>
#include <string_view>
#include <vector>

#include "checks/source_tree.h"
#include "gmock/gmock.h"
#include "groundrules/refusal_testonly.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::SizeIs;
using ::testing::StartsWith;

std::vector<std::string> Alpine(std::string_view path, std::string_view text) {
  return TextsOfRealRules(
      NoAlpineLabels(SourceTree({{std::string(path), std::string(text)}})));
}

std::vector<std::string> CensusLoads(std::string_view path,
                                     std::string_view text) {
  return TextsOfRealRules(TestMacrosLinkCensus(
      SourceTree({{std::string(path), std::string(text)}})));
}

TEST(NoAlpineLabels, RefusesEachWayToNameOne) {
  EXPECT_THAT(Alpine("t/BUILD.bazel", R"(
data = ["@alpine_qemu//:q"])"),
              ElementsAre(StartsWith("t/BUILD.bazel:2: names an Alpine")));
  EXPECT_THAT(
      Alpine("t/x.bzl", R"(load("//third_party/alpine:alpine.bzl", "p"))"),
      SizeIs(1));
  for (std::string_view line :
       {R"(alpine_package = use_repo_rule("//:y"))",
        R"(use_repo(ext, "alpine_x"))",
        R"(urls = ["https://dl-cdn.alpinelinux.org/alpine/x.apk"])"}) {
    EXPECT_THAT(Alpine("MODULE.bazel", line), SizeIs(1)) << line;
  }
}

TEST(NoAlpineLabels, PassesOverOtherLabelsAndFiles) {
  EXPECT_THAT(Alpine("t/BUILD.bazel", R"(data = ["//test/env:qemu_system"])"),
              IsEmpty());
  EXPECT_THAT(Alpine("t/x.cc", R"("@alpine_x//:x")"), IsEmpty());
}

// No proof, and none tried: the check matches lines with RE2 over unbounded
// text, which crux-llvm has no stand-in for.
TEST(TestMacrosLinkCensus, RefusesDirectTestMacroLoadsWithMacroName) {
  EXPECT_THAT(CensusLoads("dcfs/BUILD.bazel",
                          R"(
load("@rules_cc//cc:defs.bzl", "cc_library", "cc_test")
)"),
              ElementsAre(AllOf(StartsWith("dcfs/BUILD.bazel:2: "),
                                HasSubstr("//test/qemu:cc_test.bzl"))));
  EXPECT_THAT(CensusLoads("tools/x.bzl", R"(load(
    "@rules_cc//cc:cc_test.bzl",
    t = "cc_test",
)
)"),
              ElementsAre(AllOf(StartsWith("tools/x.bzl:1: "),
                                HasSubstr("//test/qemu:cc_test.bzl"))));
  EXPECT_THAT(
      CensusLoads(
          "dcfs/BUILD.bazel",
          R"(load("@bedrock//test/qemu:qemu_cc_test.bzl", "qemu_cc_test"))"),
      ElementsAre(AllOf(StartsWith("dcfs/BUILD.bazel:1: "),
                        HasSubstr("//test/qemu:qemu_cc_test.bzl"))));
  EXPECT_THAT(CensusLoads("dcfs/BUILD.bazel", R"(load(
    "@bedrock//test/qemu:wrapper_calls.bzl",
    "wrapped_cc_test",
    "wrapped_qemu_cc_test",
)
)"),
              ElementsAre(AllOf(StartsWith("dcfs/BUILD.bazel:1: "),
                                HasSubstr("//test/qemu:wrapper_calls.bzl")),
                          AllOf(StartsWith("dcfs/BUILD.bazel:1: "),
                                HasSubstr("//test/qemu:wrapper_calls.bzl"))));
}

// No proof, and none tried: the check matches lines with RE2 over unbounded
// text, which crux-llvm has no stand-in for.
TEST(TestMacrosLinkCensus, AllowsTheMacroFilesExceptionsAndOtherSymbols) {
  EXPECT_THAT(CensusLoads("test/qemu/cc_test.bzl",
                          R"(load("@rules_cc//cc:defs.bzl", r = "cc_test"))"),
              IsEmpty());
  EXPECT_THAT(
      CensusLoads(
          "test/qemu/qemu_cc_test.bzl",
          R"(load("@bedrock//test/qemu:qemu_cc_test.bzl", b = "qemu_cc_test"))"),
      IsEmpty());
  EXPECT_THAT(
      CensusLoads(
          "test/qemu/wrapper_calls.bzl",
          R"(load("@bedrock//test/qemu:wrapper_calls.bzl", "wrapped_cc_test", "wrapped_qemu_cc_test"))"),
      IsEmpty());
  EXPECT_THAT(
      CensusLoads("test/non_root_module/BUILD.bazel",
                  R"(load("@rules_cc//cc:defs.bzl", "cc_binary", "cc_test"))"),
      IsEmpty());
  EXPECT_THAT(
      CensusLoads(
          "formal/trace.bzl",
          R"(load("@bedrock//test/qemu:qemu_cc_test.bzl", "UNIT_ASAN_MEM"))"),
      IsEmpty());
  EXPECT_THAT(CensusLoads("dcfs/BUILD.bazel",
                          R"(load("@rules_cc//cc:defs.bzl", "cc_library")
# load("@rules_cc//cc:defs.bzl", "cc_test")
load()
)"),
              IsEmpty());
  EXPECT_THAT(
      CensusLoads("dcfs/a.cc", R"(load("@rules_cc//cc:defs.bzl", "cc_test"))"),
      IsEmpty());
}

}  // namespace
}  // namespace dcfs
