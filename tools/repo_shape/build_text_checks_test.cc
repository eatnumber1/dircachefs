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

using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::SizeIs;
using ::testing::StartsWith;

std::vector<std::string> Alpine(std::string_view path, std::string_view text) {
  return TextsOfRealRules(
      NoAlpineLabels(SourceTree({{std::string(path), std::string(text)}})));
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

}  // namespace
}  // namespace dcfs
