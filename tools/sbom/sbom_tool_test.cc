// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Runs the program //tools/sbom:sbom, with a git that needs no network
// (fake_git.cc). What the documents hold is sbom_test's.
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/sbom/sbom.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::SizeIs;
using ::testing::StartsWith;

// A checkout that holds the files `sbom osv` reads, and where it writes.
class SbomToolTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        root_,
        ScriptNewDirectory(
            testing::UnitTest::GetInstance()->current_test_info()->name()));
    out_ = absl::StrCat(root_, "/out");
    bin_ = absl::StrCat(root_, "/bin");
    ASSERT_THAT(MakeDirectory(bin_), IsOk());
    ASSERT_THAT(syscalls::symlink(ScriptPathFromEnv("FAKE_GIT"),
                                  absl::StrCat(bin_, "/git")),
                IsOk());
    for (std::string_view path :
         {"MODULE.bazel", "MODULE.bazel.lock", "osv-scanner.toml",
          "tools/bazel", "tools/sbom/debian_sources.tsv",
          "tools/sbom/pins.json", "tools/sbom/toolchain_files.txt",
          "tools/sbom/testdata/seeded_vulnerable.cdx.json"}) {
      ASSERT_OK_AND_ASSIGN(std::string text, ScriptReadFile(path));
      ASSERT_THAT(ScriptWriteFile(absl::StrCat(root_, "/", path), text),
                  IsOk());
    }
    ASSERT_OK_AND_ASSIGN(std::string debs,
                         ScriptReadFile(ScriptPathFromEnv("DEBS")));
    ASSERT_THAT(ScriptWriteFile(absl::StrCat(root_, "/debs"), debs), IsOk());
  }

  // Runs the program; `moved` is the repository whose tags are elsewhere.
  absl::StatusOr<ScriptOutcome> Run(const std::vector<std::string> &args,
                                    std::string_view moved = "") const {
    std::vector<std::pair<std::string, std::string>> environment = {
        {"PATH", bin_},
        {"PINS", ScriptPathFromEnv("PINS")},
        {"MOVED", std::string(moved)},
        {"DEBS", absl::StrCat(root_, "/debs")}};
    return RunScript(ScriptPathFromEnv("SBOM"), args,
                     {.environment = environment});
  }

  absl::StatusOr<ScriptOutcome> RunOsv(std::string_view moved = "") const {
    return Run({"osv", absl::StrCat("--root=", root_),
                absl::StrCat("--out-dir=", out_)},
               moved);
  }

  std::string root_;
  std::string out_;
  std::string bin_;
};

TEST_F(SbomToolTest, OsvWritesWhatTheScannerReads) {
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run, RunOsv());
  ASSERT_EQ(run.exit_code, 0) << run.output;
  EXPECT_THAT(ListDirectory(out_),
              IsOkAndHolds(ElementsAre("seeded-git", "shipped-debs.cdx.json",
                                       "shipped-git", "shipped.cdx.json",
                                       "testonly.cdx.json")));
  EXPECT_THAT(ListDirectory(absl::StrCat(out_, "/seeded-git")),
              IsOkAndHolds(ElementsAre("libfuse")));
  EXPECT_THAT(ListDirectory(absl::StrCat(out_, "/shipped-git")),
              IsOkAndHolds(Contains("abseil-cpp")));

  ASSERT_OK_AND_ASSIGN(std::string json, ScriptReadFile(absl::StrCat(
                                             out_, "/shipped-debs.cdx.json")));
  ASSERT_OK_AND_ASSIGN(Sbom debs, ParseSbom(json));
  EXPECT_EQ(debs.name, "dcfs-shipped-debs");
  ASSERT_THAT(debs.components, SizeIs(1));
  EXPECT_EQ(debs.components[0].name, "glibc");
}

TEST_F(SbomToolTest, OsvCoversTheDebianPackagesOfEverySet) {
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run, RunOsv());
  ASSERT_EQ(run.exit_code, 0) << run.output;
  absl::btree_set<std::string> covered;
  for (std::string_view name : {"/shipped.cdx.json", "/testonly.cdx.json"}) {
    ASSERT_OK_AND_ASSIGN(std::string json,
                         ScriptReadFile(absl::StrCat(out_, name)));
    ASSERT_OK_AND_ASSIGN(Sbom sbom, ParseSbom(json));
    covered.merge(CoveredPins(sbom));
  }
  ASSERT_OK_AND_ASSIGN(std::string lock,
                       ScriptReadFile(ScriptPathFromEnv("DEBS")));
  std::vector<std::string_view> lines =
      absl::StrSplit(lock, '\n', absl::SkipWhitespace());
  // A package that only one set has, of each: the list is of all sets.
  for (std::string_view name :
       {"nfs-kernel-server_", "qemu-system-x86_", "busybox-static_",
        "libpython3.13-stdlib_", "fio_", "libgdbm-dev_"}) {
    EXPECT_THAT(lines, Contains(StartsWith(name)));
  }
  for (std::string_view line : lines) {
    EXPECT_THAT(covered,
                Contains(absl::StrCat("deb:", line.substr(0, line.find('_')))));
  }
}

TEST_F(SbomToolTest, OsvStopsAtAMovedTag) {
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run, RunOsv("/gloop"));
  EXPECT_EQ(run.exit_code, 1);
  EXPECT_THAT(run.output, HasSubstr("gloop: tag "));
  EXPECT_THAT(run.output, HasSubstr("moved: upstream 0"));
  ASSERT_OK_AND_ASSIGN(run, RunOsv("/llvm-project"));
  EXPECT_EQ(run.exit_code, 1);
  EXPECT_THAT(run.output, HasSubstr("llvm-project: tag "));
  EXPECT_THAT(ListDirectory(root_), IsOkAndHolds(Not(Contains("out"))));
}

TEST_F(SbomToolTest, OsvStopsWhenGitFails) {
  // The fake git has the tags of the tree's own pins only.
  std::string path = absl::StrCat(root_, "/tools/sbom/pins.json");
  ASSERT_OK_AND_ASSIGN(std::string pins, ScriptReadFile(path));
  ASSERT_THAT(
      ScriptWriteFile(
          path, absl::StrReplaceAll(pins, {{"\"tag\": \"", "\"tag\": \"x"}})),
      IsOk());
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run, RunOsv());
  EXPECT_EQ(run.exit_code, 1);
  EXPECT_THAT(run.output, HasSubstr("git ls-remote https://"));
  EXPECT_THAT(run.output, HasSubstr("fake git: NOT_FOUND"));
}

TEST_F(SbomToolTest, OsvStopsAtAFileItCannotRead) {
  for (std::string_view name :
       {"osv-scanner.toml", "tools/sbom/pins.json", "MODULE.bazel",
        "MODULE.bazel.lock", "tools/sbom/debian_sources.tsv", "tools/bazel",
        "tools/sbom/toolchain_files.txt", "debs",
        "tools/sbom/testdata/seeded_vulnerable.cdx.json"}) {
    std::string path = absl::StrCat(root_, "/", name);
    ASSERT_OK_AND_ASSIGN(std::string text, ScriptReadFile(path));
    ASSERT_THAT(syscalls::unlink(path), IsOk());
    ASSERT_OK_AND_ASSIGN(ScriptOutcome run, RunOsv());
    EXPECT_EQ(run.exit_code, 1);
    EXPECT_THAT(run.output, HasSubstr(name));
    ASSERT_THAT(ScriptWriteFile(path, text), IsOk());
  }
  using Case = std::pair<std::string_view, std::string_view>;
  for (auto [name, message] :
       {Case("osv-scanner.toml", ""), Case("tools/sbom/pins.json", "pins.json"),
        Case("MODULE.bazel", "does not end"),
        Case("tools/sbom/testdata/seeded_vulnerable.cdx.json",
             "the SBOM has no components")}) {
    std::string path = absl::StrCat(root_, "/", name);
    ASSERT_OK_AND_ASSIGN(std::string text, ScriptReadFile(path));
    ASSERT_THAT(ScriptWriteFile(path, "f("), IsOk());
    ASSERT_OK_AND_ASSIGN(ScriptOutcome run, RunOsv());
    EXPECT_EQ(run.exit_code, 1) << name;
    EXPECT_THAT(run.output, HasSubstr(message));
    ASSERT_THAT(ScriptWriteFile(path, text), IsOk());
  }
  EXPECT_THAT(ListDirectory(root_), IsOkAndHolds(Not(Contains("out"))));
}

TEST_F(SbomToolTest, OsvStopsAtABadIgnore) {
  ASSERT_THAT(ScriptWriteFile(absl::StrCat(root_, "/osv-scanner.toml"),
                              "[[IgnoredVulns]]\nid = \"CVE-1\"\n"
                              "ignoreUntil = 2020-01-01\nreason = \"r\"\n"),
              IsOk());
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run, RunOsv());
  EXPECT_EQ(run.exit_code, 1);
  EXPECT_THAT(run.output, HasSubstr("osv-scanner.toml:\n"
                                    "CVE-1: ignore expired on 2020-01-01"));
}

// The inputs of `sbom generate`, by flag, in the checkout.
constexpr std::pair<std::string_view, std::string_view> kInputs[] = {
    {"module", "MODULE.bazel"},
    {"lock", "MODULE.bazel.lock"},
    {"graph", "graph"},
    {"debs-lock", "debs"},
    {"debian-sources", "tools/sbom/debian_sources.tsv"},
    {"bazel-launcher", "tools/bazel"},
    {"toolchain-files", "tools/sbom/toolchain_files.txt"},
    {"pins", "tools/sbom/pins.json"}};

std::vector<std::string> GenerateArguments(std::string_view root,
                                           std::string_view out) {
  std::vector<std::string> args = {"generate", absl::StrCat("--out-dir=", out)};
  for (auto [flag, path] : kInputs) {
    args.push_back(absl::StrCat("--", flag, "=", root, "/", path));
  }
  return args;
}

TEST_F(SbomToolTest, GenerateStopsAtAFileItCannotRead) {
  ASSERT_OK_AND_ASSIGN(std::string out, ScriptNewDirectory("refused"));
  std::vector<std::string> args = GenerateArguments(root_, out);
  ASSERT_OK_AND_ASSIGN(std::string graph,
                       ScriptReadFile(ScriptPathFromEnv("GRAPH")));
  ASSERT_THAT(ScriptWriteFile(absl::StrCat(root_, "/graph"), graph), IsOk());
  for (auto [flag, name] : kInputs) {
    std::string path = absl::StrCat(root_, "/", name);
    ASSERT_OK_AND_ASSIGN(std::string text, ScriptReadFile(path));
    ASSERT_THAT(syscalls::unlink(path), IsOk());
    ASSERT_OK_AND_ASSIGN(ScriptOutcome run, Run(args));
    EXPECT_EQ(run.exit_code, 1);
    EXPECT_THAT(run.output, HasSubstr(name));
    ASSERT_THAT(ScriptWriteFile(path, text), IsOk());
  }
  std::string pins = absl::StrCat(root_, "/tools/sbom/pins.json");
  ASSERT_OK_AND_ASSIGN(std::string json, ScriptReadFile(pins));
  ASSERT_THAT(ScriptWriteFile(pins, "f("), IsOk());
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run, Run(args));
  EXPECT_EQ(run.exit_code, 1);
  EXPECT_THAT(run.output, HasSubstr("pins.json is not JSON"));
  ASSERT_THAT(ScriptWriteFile(pins, json), IsOk());

  std::string path = absl::StrCat(root_, "/tools/sbom/debian_sources.tsv");
  ASSERT_OK_AND_ASSIGN(std::string sources, ScriptReadFile(path));
  ASSERT_THAT(ScriptWriteFile(path, absl::StrReplaceAll(
                                        sources, {{"\tglibc\t", "\t\xff\t"}})),
              IsOk());
  ASSERT_OK_AND_ASSIGN(run, Run(args));
  EXPECT_EQ(run.exit_code, 1);
  EXPECT_THAT(run.output, HasSubstr("not UTF-8"));
  EXPECT_THAT(ListDirectory(out), IsOkAndHolds(IsEmpty()));
}

TEST_F(SbomToolTest, GenerateChecksThePinsAgainstTheGraph) {
  ASSERT_OK_AND_ASSIGN(std::string out, ScriptNewDirectory("generated"));
  std::string graph = absl::StrCat(root_, "/graph");
  std::vector<std::string> args = GenerateArguments(root_, out);
  ASSERT_THAT(ScriptWriteFile(graph, "@@unknown+//:x\n"), IsOk());
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run, Run(args));
  EXPECT_EQ(run.exit_code, 1);
  EXPECT_THAT(run.output, HasSubstr("unknown+ is linked into the dcfs"));
  EXPECT_THAT(ListDirectory(out), IsOkAndHolds(IsEmpty()));

  ASSERT_OK_AND_ASSIGN(std::string linked,
                       ScriptReadFile(ScriptPathFromEnv("GRAPH")));
  ASSERT_THAT(ScriptWriteFile(graph, linked), IsOk());
  ASSERT_OK_AND_ASSIGN(run, Run(args));
  EXPECT_EQ(run.exit_code, 0) << run.output;
  EXPECT_THAT(
      ListDirectory(out),
      IsOkAndHolds(ElementsAre("shipped-debs.cdx.json", "shipped.cdx.json",
                               "testonly.cdx.json")));
}

TEST_F(SbomToolTest, AWrongCommandLineIsRefused) {
  using Case = std::pair<std::vector<std::string>, std::string_view>;
  for (const auto &[args, message] :
       {Case({}, "usage: sbom generate|osv"),
        Case({"scan"}, "usage: sbom generate|osv"),
        Case({"generate"}, "--module is needed"),
        Case({"osv", "--root"}, "not understood: --root"),
        Case({"osv", "root=x"}, "not understood: root=x"),
        Case({"osv", "--root=x", "--root=y"}, "not understood: --root=y"),
        Case({"osv", "--root=x"}, "--out-dir is needed"),
        Case({"osv", "--root=x", "--out-dir=y", "--z=1"},
             "the flags are --root, --out-dir")}) {
    ASSERT_OK_AND_ASSIGN(ScriptOutcome run, Run(args));
    EXPECT_EQ(run.exit_code, 1);
    EXPECT_THAT(run.output, HasSubstr(message));
  }
}

}  // namespace
}  // namespace dcfs
