// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Nothing a C/C++ action takes from outside the Bazel workspace
// comes from the host (third_party/llvm/README.md). The
// probe is tools/cc_toolchain_probe.txt (PROBE), which the genrule of that
// name makes with the toolchain's $(CC); PROBE_TOOLS are the tools it must
// have run (tools/toolchain_probe.bzl). toolchain_hermetic_self_check_test
// runs the checks over probes that must fail.
#include "tools/toolchain_hermetic.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/case_name.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

TEST(ToolchainHermeticTest, TheProbeOfTheToolchainIsHermetic) {
  std::vector<std::string> tools =
      absl::StrSplit(ToolchainEnvOrEmpty("PROBE_TOOLS"), ' ');
  std::string probe = ToolchainReadFileOrEmpty(ToolchainEnvOrEmpty("PROBE"));
  ASSERT_FALSE(probe.empty());
  EXPECT_THAT(CheckToolchainProbe(probe, tools), IsEmpty());
}

// The tools a probe built by Probe() must have run and have records of.
const std::vector<std::string> &Tools() {
  static const absl::NoDestructor<std::vector<std::string>> kTools(
      {"clang", "ld.lld", "llvm-ar"});
  return *kTools;
}

constexpr std::string_view kRoots =
    "lib_real=/cache/lib\nbin_real=/cache/bin\n";

// Records of the three tools of Tools(), each resolved into the real bin/.
constexpr std::string_view kRecords =
    "  57:\tinitialize program: /w/bin/clang\n"
    "real: /cache/bin/clang\n"
    "  58:\tinitialize program: /w/bin/ld.lld\n"
    "real: /cache/bin/ld.lld\n"
    "  59:\tinitialize program: /w/bin/llvm-ar\n"
    "real: /cache/bin/llvm-ar\n";

// A probe in the layout of tools/cc_toolchain_probe.txt, with the given
// `roots`, linker and loaded sections (their lines, without the headers).
std::string Probe(std::string_view roots, std::string_view linker,
                  std::string_view loaded) {
  return absl::StrCat(
      "== include\n include/dir\n"
      "== files\nlibc.a=/w/sysroot/usr/lib/libc.a\n"
      "== config\n/w/bin/clang.cfg\n"
      "== roots\n",
      roots,
      "== tools\nclang rc=0\nld.lld rc=0\nllvm-ar rc=0\n"
      "== linker\n",
      linker, "== loaded\n", loaded, "== link\nLINK-OK\n== end\n");
}

TEST(ToolchainHermeticTest, ItsOwnLibrariesAreHermetic) {
  EXPECT_THAT(
      CheckToolchainProbe(Probe(kRoots, kRecords,
                                "  60:\tcalling init: /w/lib/libm.so.6\n"
                                "real: /cache/lib/libm.so.6\n"
                                "  61:\tcalling init: /w/lib/libz.so\n"
                                "real: /cache/lib/libz.so\n"),
                          Tools()),
      IsEmpty());
}

TEST(ToolchainHermeticTest, TheMachinesCLibraryIsFound) {
  EXPECT_THAT(CheckToolchainProbe(
                  Probe(kRoots, kRecords,
                        "  60:\tcalling init: /lib/x86_64-linux-gnu/libc.so.6\n"
                        "real: /usr/lib/x86_64-linux-gnu/libc.so.6\n"),
                  Tools()),
              ElementsAre(HasSubstr("loads /lib/x86_64-linux-gnu/libc.so.6")));
}

TEST(ToolchainHermeticTest, ALibraryWithNoDirectoryIsJudgedByItsName) {
  EXPECT_THAT(CheckToolchainProbe(Probe(kRoots, kRecords,
                                        "  60:\tcalling init: libz.so\n"
                                        "real: libz.so\n"),
                                  Tools()),
              ElementsAre(HasSubstr("loads libz.so (libz.so)")));
}

class ToolchainUnresolvedLibraryTest
    : public testing::TestWithParam<bedrock::NamedInput<std::string_view>> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(ToolchainUnresolvedLibraryTest, IsRefused) {
  EXPECT_THAT(
      CheckToolchainProbe(Probe(kRoots, kRecords, GetParam().input), Tools()),
      ElementsAre(HasSubstr("loads /w/lib/libq.so (unresolved)")));
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(Cases, ToolchainUnresolvedLibraryTest,
                         testing::Values(
                             bedrock::NamedInput<std::string_view>{
                                 "ALibraryAtTheEndWithNoRealPathIsUnresolved",
                                 "  60:\tcalling init: /w/lib/libq.so\n"},
                             bedrock::NamedInput<std::string_view>{
                                 "ALibraryNotFollowedByARealLineIsUnresolved",
                                 "  60:\tcalling init: /w/lib/libq.so\n"
                                 "  61:\tsomething else\n"}),
                         bedrock::CaseName());

TEST(ToolchainHermeticTest, ALibraryOutsideTheRepositoryIsFound) {
  EXPECT_THAT(
      CheckToolchainProbe(Probe(kRoots, kRecords,
                                "  60:\tcalling init: /w/lib/libq.so\n"
                                "real: /elsewhere/libq.so\n"),
                          Tools()),
      ElementsAre(HasSubstr(
          "loads /w/lib/libq.so (/elsewhere/libq.so), which is not in")));
}

TEST(ToolchainHermeticTest, AProbeWithNoRootsSaysSo) {
  // Without the roots no library is the repository's, and the linker is not
  // the toolchain's either.
  EXPECT_THAT(
      CheckToolchainProbe(Probe("", kRecords,
                                "  60:\tcalling init: /w/lib/libz.so\n"
                                "real: /cache/lib/libz.so\n"),
                          Tools()),
      ElementsAre(HasSubstr("does not say where the toolchain is"),
                  HasSubstr("loads /w/lib/libz.so (/cache/lib/libz.so)"),
                  HasSubstr("the link step ran /w/bin/ld.lld")));
}

TEST(ToolchainHermeticTest, AProbeWithNoBinRootSaysSo) {
  EXPECT_THAT(CheckToolchainProbe(Probe("lib_real=/cache/lib\n", kRecords,
                                        "  60:\tcalling init: /w/lib/libz.so\n"
                                        "real: /cache/lib/libz.so\n"),
                                  Tools()),
              ElementsAre(HasSubstr("does not say where the toolchain is"),
                          HasSubstr("the link step ran /w/bin/ld.lld")));
}

TEST(ToolchainHermeticTest, TheLinkerMustBeTheToolchainsOwn) {
  std::string linker =
      "  57:\tinitialize program: /w/bin/clang\n"
      "real: /cache/bin/clang\n"
      "  58:\tinitialize program: /w/bin/ld.lld\n"
      "real: /elsewhere/bin/ld.lld\n"
      "  59:\tinitialize program: /w/bin/llvm-ar\n"
      "real: /cache/bin/llvm-ar\n";
  EXPECT_THAT(
      CheckToolchainProbe(Probe(kRoots, linker, ""), Tools()),
      ElementsAre(HasSubstr(
          "the link step ran /w/bin/ld.lld, not the toolchain's linker")));
}

TEST(ToolchainHermeticTest, ALinkStepWithNoLinkerRecordIsFound) {
  std::string linker =
      "  57:\tinitialize program: /w/bin/clang\n"
      "real: /cache/bin/clang\n"
      "  59:\tinitialize program: /w/bin/llvm-ar\n"
      "real: /cache/bin/llvm-ar\n";
  EXPECT_THAT(CheckToolchainProbe(Probe(kRoots, linker, ""), Tools()),
              ElementsAre(HasSubstr("no LD_DEBUG record of ld.lld"),
                          HasSubstr("no record of the linker")));
}

TEST(ToolchainHermeticTest, AddRealPathsFollowsEachFileLine) {
  std::string filtered =
      "  5:\tcalling init: /a/lib.so\n"
      "\n"
      "  5:\tsome unrelated line\n"
      "  5:\tinitialize program: /a/p\n";
  std::string with_real = AddRealPaths(
      filtered, [](std::string_view path) { return absl::StrCat("/r", path); });
  EXPECT_EQ(with_real,
            "  5:\tcalling init: /a/lib.so\nreal: /r/a/lib.so\n"
            "  5:\tsome unrelated line\n"
            "  5:\tinitialize program: /a/p\nreal: /r/a/p\n");
}

}  // namespace
}  // namespace dcfs
