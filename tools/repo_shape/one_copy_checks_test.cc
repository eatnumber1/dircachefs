// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/one_copy_checks.h"

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "gmock/gmock.h"
#include "groundrules/refusal_testonly.h"
#include "gtest/gtest.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::StartsWith;

constexpr std::string_view kLibraries = "tools/repo_shape_libraries.txt";
constexpr std::string_view kExceptions = "tools/repo_shape_one_copy.txt";
constexpr std::string_view kShippedDeps = "dcfs/shipped_deps.txt";
constexpr std::string_view kModuleLock = "MODULE.bazel.lock";
constexpr std::string_view kSources = "tools/sbom/debian_sources.tsv";

constexpr std::string_view kModuleText = R"(
bazel_dep(name = "zlib", version = "1.3.2")
http_archive(name = "tcl", url = "https://x/tcl8.6.18-src.tar.gz")
llvm_distribution(
    name = "dcfs_llvm",
    runtime_debs = {
        "https://x/g/libstdc++6_12.2.0-14_amd64.deb": ["00", "lib"],
    },
    sysroot_debs = {
        "https://x/g/libc6_2.41-12_amd64.deb": "00",
        "https://x/g/libc6-dev_2.41-12_amd64.deb": "00",
    },
)
)";

// libc++ and libstdc++ are one library, of which one copy is linked.
constexpr std::string_view kLibraryRows =
    "# known\n"
    "module:zlib | zlib | linked | the tests link it\n"
    "module:sqlite3 | sqlite | linked | dcfs links it\n"
    "repository:tcl | tcl | linked | the Tcl fixture\n"
    "repository:tcl | zlib | linked | its own compat/zlib, bundled\n"
    "toolchain:llvm-project | c++-stdlib | linked | libc++ is static\n"
    "toolchain-deb:gcc-12 | c++-stdlib | outside | it runs clang\n"
    "toolchain-deb:glibc | glibc | linked | the sysroot's libc.a\n"
    "rootfs-deb:* | - | outside | a guest's userland\n";

constexpr std::string_view kException =
    "zlib | module:zlib repository:tcl | F1 | Tcl compiles its own\n";

// A MODULE.bazel.lock that selects `modules`, each `NAME/VERSION`.
std::string LockOf(const std::vector<std::string_view> &modules) {
  return absl::StrCat(
      R"({"registryFileHashes": {)",
      absl::StrJoin(modules, ", ",
                    [](std::string *absl_nonnull out, std::string_view module) {
                      absl::StrAppend(out, R"("https://b/modules/)", module,
                                      R"(/source.json": "h")");
                    }),
      "}}");
}

// The files of a tree that the check passes.
absl::btree_map<std::string, std::string> CleanFiles() {
  absl::btree_map<std::string, std::string> files = {
      {"MODULE.bazel", std::string(kModuleText)},
      {std::string(kModuleLock), LockOf({"zlib/1.3.2", "sqlite3/3.53.4"})},
      {"tools/sbom/pins.json",
       R"({"shipped": {}, "shipped_debs": {}, "bazel_dep": {},
           "repository": {}, "script": {}, "build_only": {},
           "toolchain_runtime": {"llvm-project": {
               "version": "22.1.8", "repo": "r", "tag": "t", "commit": "c",
               "osv": "records"}}})"},
      {std::string(kSources),
       "libstdc++6\tgcc-12\t12.2.0-14\t12.2.0-14\n"
       "libc6\tglibc\t2.41-12\t2.41-12\ttrixie\n"
       "libc6-dev\tglibc\t2.41-12\t2.41-12\ttrixie\n"
       "bash\tbash\t5.2.15-2\t5.2.15-2\n"
       "bash\tbash\t5.2.37-2\t5.2.37-2\n"},
      {std::string(kShippedDeps), "# linked\nsqlite3+\n"},
      {std::string(kLibraries), std::string(kLibraryRows)},
      {std::string(kExceptions), std::string(kException)},
      {"docs/plan/followups/F1.tsv",
       "F1\t2026-11-01\tProduct\tfree text\twhat\topen\n"},
      {"docs/plan/followups/F2.tsv",
       "F2\t2026-11-01\tProduct\tfree text\twhat\tdone: gone\n"},
      {"docs/plan/phases/25-x.md", "# 25.1a No\n\n## 25.160b A step (open)\n"},
      {"docs/plan/phases/old.txt", "## 25.9z A step of no page\n"},
  };
  for (std::string_view lock :
       {"debs", "trixie_guest", "trixie_host", "trixie_python",
        "trixie_xfstests", "trixie_xfstests_build"}) {
    files[absl::StrCat("third_party/debian/", lock, ".lock")] =
        "bash_5.2.15-2_amd64.deb 00\n";
  }
  return files;
}

// What the check says of the clean tree with `changes`.
std::vector<std::string> Found(const SourceTree::Files &changes) {
  SourceTree::Files files = changes;
  for (const auto &[path, text] : CleanFiles()) files.try_emplace(path, text);
  return TextsOfRealRules(OneCopyOfEachLibrary(SourceTree(files)));
}

// The same with `text` behind the text of the file at `path`.
std::vector<std::string> FoundWithMore(std::string_view path,
                                       std::string_view text) {
  return Found(
      {{std::string(path), absl::StrCat(CleanFiles().at(path), text)}});
}

// The same with a row for zlib that `closer` closes.
std::vector<std::string> FoundWithCloser(std::string_view closer) {
  return Found({{std::string(kExceptions),
                 absl::StrCat("zlib | module:zlib repository:tcl | ", closer,
                              " | Tcl compiles its own\n")}});
}

TEST(OneCopyOfEachLibrary, TakesAListedSecondCopyAndOneThatIsNotLinked) {
  EXPECT_THAT(Found({}), IsEmpty());
}

TEST(OneCopyOfEachLibrary, WantsARowForAModuleThatAnOverridePins) {
  constexpr std::string_view kOverride =
      "git_override(module_name = \"mine\", commit = \"c\", remote = "
      "\"r\")\n";
  EXPECT_THAT(FoundWithMore("MODULE.bazel", kOverride),
              ElementsAre(HasSubstr("module:mine")));
  EXPECT_THAT(
      Found({{"MODULE.bazel", absl::StrCat(kModuleText, kOverride)},
             {std::string(kLibraries),
              absl::StrCat(kLibraryRows,
                           "module:mine | mine | linked | dcfs links it\n")}}),
      IsEmpty());
}

TEST(OneCopyOfEachLibrary, CountsARepositoryOfAModuleWithTheModule) {
  EXPECT_THAT(
      FoundWithMore("dcfs/shipped_deps.txt", "sqlite3++http_file+header\n"),
      IsEmpty());
  EXPECT_THAT(
      FoundWithMore("dcfs/shipped_deps.txt", "mystery++http_file+header\n"),
      ElementsAre(HasSubstr("names mystery++http_file+header")));
}

TEST(OneCopyOfEachLibrary, RefusesASecondLinkedCopy) {
  EXPECT_THAT(
      Found({{std::string(kExceptions), "# none\n"}}),
      ElementsAre(AllOf(StartsWith(kLibraries),
                        HasSubstr("gives zlib 2 linked copies (module:zlib, "
                                  "repository:tcl), and no exception"))));
}

TEST(OneCopyOfEachLibrary, RefusesASecondVersionOfAModule) {
  EXPECT_THAT(Found({{std::string(kModuleLock),
                      LockOf({"zlib/1.3.2", "zlib/1.3.1", "sqlite3/3"})}}),
              ElementsAre(AllOf(StartsWith(kModuleLock),
                                HasSubstr("zlib: two selected versions"))));
}

TEST(OneCopyOfEachLibrary, RefusesAThirdCopyThatTheExceptionDoesNotName) {
  EXPECT_THAT(
      Found({{std::string(kModuleLock),
              LockOf({"zlib/1.3.2", "sqlite3/3.53.4", "zlib-ng/2.0.7"})},
             {std::string(kLibraries),
              absl::StrCat(kLibraryRows,
                           "module:zlib-ng | zlib | linked | "
                           "the LLVM overlay's\n")}}),
      ElementsAre(
          AllOf(StartsWith(kExceptions),
                HasSubstr("lists zlib with module:zlib repository:tcl, but its "
                          "linked providers are module:zlib module:zlib-ng "
                          "repository:tcl"))));
}

TEST(OneCopyOfEachLibrary, RefusesAPinWithoutARow) {
  EXPECT_THAT(Found({{std::string(kModuleLock),
                      LockOf({"zlib/1", "sqlite3/3", "newlib/1.0"})}}),
              ElementsAre(HasSubstr("has no row for module:newlib;")));
  for (std::string_view call :
       {"http_archive(name = 'new')\n", "http_file(name = 'new')\n",
        "llvm_configure(name = 'new', targets = ['X86'])\n",
        "empty_libraries(name = 'new', libraries = ['z'])\n"}) {
    EXPECT_THAT(FoundWithMore("MODULE.bazel", call),
                ElementsAre(HasSubstr("has no row for repository:new;")))
        << call;
  }
  EXPECT_THAT(
      FoundWithMore(
          "MODULE.bazel",
          "llvm_distribution(runtime_debs = {'https://x/bash_5.2.15-2_a.deb':"
          " '0'})\n"),
      ElementsAre(HasSubstr("has no row for toolchain-deb:bash;")));
  EXPECT_THAT(Found({{"tools/sbom/pins.json",
                      R"({"shipped": {}, "shipped_debs": {}, "bazel_dep": {},
                          "repository": {}, "script": {}, "build_only": {},
                          "toolchain_runtime": {
                            "extra": {"version": "1", "repo": "r", "tag": "t",
                              "commit": "c", "osv": "records"},
                            "llvm-project": {"version": "1", "repo": "r",
                              "tag": "t", "commit": "c", "osv": "records"}}
                         })"}}),
              ElementsAre(HasSubstr("has no row for toolchain:extra;")));
}

TEST(OneCopyOfEachLibrary, TakesAnOverlayAndAStubThatSupplyNothing) {
  std::string module = absl::StrCat(
      kModuleText,
      "llvm_configure(name = 'llvm')\nempty_libraries(name = 'z')\n");
  EXPECT_THAT(
      Found({{"MODULE.bazel", module},
             {std::string(kLibraries),
              absl::StrCat(kLibraryRows,
                           "repository:llvm | - | outside | an overlay of it\n"
                           "repository:z | - | outside | an empty stub\n")}}),
      IsEmpty());
  EXPECT_THAT(
      Found({{"MODULE.bazel", module},
             {std::string(kLibraries),
              absl::StrCat(kLibraryRows,
                           "repository:llvm | llvm | outside | it claims one\n"
                           "repository:z | zlib | linked | it claims one\n")}}),
      ElementsAre(HasSubstr("says that repository:llvm supplies llvm, but it "
                            "is an overlay"),
                  HasSubstr("says that repository:z supplies zlib, but it is "
                            "a stub")));
}

TEST(OneCopyOfEachLibrary, RefusesTwoVersionsOfAGuestPackage) {
  EXPECT_THAT(Found({{"third_party/debian/trixie_guest.lock",
                      "bash_5.2.37-2_amd64.deb 00\n"}}),
              ElementsAre(AllOf(StartsWith(
                  "third_party/debian: has bash at 2 versions (5.2.15-2 in "
                  "debs.lock, trixie_host.lock, trixie_python.lock, "
                  "trixie_xfstests.lock, trixie_xfstests_build.lock; "
                  "5.2.37-2 in trixie_guest.lock)"))));
}

TEST(OneCopyOfEachLibrary, RefusesPinsThatItCannotRead) {
  constexpr std::string_view kUnread = ": cannot be read: ";
  for (std::string_view path :
       {"MODULE.bazel", "MODULE.bazel.lock", "tools/sbom/pins.json",
        "third_party/debian/debs.lock"}) {
    EXPECT_THAT(Found({{std::string(path), "f(name = \n"}}),
                ElementsAre(StartsWith(absl::StrCat(path, kUnread))))
        << path;
  }
  EXPECT_THAT(FoundWithMore("MODULE.bazel",
                            "llvm_distribution(sysroot_debs = "
                            "{'https://x/gone_1_amd64.deb': '0'})\n"),
              ElementsAre(StartsWith(absl::StrCat("MODULE.bazel", kUnread))));
}

TEST(OneCopyOfEachLibrary, RefusesAnExceptionThatNothingNeeds) {
  EXPECT_THAT(
      FoundWithMore(kExceptions,
                    "sqlite | module:sqlite3 | F1 | there is one of it\n"
                    "gone | module:a module:b | F1 | it was here before\n"),
      ElementsAre(HasSubstr("lists gone, which has no second linked copy"),
                  HasSubstr("lists sqlite, which has no second linked copy")));
}

TEST(OneCopyOfEachLibrary, RefusesARowForAPinThatIsGone) {
  EXPECT_THAT(FoundWithMore(kLibraries,
                            "module:gone | gone | linked | it was removed\n"),
              ElementsAre(HasSubstr("has a row for module:gone, which is no "
                                    "pin (the list only shrinks)")));
}

TEST(OneCopyOfEachLibrary, WantsAnOpenRowOrAStepThatClosesAnException) {
  for (std::string_view closer : {"F1", "25.160b"}) {
    EXPECT_THAT(FoundWithCloser(closer), IsEmpty()) << closer;
  }
  // F2 is done, and the heading of 25.1a is of a whole page.
  for (std::string_view closer : {"F2", "F99", "25.9z", "25.1a", "-", "soon"}) {
    EXPECT_THAT(FoundWithCloser(closer),
                ElementsAre(HasSubstr(absl::StrCat("lists zlib as closed by ",
                                                   closer, ", which is no "))))
        << closer;
  }
}

TEST(OneCopyOfEachLibrary, RefusesAMalformedException) {
  EXPECT_THAT(Found({{std::string(kExceptions),
                      "zlib | module:zlib repository:tcl | F1 | only\n"}}),
              ElementsAre(HasSubstr("lists zlib without a reason of 4 words")));
  EXPECT_THAT(FoundWithMore(kExceptions, kException),
              ElementsAre(HasSubstr("lists zlib twice")));
  EXPECT_THAT(
      FoundWithMore(kExceptions, "x | module:x | F1\n"),
      ElementsAre(HasSubstr("has a row of 3 fields, not 4: x | module:x | F1;"
                            " fix: write the row as `library | providers")));
}

TEST(OneCopyOfEachLibrary, RefusesAMalformedRowOfALibrary) {
  for (const auto &[row, what] :
       std::vector<std::pair<std::string_view, std::string_view>>{
           {"module:x | x | linked", "has a row of 3 fields, not 4: module:x"},
           {"module:x | x | near | a good reason",
            "for module:x with the universe near"},
           {"module:x | - | linked | a good reason",
            "for module:x, which is linked and names no library"},
           {"module:x | x | outside | why", "without a reason of 3 words"},
           {"module:zlib | zlib | linked | a good reason",
            "has the row module:zlib | zlib twice"},
           {"module:zlib | zlib | outside | a good reason",
            "has the row module:zlib | zlib twice"},
           {"rootfs-deb:* | - | outside | a good reason",
            "has the row rootfs-deb:* | - twice"},
           {"module:* | x | outside | a good reason",
            "has the row module:*, for many providers, with the library x"},
           {"frob:x | x | linked | a good reason",
            "for frob:x, which is of no"},
           {"module: | x | linked | a good reason",
            "for module:, which is of no"}}) {
    EXPECT_THAT(FoundWithMore(kLibraries, absl::StrCat(row, "\n")),
                ElementsAre(AllOf(StartsWith(kLibraries), HasSubstr(what))))
        << row;
  }
}

TEST(OneCopyOfEachLibrary, WantsEachFileThatItReads) {
  for (const auto &[path, unused] : CleanFiles()) {
    if (path.starts_with("docs/")) continue;
    EXPECT_THAT(Found({{path, std::nullopt}}),
                ElementsAre(StartsWith(absl::StrCat(path, ": is missing"))))
        << path;
  }
}

TEST(OneCopyOfEachLibrary, WantsWhatIsShippedToBeLinked) {
  EXPECT_THAT(Found({{std::string(kShippedDeps), "sqlite3+\nmystery+\n"}}),
              ElementsAre(StartsWith(absl::StrCat(
                  kShippedDeps, ": names mystery+, which is no pin"))));
  for (std::string_view repository :
       {"+http_archive+tcl\n", "+http_file+tcl\n"}) {
    EXPECT_THAT(FoundWithMore(kShippedDeps, repository), IsEmpty())
        << repository;
  }
  EXPECT_THAT(
      Found({{std::string(kShippedDeps), "zlib+\n"},
             {std::string(kExceptions), "# none\n"},
             {std::string(kLibraries),
              "module:zlib | zlib | outside | not linked today\n"
              "module:sqlite3 | sqlite | linked | dcfs links it\n"
              "repository:tcl | tcl | linked | the Tcl fixture\n"
              "toolchain:llvm-project | c++-stdlib | linked | it is static\n"
              "toolchain-deb:* | - | outside | they run clang\n"
              "rootfs-deb:* | - | outside | a guest's userland\n"}}),
      ElementsAre(HasSubstr("does not say that module:zlib is linked, but the "
                            "shipped binaries link it")));
}

}  // namespace
}  // namespace dcfs
