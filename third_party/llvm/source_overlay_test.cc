// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The pinned llvm-project source and the wiring of its Bazel overlay
// (README.md, "The source overlay"). The source archive (`llvm-raw`) and the
// toolchain (`dcfs_llvm`) are two assets of one upstream tag, and the
// repositories the overlay's optional branches name are empty stubs: a second
// zlib, zstd or libpfm in the link would be a second copy of a library
// (docs/rules/style/one-copy-of-each-library.md).
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "re2/re2.h"
#include "simdjson.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::testing::Each;
using ::testing::ElementsAre;
using ::testing::EndsWith;
using ::testing::HasSubstr;
using ::testing::Not;
using ::testing::SizeIs;

// The text of the file the variable `name` holds the path of.
std::string Text(std::string_view name) {
  absl::StatusOr<std::string> text = ScriptReadFile(ScriptPathFromEnv(name));
  if (text.ok()) return *std::move(text);
  ADD_FAILURE() << text.status();
  return "";
}

// The calls of `function` at the top level of MODULE.bazel, whole, by the name
// each gives.
absl::btree_map<std::string, std::string> Calls(std::string_view function) {
  std::string module = Text("MODULE");
  RE2 call(absl::StrCat(R"((?ms)(^)", RE2::QuoteMeta(function),
                        R"re(\(\n    name = "([^"]*)",\n.*?^\)$))re"));
  absl::btree_map<std::string, std::string> calls;
  std::string_view rest = module;
  std::string text;
  std::string name;
  while (RE2::FindAndConsume(&rest, call, &text, &name)) {
    EXPECT_TRUE(calls.emplace(name, text).second) << name;
  }
  // One in another layout is not missed without a word.
  RE2 start(absl::StrCat("(?m)^", RE2::QuoteMeta(function), R"([ \t]*\()"));
  size_t starts = 0;
  for (rest = module; RE2::FindAndConsume(&rest, start);) ++starts;
  EXPECT_THAT(calls, SizeIs(starts)) << function;
  return calls;
}

std::string Call(std::string_view function, std::string_view name) {
  absl::btree_map<std::string, std::string> calls = Calls(function);
  auto call = calls.find(name);
  if (call != calls.end()) return call->second;
  ADD_FAILURE() << "MODULE.bazel has no " << function << "(name = \"" << name
                << "\")";
  return "";
}

// What the one group of `pattern` matches in `text`.
std::string Matched(std::string_view text, std::string_view pattern) {
  std::string matched;
  EXPECT_TRUE(RE2::PartialMatch(text, pattern, &matched))
      << pattern << " is not in:\n"
      << text;
  return matched;
}

// The string at `pointer` in tools/sbom/pins.json.
std::string Pin(std::string_view pointer) {
  simdjson::dom::parser parser;
  std::string text = Text("PINS");
  std::string_view value;
  EXPECT_EQ(parser.parse(text).at_pointer(pointer).get(value),
            simdjson::SUCCESS)
      << pointer;
  return std::string(value);
}

// The release of the toolchain, by its tag.
std::string ToolchainRelease() {
  return Matched(Call("llvm_distribution", "dcfs_llvm"),
                 R"re(url = "https://github\.com/llvm/llvm-project/releases/)re"
                 R"re(download/llvmorg-([0-9.]+)/LLVM-)re");
}

TEST(SourcePinTest, EveryPlaceNamesTheToolchainsRelease) {
  std::string release = ToolchainRelease();
  std::string archive = Call("http_archive", "llvm-raw");
  std::vector<std::string> found = {
      Matched(archive, R"("https://github\.com/llvm/llvm-project/releases/)"
                       R"(download/llvmorg-([0-9.]+)/llvm-project-)"),
      Matched(archive, R"(/llvm-project-([0-9.]+)\.src\.tar\.xz")"),
      Matched(archive, R"(strip_prefix = "llvm-project-([0-9.]+)\.src")"),
      Matched(Call("llvm_distribution", "dcfs_llvm"),
              R"(/LLVM-([0-9.]+)-Linux-X64\.tar\.xz")"),
      Matched(Call("llvm.toolchain", "llvm_toolchain"),
              R"re(llvm_version = "([0-9.]+)")re"),
      Pin("/toolchain_runtime/llvm-project/version"),
  };
  EXPECT_THAT(found, Each(release));
  EXPECT_EQ(Pin("/toolchain_runtime/llvm-project/tag"),
            absl::StrCat("llvmorg-", release));
}

TEST(SourcePinTest, TheArchiveHasOneAddressAndAHash) {
  std::string archive = Call("http_archive", "llvm-raw");
  EXPECT_TRUE(RE2::PartialMatch(archive, R"(sha256 = "[0-9a-f]{64}")"))
      << archive;
  EXPECT_TRUE(RE2::PartialMatch(
      archive, R"re((?m)^    urls = \[\n        "[^"]*",\n    \],$)re"))
      << archive;
}

TEST(SourcePinTest, TheSbomNamesTheToolchainsProject) {
  EXPECT_EQ(Pin("/toolchain_runtime/llvm-project/repo"),
            "https://github.com/llvm/llvm-project");
  EXPECT_EQ(Pin("/repository/llvm-raw/purl"), "pkg:github/llvm/llvm-project");
}

TEST(SourcePinTest, TheSupportTestNamesTheVersion) {
  // It compares the version macros of the built source with literals.
  std::vector<std::string> numbers = absl::StrSplit(ToolchainRelease(), '.');
  ASSERT_THAT(numbers, SizeIs(3));
  std::string test = Text("SUPPORT_TEST");
  EXPECT_THAT(test, HasSubstr(absl::StrCat("EXPECT_EQ(LLVM_VERSION_MAJOR, ",
                                           numbers[0], ");")));
  EXPECT_THAT(test, HasSubstr(absl::StrCat("EXPECT_EQ(LLVM_VERSION_MINOR, ",
                                           numbers[1], ");")));
  EXPECT_THAT(test, HasSubstr(absl::StrCat("EXPECT_EQ(LLVM_VERSION_PATCH, ",
                                           numbers[2], ");")));
}

TEST(OverlayTest, BuildsTheX86BackendOnly) {
  // utils/bazel/configure.bzl: `targets` defaults to all 20 backends.
  EXPECT_THAT(Call("llvm_configure", "llvm-project"),
              HasSubstr("\n    targets = [\"X86\"],\n"));
}

TEST(OverlayTest, ItsOptionalDependenciesAreSwitchedOff) {
  // The flags of the overlay (utils/bazel/llvm-project-overlay at
  // llvmorg-22.1.8): `pfm` of llvm/BUILD.bazel ("Usage:
  // `--@llvm-project//llvm:pfm=<disable|external|system>`"), and the
  // bool_flags of third-party/BUILD.bazel.
  EXPECT_THAT(Text("OVERLAY"), HasSubstr(R"(
_SETTINGS = {
    "@llvm-project//third-party:llvm_enable_zlib": False,
    "@llvm-project//third-party:llvm_enable_zstd": False,
    "@llvm-project//llvm:pfm": "disable",
}
)"));
}

TEST(OverlayTest, NoFlagOfItIsGlobal) {
  // A flag named in .bazelrc makes every command load @llvm-project first: in
  // an output base that has not fetched it, a command that has nothing to do
  // with LLVM fetches the source and runs llvm_configure. The transition of
  // overlay.bzl applies the settings to the targets that use the overlay.
  EXPECT_THAT(Text("BAZELRC"), Not(HasSubstr("@llvm-project")));
}

// The one new_local_repository call that makes the stub `name`, whose empty
// libraries are `libraries`: no srcs, hdrs, deps, includes, defines or copts.
std::string Stub(std::string_view name,
                 const std::vector<std::string> &libraries) {
  std::string call =
      absl::StrCat("new_local_repository(\n    name = \"", name,
                   "\",\n    build_file_content = \"\"\"\n"
                   "load(\"@rules_cc//cc:defs.bzl\", \"cc_library\")\n");
  for (const std::string &library : libraries) {
    absl::StrAppend(&call, "\ncc_library(name = \"", library,
                    "\", visibility = [\"//visibility:public\"])\n");
  }
  absl::StrAppend(&call, "\"\"\",\n    path = \"third_party/llvm/stub\",\n)");
  return call;
}

TEST(StubTest, EachRepositoryTheOverlayNamesIsEmpty) {
  // What the overlay's BUILD files name behind a select() that a flag switches
  // off: `@pfm//:pfm_external` and `@pfm//:pfm_system` in llvm/BUILD.bazel,
  // `@llvm_zstd//:zstd` and `@llvm_zlib//:zlib-ng` in third-party/BUILD.bazel.
  // Bazel resolves the labels of every branch when it loads the package, so
  // each repository has to exist.
  absl::btree_map<std::string, std::string> stubs = {
      {"llvm_zlib", Stub("llvm_zlib", {"zlib-ng"})},
      {"llvm_zstd", Stub("llvm_zstd", {"zstd"})},
      {"pfm", Stub("pfm", {"pfm_external", "pfm_system"})},
  };
  EXPECT_EQ(Calls("new_local_repository"), stubs);
}

TEST(StubTest, TheDirectoryHoldsOnlyItsReadme) {
  std::string directory(
      absl::StripSuffix(ScriptPathFromEnv("STUB"), "/README.md"));
  ASSERT_THAT(directory, EndsWith("/third_party/llvm/stub"));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> names,
                       ListDirectory(directory));
  EXPECT_THAT(names, ElementsAre("README.md"));
}

}  // namespace
}  // namespace dcfs
