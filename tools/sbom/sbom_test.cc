// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Every pin of the tree has an entry in the SBOMs, what the binary links is in
// the shipped one, and a refusal says what to do: an author acts on it.
#include "tools/sbom/sbom.h"

#include <cstddef>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "re2/re2.h"
#include "tools/module_file.h"
#include "tools/sbom/pins.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::EndsWith;
using ::testing::Eq;
using ::testing::Field;
using ::testing::Ge;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::IsSupersetOf;
using ::testing::MatchesRegex;
using ::testing::Not;
using ::testing::Pair;
using ::testing::SizeIs;
using ::testing::StartsWith;
using ::testing::UnorderedElementsAreArray;

auto Refuses(std::string_view message) {
  return StatusIs(absl::StatusCode::kInvalidArgument, Eq(message));
}

auto RefusesWith(std::string_view part) {
  return StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr(part));
}

auto Purl(const auto &matcher) {
  return Field("purl", &SbomComponent::purl, matcher);
}

// The tree's own pins.
class PinsTest : public testing::Test {
 protected:
  void SetUp() override {
    using Input = std::pair<std::string *, std::string_view>;
    for (auto [text, variable] : {Input(&files_.module, "MODULE"),
                                  {&files_.lock, "LOCK"},
                                  {&files_.debs, "DEBS"},
                                  {&files_.sources, "SOURCES"},
                                  {&files_.bazel_launcher, "BAZEL_LAUNCHER"},
                                  {&files_.toolchain, "TOOLCHAIN_FILES"},
                                  {&graph_, "GRAPH"}}) {
      ASSERT_OK_AND_ASSIGN(*text, ReadFileToString(RequiredVariable(variable)));
    }
    ASSERT_OK_AND_ASSIGN(std::string json,
                         ReadFileToString(RequiredVariable("PINS")));
    ASSERT_OK_AND_ASSIGN(pins_, ParsePins(json));
  }

  absl::StatusOr<SbomPair> Make() const {
    return MakeSboms(files_, pins_, graph_);
  }

  // The packages of `sbom` that are Debian's, or those that are not.
  static std::vector<SbomComponent> Components(const Sbom &sbom, bool debian) {
    std::vector<SbomComponent> components;
    absl::c_copy_if(sbom.components, std::back_inserter(components),
                    [&](const SbomComponent &component) {
                      return component.IsDebian() == debian;
                    });
    return components;
  }

  PinFiles files_;
  std::string graph_;
  Pins pins_;
};

TEST_F(PinsTest, EveryPinHasAnEntry) {
  ASSERT_OK_AND_ASSIGN(SbomPair sboms, Make());
  absl::btree_set<std::string> covered = CoveredPins(sboms.shipped);
  covered.merge(CoveredPins(sboms.testonly));
  // Read without ParseModuleFile, so that a call it missed is missed here.
  std::vector<std::string> expected = {"script:bazelisk"};
  auto count = [&](std::string_view pattern, std::string_view label) {
    RE2 expression(pattern);
    std::string_view rest = files_.module;
    std::string name;
    size_t found = 0;
    while (RE2::FindAndConsume(&rest, expression, &name)) {
      expected.push_back(absl::StrCat(label, name));
      ++found;
    }
    return found;
  };
  EXPECT_THAT(
      count(R"re((?m)^bazel_dep\(\s*name\s*=\s*"([^"]+)")re", "bazel_dep:"),
      Ge(10));
  EXPECT_THAT(
      count(R"re((?m)^http_(?:archive|file)\(\s*name\s*=\s*"([^"]+)")re",
            "repository:"),
      Ge(5));
  for (std::string_view line :
       absl::StrSplit(files_.debs, '\n', absl::SkipWhitespace())) {
    expected.push_back(absl::StrCat("deb:", line.substr(0, line.find('_'))));
  }
  EXPECT_THAT(covered, IsSupersetOf(expected));
}

TEST_F(PinsTest, NoEntryIsOfAPinThatIsGone) {
  ASSERT_OK_AND_ASSIGN(std::vector<ModuleCall> calls,
                       ParseModuleFile(files_.module));
  absl::btree_set<std::string> modules;
  absl::btree_set<std::string> repositories;
  for (const ModuleCall &call : calls) {
    if (call.function == "bazel_dep") modules.insert(call.Text("name"));
    if (call.function == "http_archive" || call.function == "http_file") {
      repositories.insert(call.Text("name"));
    }
  }
  for (const auto &[name, pin] : pins_.bazel_dep) {
    EXPECT_THAT(modules, Contains(name));
  }
  for (const auto &[name, pin] : pins_.repository) {
    EXPECT_THAT(repositories, Contains(name));
  }
}

TEST_F(PinsTest, ADebianPackageHasThePurlThatOsvMatches) {
  constexpr size_t kLeastPackages = 91;
  ASSERT_OK_AND_ASSIGN(SbomPair sboms, Make());
  std::vector<SbomComponent> debs = Components(sboms.testonly, true);
  EXPECT_THAT(debs, SizeIs(Ge(kLeastPackages)));
  for (const SbomComponent &deb : debs) {
    // Regexp of no colon after the first, that of `pkg:`.
    EXPECT_THAT(deb.purl, AllOf(MatchesRegex("pkg:deb/debian/[^:]*"),
                                EndsWith("?distro=trixie")));
  }
  // A binary package is listed under its source package's name.
  for (std::string_view source : {"glibc", "linux", "gcc-14", "zlib"}) {
    EXPECT_THAT(debs, Contains(Purl(StartsWith(
                          absl::StrCat("pkg:deb/debian/", source, "@")))));
  }
  EXPECT_THAT(debs, Not(Contains(Purl(StartsWith("pkg:deb/debian/libc6@")))));
}

TEST_F(PinsTest, VersionsComeFromThePins) {
  ASSERT_OK_AND_ASSIGN(SbomPair sboms, Make());
  EXPECT_THAT(sboms.testonly.components,
              AllOf(Contains(Purl("pkg:github/nektos/act@0.2.89")),
                    Contains(Purl("pkg:github/tlaplus/tlaplus@1.7.4"))));
}

// libhandle is built from the archive into t_immutable, which runs next to the
// guest's Debian xfsprogs: a new snapshot that moves one must move the other.
TEST_F(PinsTest, TheXfsprogsArchiveIsTheGuestsVersion) {
  std::string guest;
  ASSERT_TRUE(RE2::PartialMatch(
      files_.sources, R"((?m)^xfsprogs\t[^\t]*\t[^\t]*\t([^\t-]+)-)", &guest));
  ASSERT_OK_AND_ASSIGN(SbomPair sboms, Make());
  std::vector<std::string> archives;
  for (const SbomComponent &component : sboms.testonly.components) {
    if (component.purl.starts_with("pkg:generic/xfsprogs@")) {
      archives.push_back(component.version);
    }
  }
  EXPECT_THAT(archives, ElementsAre(guest));
}

TEST_F(PinsTest, AnEntrySaysWhetherOsvCanMatchIt) {
  ASSERT_OK_AND_ASSIGN(SbomPair sboms, Make());
  for (const SbomComponent &component : sboms.testonly.components) {
    EXPECT_EQ(component.Property("dcfs:osv-matchable"),
              component.IsDebian() ? "true" : "false")
        << component.purl;
  }
}

TEST_F(PinsTest, ANewPinWithoutAnEntryIsRefused) {
  std::string module = files_.module;
  absl::StrAppend(&files_.module,
                  "\nhttp_archive(name = \"brand_new\", "
                  "strip_prefix = \"brand_new-1.0\")\n");
  EXPECT_THAT(
      Make(),
      Refuses("repository brand_new: no entry in tools/sbom/pins.json; "
              "fix: add one under \"repository\" (purl, kind, version); "
              "see tools/sbom/README.md"));
  files_.module = absl::StrCat(
      module, "\nhttp_file(name = \"jar\", urls = [\"https://x/1/a.jar\"])\n");
  EXPECT_THAT(Make(), RefusesWith("repository jar: no entry"));
  files_.module =
      absl::StrCat(module, "\nbazel_dep(name = \"new\", version = \"1.0\")\n");
  EXPECT_THAT(Make(),
              Refuses("bazel_dep new: no entry in tools/sbom/pins.json; fix: "
                      "add one under \"bazel_dep\" (purl, kind); see "
                      "tools/sbom/README.md"));
}

TEST_F(PinsTest, AModuleWithoutAVersionIsRefused) {
  absl::StrAppend(&files_.module, "\nbazel_dep(name = \"googletest\")\n");
  EXPECT_THAT(Make(),
              Refuses("bazel_dep googletest has no version in MODULE.bazel"));
}

TEST_F(PinsTest, AnEntryThatWasRemovedIsRefused) {
  Pins pins = pins_;
  pins_.repository.erase("snapraid");
  EXPECT_THAT(Make(), RefusesWith("repository snapraid: no entry"));
  pins_ = pins;
  pins_.script.erase("bazelisk");
  EXPECT_THAT(Make(), Refuses("bazelisk: no entry in tools/sbom/pins.json; "
                              "fix: add one under \"script\" (purl); see "
                              "tools/sbom/README.md"));
}

TEST_F(PinsTest, ADebianPackageWithoutASourceRowIsRefused) {
  std::string debs = files_.debs;
  absl::StrAppend(&files_.debs, "newpkg_1.0-1_amd64.deb 00\n");
  EXPECT_THAT(Make(),
              Refuses("newpkg_1.0-1_amd64.deb: no row in debian_sources.tsv "
                      "(binary package, source package, versions); fix: add a "
                      "row for it to tools/sbom/debian_sources.tsv; see "
                      "tools/sbom/README.md"));
  // Another version of a package needs a row too.
  files_.debs =
      absl::StrCat(debs.substr(0, debs.find('_')), "_99.0-1_amd64.deb 00\n");
  EXPECT_THAT(Make(), RefusesWith("_99.0-1_amd64.deb: no row"));
  files_.debs = "not a package\n";
  EXPECT_THAT(Make(), RefusesWith("not the name of a Debian package's file"));
}

TEST_F(PinsTest, AToolchainPackageWithoutASourceRowIsRefused) {
  files_.toolchain = absl::StrReplaceAll(
      files_.toolchain, {{"\nlibc6-dev_2", "\nlibc6-dev_99.2"}});
  EXPECT_THAT(Make(), RefusesWith("libc6-dev_99.2"));
}

TEST_F(PinsTest, AFileThatCannotBeReadIsRefused) {
  std::string module = std::exchange(files_.module, "f(");
  EXPECT_THAT(Make(), RefusesWith("the call of f does not end"));
  files_.module = module;
  files_.lock = "{}";
  EXPECT_THAT(Make(), RefusesWith("no registryFileHashes"));
}

TEST_F(PinsTest, AVersionRuleThatFindsNoneIsRefused) {
  TestPin &pin = pins_.repository.at("snapraid");
  pin.version = "url:/no/([0-9]+)/such";
  EXPECT_THAT(Make(), RefusesWith("snapraid: url:/no/([0-9]+)/such matches "
                                  "none of https://"));
  for (std::string_view no_rule : {"url:/no/group", "url:("}) {
    pin.version = no_rule;
    EXPECT_THAT(Make(), RefusesWith("is no regular expression with one group"));
  }
  pin.version = "";
  EXPECT_THAT(Make(), RefusesWith("snapraid: unknown version rule ''"));
  pin.version = "strip_prefix";
  files_.module =
      absl::StrReplaceAll(files_.module, {{"\"snapraid-", "\"snapraid"}});
  EXPECT_THAT(Make(), RefusesWith("snapraid: no version in strip_prefix"));
}

TEST_F(PinsTest, BazeliskNeedsItsVersion) {
  files_.bazel_launcher = "BAZELISK_VERSION=\n";
  EXPECT_THAT(Make(), RefusesWith("BAZELISK_VERSION not found"));
}

// ---- The shipped document ----

// Guards the graph file: with an empty one the checks below would say nothing.
TEST_F(PinsTest, TheGraphListsWhatIsLinkedAndNothingOfTheTests) {
  absl::btree_set<std::string> linked = ExternalRepositories(graph_);
  EXPECT_THAT(linked, IsSupersetOf({"abseil-cpp+", "sqlite3+", "gloop+",
                                    "+http_archive+siphash"}));
  for (std::string_view test_only :
       {"googletest+", "google_benchmark+", "snapraid", "tla2tools", "act",
        "rules_python+"}) {
    EXPECT_THAT(linked, Not(Contains(test_only)));
  }
  graph_ = "//dcfs:main\n";
  EXPECT_THAT(Make(), RefusesWith("lists no external repository"));
}

TEST_F(PinsTest, WhatIsLinkedIsShippedAndNothingElse) {
  std::vector<std::string> expected;
  for (const auto &[name, pin] : pins_.toolchain_runtime) {
    expected.push_back(name);
  }
  for (const std::string &repository : ExternalRepositories(graph_)) {
    if (pins_.build_only.contains(repository)) continue;
    std::string_view name = absl::StripSuffix(repository, "+");
    absl::ConsumePrefix(&name, "+http_archive+");
    expected.push_back(pins_.shipped.at(name).name);
  }
  ASSERT_OK_AND_ASSIGN(SbomPair sboms, Make());
  std::vector<std::string> names;
  for (const SbomComponent &component : Components(sboms.shipped, false)) {
    names.push_back(component.name);
  }
  EXPECT_THAT(names, UnorderedElementsAreArray(expected));

  absl::btree_set<std::string> testonly = CoveredPins(sboms.testonly);
  for (const std::string &pin : CoveredPins(sboms.shipped)) {
    EXPECT_THAT(testonly, Not(Contains(pin)));
  }
  for (const SbomComponent &component : sboms.shipped.components) {
    EXPECT_EQ(component.Property("dcfs:scope"), "shipped") << component.name;
  }
}

TEST_F(PinsTest, AShippedEntryHasACommitAndAGithubPurl) {
  ASSERT_OK_AND_ASSIGN(SbomPair sboms, Make());
  for (const SbomComponent &component : Components(sboms.shipped, false)) {
    std::string commit(component.Property("dcfs:commit"));
    EXPECT_THAT(commit, MatchesRegex("[0-9a-f]{40}"));
    EXPECT_THAT(component.purl, MatchesRegex(absl::StrCat(
                                    "pkg:github/[^/@]+/[^/@]+@", commit)));
    EXPECT_THAT(component.repository, StartsWith("https://github.com/"));
    // SipHash's archive, bedrock, fusewire and ringwork are of commits that no
    // release is.
    EXPECT_EQ(component.Property("dcfs:tag").empty(),
              component.name == "siphash" || component.name == "bedrock" ||
                  component.name == "fusewire" || component.name == "ringwork");
  }
}

TEST_F(PinsTest, ALinkedArchiveIsShippedAtItsOwnCommit) {
  std::string commit = pins_.shipped.at("siphash").commit;
  ASSERT_OK_AND_ASSIGN(SbomPair sboms, Make());
  EXPECT_THAT(
      sboms.shipped.components,
      Contains(Purl(absl::StrCat("pkg:github/veorq/SipHash@", commit))));
  EXPECT_THAT(CoveredPins(sboms.shipped), Contains("repository:siphash"));

  std::string module = files_.module;
  std::string other(commit.size(), '1');
  files_.module = absl::StrReplaceAll(module, {{commit, other}});
  EXPECT_THAT(Make(), RefusesWith(absl::StrCat("siphash: pins.json says "
                                               "version ",
                                               commit, " but MODULE.bazel has ",
                                               other)));
  files_.module = absl::StrReplaceAll(module, {{"\"SipHash-", "\"SipHash"}});
  EXPECT_THAT(Make(), RefusesWith("siphash: no version in strip_prefix"));
  files_.module = absl::StrReplaceAll(module, {{"\"siphash\"", "\"other\""}});
  EXPECT_THAT(Make(),
              Refuses("siphash: MODULE.bazel has no such http_archive; fix: "
                      "remove its entry from tools/sbom/pins.json; see "
                      "tools/sbom/README.md"));
}

// libc++, libc++abi, libunwind and compiler-rt's builtins are in every binary:
// llvm-project, the release that bedrock's toolchain fetches.
TEST_F(PinsTest, TheToolchainsStaticRuntimeIsShipped) {
  ASSERT_OK_AND_ASSIGN(SbomPair sboms, Make());
  EXPECT_THAT(
      sboms.shipped.components,
      Contains(
          AllOf(Field("name", &SbomComponent::name, "llvm-project"),
                Field("version", &SbomComponent::version, "23.1.8"),
                Purl(HasSubstr("8bd1f7f0e77138b8a5a310dd1d74e74510aa32a3")))));
  std::string toolchain = files_.toolchain;
  files_.toolchain =
      absl::StrReplaceAll(toolchain, {{"\nLLVM-23.1.8-", "\nLLVM-23.1.9-"}});
  EXPECT_THAT(Make(), RefusesWith("llvm-project: pins.json says version 23.1.8 "
                                  "but MODULE.bazel.lock resolved 23.1.9"));
  files_.toolchain = absl::StrReplaceAll(toolchain, {{"\nLLVM-", "\nllvm-"}});
  EXPECT_THAT(Make(), RefusesWith("toolchain_files.txt has no LLVM release"));
}

// The binary links glibc dynamically, but a link takes the startfiles Scrt1.o,
// crti.o and crtn.o of libc6-dev (//tools:sysroot_objects_test).
TEST_F(PinsTest, TheStartfilesGlibcIsTheOnlyShippedDebianPackage) {
  ASSERT_OK_AND_ASSIGN(SbomPair sboms, Make());
  std::vector<SbomComponent> debs = Components(sboms.shipped, true);
  ASSERT_THAT(debs, SizeIs(1));
  EXPECT_THAT(debs[0].purl,
              MatchesRegex("pkg:deb/debian/glibc@2\\.41-[0-9.]+\\+deb13u[0-9]+"
                           "\\?distro=trixie"));
  EXPECT_THAT(debs[0].Property("dcfs:scope-note"),
              AllOf(HasSubstr("Scrt1.o"), HasSubstr("crti.o"),
                    HasSubstr("crtn.o"), HasSubstr("dynamic")));
  // The rootfs's own glibc stays with the tests.
  EXPECT_THAT(CoveredPins(sboms.testonly),
              AllOf(Contains("deb:libc6"), Not(Contains("deb:libc6-dev"))));
}

TEST_F(PinsTest, AShippedPackageThatTheGuestsHaveTooIsListedOnce) {
  std::string line;
  ASSERT_TRUE(RE2::PartialMatch(ToolchainDebs(files_.toolchain),
                                "(?m)^(libc6-dev_.*)$", &line));
  absl::StrAppend(&files_.debs, line, "\n");
  ASSERT_OK_AND_ASSIGN(SbomPair sboms, Make());
  EXPECT_THAT(CoveredPins(sboms.shipped), Contains("deb:libc6-dev"));
  EXPECT_THAT(CoveredPins(sboms.testonly), Not(Contains("deb:libc6-dev")));
}

// The guests run one version of each source package, whichever of bedrock's
// sets has it. The list itself is what Make() reads.
TEST_F(PinsTest, TwoVersionsOfAPackageOfTheGuestsAreRefused) {
  absl::StrAppend(&files_.debs,
                  "liba_1-1_amd64.deb 00\nliba-dev_1-2_all.deb 0\n");
  absl::StrAppend(&files_.sources, "liba\ta\t1-1\t1-1\ttrixie\n",
                  "liba-dev\ta\t1-2\t1-2\ttrixie\n");
  EXPECT_THAT(Make(), RefusesWith("the guests' packages have a at 2 versions, "
                                  "1-1 and 1-2"));
}

TEST_F(PinsTest, AShippedPackageTheToolchainDoesNotHaveIsRefused) {
  pins_.shipped_debs = {{"libnotthere-dev", "x"}};
  EXPECT_THAT(
      Make(),
      Refuses("pins.json lists libnotthere-dev as a shipped Debian package but "
              "tools/sbom/toolchain_files.txt has none; fix: delete "
              "it from shipped_debs in tools/sbom/pins.json; see "
              "tools/sbom/README.md"));
}

TEST_F(PinsTest, WithoutAGraphEveryShippedPinIsUsed) {
  ASSERT_OK_AND_ASSIGN(SbomPair with, Make());
  ASSERT_OK_AND_ASSIGN(SbomPair without,
                       MakeSboms(files_, pins_, std::nullopt));
  ASSERT_OK_AND_ASSIGN(std::string expected, FormatSbom(with.shipped));
  EXPECT_THAT(FormatSbom(without.shipped), IsOkAndHolds(expected));
}

TEST_F(PinsTest, ALinkedRepositoryWithoutAnEntryIsRefused) {
  absl::StrAppend(&graph_, "@@brand_new+//lib:thing\n");
  EXPECT_THAT(Make(),
              Refuses("brand_new+ is linked into the dcfs binaries but has no "
                      "entry under 'shipped' (or 'build_only') in "
                      "tools/sbom/pins.json; fix: add it under 'shipped' or "
                      "'build_only' there; see tools/sbom/README.md"));
}

TEST_F(PinsTest, AShippedEntryThatNothingLinksIsRefused) {
  RE2::GlobalReplace(&graph_, "(?m)^@@gloop\\+.*\n", "");
  EXPECT_THAT(Make(),
              Refuses("gloop is listed in tools/sbom/pins.json but "
                      "//dcfs:linked_deps does not link it; fix: remove its "
                      "entry from tools/sbom/pins.json; see "
                      "tools/sbom/README.md"));
}

TEST_F(PinsTest, AShippedModuleAmongTheTestsIsRefused) {
  pins_.bazel_dep["gloop"] = {
      .purl = "pkg:github/abseil/gloop", .kind = "code", .version = ""};
  EXPECT_THAT(Make(), Refuses("gloop is shipped: remove it from 'bazel_dep' in "
                              "tools/sbom/pins.json; fix: delete that "
                              "bazel_dep entry; see tools/sbom/README.md"));
}

TEST_F(PinsTest, AShippedPinIsTheVersionBazelSelected) {
  std::string source = absl::StrCat(
      "/gloop/", pins_.shipped.at("gloop").version, "/source.json");
  std::string lock = files_.lock;
  files_.lock =
      absl::StrReplaceAll(lock, {{source, "/gloop/another/source.json"}});
  EXPECT_THAT(Make(), RefusesWith("but MODULE.bazel.lock resolved another"));
  files_.lock = absl::StrReplaceAll(lock, {{source, "/gloop/x/other.json"}});
  EXPECT_THAT(Make(), RefusesWith("gloop: not selected in MODULE.bazel.lock"));
}

TEST_F(PinsTest, AShippedPinThatOsvCouldNotMatchIsRefused) {
  ShippedPin good = pins_.shipped.at("gloop");
  ShippedPin &pin = pins_.shipped.at("gloop");
  pin.commit = "20260708.rc1";
  EXPECT_THAT(Make(), RefusesWith("gloop: commit '20260708.rc1' is not"));
  pin = good;
  pin.repo = "https://example.com/abseil/gloop";
  EXPECT_THAT(Make(), RefusesWith("is not a github.com URL"));
  pin = good;
  pin.osv = "maybe";
  EXPECT_THAT(Make(), RefusesWith("osv must be 'records' or 'no-records'"));
}

// ---- The files ----

TEST_F(PinsTest, ASbomIsReadAsItWasWritten) {
  ASSERT_OK_AND_ASSIGN(SbomPair sboms, Make());
  for (const Sbom &sbom : {sboms.shipped, sboms.testonly}) {
    ASSERT_OK_AND_ASSIGN(std::string text, FormatSbom(sbom));
    ASSERT_OK_AND_ASSIGN(Sbom read, ParseSbom(text));
    EXPECT_EQ(read.name, sbom.name);
    ASSERT_THAT(read.components, SizeIs(sbom.components.size()));
    EXPECT_THAT(FormatSbom(read), IsOkAndHolds(text));
  }
}

TEST(FormatSbomTest, WritesCycloneDx) {
  Sbom sbom{.name = "n",
            .components = {{.name = "a \"b\"",
                            .version = "1",
                            .purl = "p",
                            .repository = "https://r",
                            .properties = {{"k", "v"}, {"l", "w"}}},
                           {.name = "c",
                            .version = "2",
                            .purl = "q",
                            .repository = "",
                            .properties = {{"k", "v"}}}}};
  EXPECT_THAT(FormatSbom(sbom), IsOkAndHolds(R"({
  "bomFormat": "CycloneDX",
  "components": [
    {
      "externalReferences": [
        {
          "type": "vcs",
          "url": "https://r"
        }
      ],
      "name": "a \"b\"",
      "properties": [
        {
          "name": "k",
          "value": "v"
        },
        {
          "name": "l",
          "value": "w"
        }
      ],
      "purl": "p",
      "type": "library",
      "version": "1"
    },
    {
      "name": "c",
      "properties": [
        {
          "name": "k",
          "value": "v"
        }
      ],
      "purl": "q",
      "type": "library",
      "version": "2"
    }
  ],
  "metadata": {
    "component": {
      "name": "n",
      "type": "application"
    }
  },
  "specVersion": "1.5",
  "version": 1
}
)"));
  SbomComponent &component = sbom.components[0];
  for (std::string *text :
       {&sbom.name, &component.name, &component.version, &component.purl,
        &component.repository, &component.properties[0].first,
        &component.properties[0].second}) {
    std::string good = std::exchange(*text, "\xff");
    EXPECT_THAT(FormatSbom(sbom), RefusesWith("not UTF-8")) << good;
    *text = good;
  }
}

TEST(SbomComponentTest, APropertyThatIsNotThereIsEmpty) {
  EXPECT_EQ(SbomComponent{}.Property("dcfs:commit"), "");
}

TEST(ToolchainDebsTest, AreTheDebianPackagesOfTheList) {
  EXPECT_EQ(ToolchainDebs("# a.deb\na.deb 00\nLLVM-1.tar.xz 11\nb.deb 22\n"),
            "a.deb 00\nb.deb 22\n");
}

// The list is a copy, for the readers of a source tree alone.
TEST(ToolchainFilesTest, AreTheDownloadsOfBedrocksToolchain) {
  ASSERT_OK_AND_ASSIGN(std::string toolchain,
                       ReadFileToString(RequiredVariable("TOOLCHAIN")));
  // Each is `"URL": "SHA256"`, or a list that begins with the hash, but the
  // release, whose hash and URL are arguments of their own.
  std::string hash;
  ASSERT_TRUE(RE2::PartialMatch(toolchain,
                                R"re(\n +sha256 = "([0-9a-f]{64})")re", &hash));
  RE2 url(R"re("https://[^"]*/([^"/]+)"(?:: \[?\s*"([0-9a-f]{64})")?)re");
  std::vector<std::string> downloads;
  std::string_view rest = toolchain;
  std::string own;
  for (std::string name; RE2::FindAndConsume(&rest, url, &name, &own);) {
    downloads.push_back(absl::StrCat(name, " ", own.empty() ? hash : own));
  }
  ASSERT_THAT(downloads, Not(IsEmpty()));
  ASSERT_OK_AND_ASSIGN(std::string list,
                       ReadFileToString(RequiredVariable("TOOLCHAIN_FILES")));
  std::vector<std::string> listed;
  for (std::string_view line : absl::StrSplit(list, '\n', absl::SkipEmpty())) {
    if (!absl::StartsWith(line, "#")) listed.emplace_back(line);
  }
  EXPECT_EQ(listed, downloads);
}

TEST(ParseSbomTest, APartThatLacksAFieldIsRefused) {
  EXPECT_THAT(ParseSbom("{"), RefusesWith("the SBOM has no components"));
  EXPECT_THAT(ParseSbom("{}"), RefusesWith("the SBOM has no components"));
  using Case = std::pair<std::string_view, std::string_view>;
  for (auto [component, field] :
       {Case(R"("version": "1", "purl": "p")", "name"),
        Case(R"("name": "x", "purl": "p")", "version"),
        Case(R"("name": "x", "version": "1")", "purl"),
        Case(R"("name": "x", "version": "1", "purl": "p",
                "properties": [{"value": "v"}])",
             "name"),
        Case(R"("name": "x", "version": "1", "purl": "p",
                "properties": [{"name": "k"}])",
             "value")}) {
    EXPECT_THAT(
        ParseSbom(absl::StrCat("{\"components\": [{", component, "}]}")),
        RefusesWith(absl::StrCat("a part of the SBOM has no '", field, "'")))
        << component;
  }
  // The seeded fixture of the scan has none.
  ASSERT_OK_AND_ASSIGN(Sbom sbom, ParseSbom(R"({"components": [
      {"name": "x", "version": "1", "purl": "p"}]})"));
  ASSERT_THAT(sbom.components, SizeIs(1));
  EXPECT_THAT(sbom.components[0].properties, IsEmpty());
}

TEST(SelectedVersionsTest, AreThoseWithASource) {
  EXPECT_THAT(SelectedVersions(R"({"registryFileHashes": {
        "https://r/modules/a/1.0/MODULE.bazel": "0",
        "https://r/modules/a/1.1/MODULE.bazel": "0",
        "https://r/modules/a/1.1/source.json": "0"}})"),
              IsOkAndHolds(ElementsAre(Pair("a", "1.1"))));
  EXPECT_THAT(SelectedVersions(R"({"registryFileHashes": {
                "https://r/modules/a/1.0/source.json": "0",
                "https://r/modules/a/1.1/source.json": "0"}})"),
              Refuses("a: two selected versions in MODULE.bazel.lock"));
  EXPECT_THAT(SelectedVersions("{}"), RefusesWith("no registryFileHashes"));
  EXPECT_THAT(SelectedVersions("no JSON"),
              RefusesWith("no registryFileHashes"));
}

TEST(ReadDebianPackagesTest, ThePackageIsFoundWithAndWithoutItsEpoch) {
  constexpr std::string_view kSources =
      "# binary\tsource\tversion\tsource version\n"
      "a\tsrc\t1:2.0-1\t1:2.0-1\ttrixie\nb\tsrc\t3\t1:2.0-1\n";
  ASSERT_OK_AND_ASSIGN(
      std::vector<DebianPackage> packages,
      ReadDebianPackages("a_1%3a2.0-1_amd64.deb 00\n\nb_3_all.deb -\n",
                         kSources));
  EXPECT_THAT(packages, ElementsAre(DebianPackage{.binary = "a",
                                                  .source = "src",
                                                  .source_version = "1:2.0-1",
                                                  .release = "trixie"},
                                    DebianPackage{.binary = "b",
                                                  .source = "src",
                                                  .source_version = "1:2.0-1",
                                                  .release = "bookworm"}));
  EXPECT_THAT(ReadDebianPackages("a_2.0-1_amd64.deb", kSources),
              IsOkAndHolds(ElementsAre(packages[0])));
  EXPECT_THAT(ReadDebianPackages("a_1_all.deb", "a\tsrc\n"),
              RefusesWith("a row of fewer than four fields: a\tsrc"));
  for (std::string DebianPackage::*field :
       {&DebianPackage::binary, &DebianPackage::source,
        &DebianPackage::source_version, &DebianPackage::release}) {
    DebianPackage other = packages[0];
    other.*field = "x";
    EXPECT_NE(other, packages[0]);
  }
}

TEST(ParsePinsTest, AnEntryThatLacksAFieldIsRefused) {
  constexpr std::string_view kSections =
      R"("build_only": {}, "shipped_debs": {}, "bazel_dep": {},
         "repository": {}, "script": {}, "toolchain_runtime": {})";
  constexpr std::string_view kShipped =
      R"("version": "1", "repo": "r", "tag": "t", "commit": "c", "osv": "o")";
  EXPECT_THAT(ParsePins("{"), RefusesWith("pins.json is not JSON"));
  EXPECT_THAT(ParsePins("[]"), Refuses("pins.json has no section 'shipped'"));
  for (std::string_view field : {"version", "repo", "tag", "commit", "osv"}) {
    std::string entry = absl::StrReplaceAll(
        kShipped, {{absl::StrCat("\"", field, "\""), "\"other\""}});
    EXPECT_THAT(ParsePins(absl::StrCat(R"({"shipped": {"a": {)", entry, "}}, ",
                                       kSections, "}")),
                Refuses("pins.json: a in 'shipped' needs version, repo, tag, "
                        "commit and osv"))
        << field;
  }
  // Only an http_archive may have no tag.
  constexpr std::string_view kNoTag =
      R"("version": "1", "repo": "r", "commit": "c", "osv": "o")";
  auto archive = [&](std::string_view value) {
    return ParsePins(absl::StrCat(R"({"shipped": {"a": {)", kNoTag,
                                  R"(, "http_archive": )", value, "}}, ",
                                  kSections, "}"));
  };
  ASSERT_OK_AND_ASSIGN(Pins pins, archive("true"));
  EXPECT_TRUE(pins.shipped.at("a").http_archive);
  EXPECT_THAT(archive("false"), RefusesWith("a in 'shipped' needs version"));
  EXPECT_THAT(archive("1"), Refuses("pins.json: http_archive of a in "
                                    "'shipped' is not true or false"));
  std::string sections;
  for (std::string_view entry : {"", R"("purl": "p")", R"("kind": "k")"}) {
    sections = absl::StrReplaceAll(
        kSections, {{R"("bazel_dep": {})",
                     absl::StrCat(R"("bazel_dep": {"b": {)", entry, "}}")}});
    EXPECT_THAT(ParsePins(absl::StrCat(R"({"shipped": {}, )", sections, "}")),
                Refuses("pins.json: b in 'bazel_dep' needs purl and kind"))
        << entry;
  }
  sections = absl::StrReplaceAll(
      kSections, {{R"("build_only": {})", R"("build_only": {"c": 1})"}});
  EXPECT_THAT(ParsePins(absl::StrCat(R"({"shipped": {}, )", sections, "}")),
              Refuses("pins.json: c in 'build_only' needs a note"));
}

TEST(ParsePinsTest, EverySectionIsNeeded) {
  constexpr std::string_view kSections[] = {
      "shipped", "toolchain_runtime", "shipped_debs", "bazel_dep", "repository",
      "script",  "build_only"};
  for (std::string_view missing : kSections) {
    std::vector<std::string> sections;
    for (std::string_view name : kSections) {
      if (name == missing) continue;
      sections.push_back(absl::StrCat("\"", name, "\": {}"));
    }
    EXPECT_THAT(
        ParsePins(absl::StrCat("{", absl::StrJoin(sections, ", "), "}")),
        Refuses(absl::StrCat("pins.json has no section '", missing, "'")));
  }
}

TEST(ParsePinsTest, AKeyThatIsThereTwiceIsRefused) {
  EXPECT_THAT(ParsePins(R"({"shipped": {}, "shipped": {}})"),
              Refuses("pins.json: the file has 'shipped' twice"));
  EXPECT_THAT(ParsePins(R"({"shipped": {"a": {}, "a": {}}})"),
              Refuses("pins.json: shipped has 'a' twice"));
  EXPECT_THAT(ParsePins(R"({"shipped": {"a": {"tag": "1", "tag": "2"}}})"),
              Refuses("pins.json: a has 'tag' twice"));
}

}  // namespace
}  // namespace dcfs
