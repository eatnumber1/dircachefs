// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a kernel build (UML's or a QEMU guest kernel's) may reach (linux.bzl):
// TOOLENV was written by an
// action with the actions' own PATH. `used TOOL PATH` lines: where each tool
// the build runs resolves to; `path DIR`: the entries of that PATH;
// `loaded EXE OBJECT`: what ld.so loaded for clang and ld.lld. All must be
// declared inputs (the LLVM's under external/, the Debian wrappers of
// third_party/debian), except glibc's (below). `absent TOOL
// found|absent`: a tool the build must not reach. `shebang #!LINE FILE`: the
// interpreter of each script the kernel could exec. A library missing from
// clang's inputs would load from the image's directories without a word.
#include <array>
#include <cstring>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace {

using ::dcfs::ScriptEnv;
using ::testing::IsEmpty;

// Whether the build puts the executor's /bin/sh on the PATH as `sh` (a link in
// a directory of its own: qemu_kernel.bzl, for the vdso Makefile of 6.12), the
// one tool and directory of the PATH that are not declared inputs. The UML
// build does not.
bool HostShell() { return ScriptEnv("TOOLENV_HOST_SH") == "1"; }

// Whether a tool or PATH directory is a declared input: the pinned LLVM's, or
// a wrapper of the Debian trixie tools (third_party/debian), which are built
// in the exec configuration's bin directory.
bool IsToolDeclared(const std::string &line) {
  return (absl::StrContains(line, "/external/") &&
          absl::StrContains(line, "dcfs_llvm")) ||
         absl::StrContains(line, "/bin/third_party/debian");
}

std::vector<std::string> Lines() {
  std::string path = ScriptEnv("TOOLENV");
  if (path.empty()) {
    ADD_FAILURE() << "TOOLENV is not set";
    return {};
  }
  std::ifstream in(path);
  EXPECT_TRUE(in) << path;
  std::vector<std::string> lines;
  for (std::string line; std::getline(in, line);) lines.push_back(line);
  return lines;
}

TEST(UmlToolenv, EveryToolTheBuildRunsIsADeclaredInput) {
  std::vector<std::string> undeclared;
  int used = 0;
  for (const std::string &line : Lines()) {
    if (!absl::StartsWith(line, "used ")) continue;
    ++used;
    if (HostShell() && absl::StartsWith(line, "used sh ")) continue;
    if (!IsToolDeclared(line)) undeclared.push_back(line);
  }
  EXPECT_GT(used, 0);
  EXPECT_THAT(undeclared, IsEmpty());
}

TEST(UmlToolenv, ThePathHoldsOnlyDeclaredDirectories) {
  std::vector<std::string> outside;
  int entries = 0;
  for (const std::string &line : Lines()) {
    if (!absl::StartsWith(line, "path ")) continue;
    ++entries;
    if (HostShell() && absl::EndsWith(line, "/shell")) continue;
    if (!IsToolDeclared(line)) outside.push_back(line);
  }
  EXPECT_GT(entries, 0);
  EXPECT_THAT(outside, IsEmpty());
}

// glibc's own objects: the host's, because the dynamic loader that starts
// clang and lld is the host's and glibc is one version (the loader, libc,
// libm and the libraries it merged or still ships: libdl, libpthread, librt).
bool IsGlibc(const std::string &object) {
  constexpr std::array<std::string_view, 6> kBases = {
      "ld-linux-x86-64.so.2", "libc.so.6",       "libm.so.6",
      "libdl.so.2",           "libpthread.so.0", "librt.so.1"};
  return absl::c_any_of(kBases, [&object](std::string_view base) {
    return absl::EndsWith(object, absl::StrCat("/", base));
  });
}

TEST(UmlToolenv, EveryObjectClangAndLldLoadIsDeclared) {
  std::vector<std::string> outside;
  int loaded = 0;
  for (const std::string &line : Lines()) {
    if (!absl::StartsWith(line, "loaded ")) continue;
    ++loaded;
    std::string object = line.substr(line.rfind(' ') + 1);
    if (!IsGlibc(object) && !absl::StrContains(object, "/external/")) {
      outside.push_back(line);
    }
  }
  EXPECT_GT(loaded, 0);
  EXPECT_THAT(outside, IsEmpty());
}

TEST(UmlToolenv, NoUndeclaredHostToolIsOnThePath) {
  std::vector<std::string> found;
  int checked = 0;
  for (const std::string &line : Lines()) {
    if (!absl::StartsWith(line, "absent ")) continue;
    ++checked;
    if (absl::EndsWith(line, " found")) found.push_back(line);
  }
  EXPECT_GT(checked, 0);
  EXPECT_THAT(found, IsEmpty());
}

// A script the kernel execs itself runs the interpreter its `#!` line names,
// by an absolute path the PATH above does not govern: `#!/usr/bin/perl` would
// be the executor image's perl, and no test of `used` or `path` would see it.
// `#!/usr/bin/env NAME` is safe: env looks NAME up on the PATH, which holds
// only wrappers (the test above), so it finds the wrapper or nothing. The
// host's /bin/sh and /bin/bash are the shells the actions run in. The build
// takes the execute permission off every other script (linux.bzl, _DEFANG),
// so what is still executable must hold nothing else; a `#!` line that
// _DEFANG did not understand (a space after the bang) is caught here too.
bool IsWrappedInterpreter(const std::string &shebang) {
  std::string_view line = shebang;
  line.remove_prefix(2);  // "#!"
  line = absl::StripLeadingAsciiWhitespace(line);
  std::string_view interpreter = line.substr(0, line.find(' '));
  return interpreter == "/usr/bin/env" || interpreter == "/bin/sh" ||
         interpreter == "/bin/bash";
}

TEST(UmlToolenv, EveryScriptTheKernelCouldExecRunsAWrapperOrTheHostShell) {
  constexpr std::string_view kPrefix = "shebang ";
  std::vector<std::string> outside;
  int scripts = 0;
  for (const std::string &line : Lines()) {
    if (!absl::StartsWith(line, kPrefix)) continue;
    ++scripts;
    // The line is `shebang #!INTERPRETER [ARGS] FILE`: the file is the last
    // word.
    std::string shebang = line.substr(kPrefix.size());
    shebang = shebang.substr(0, shebang.rfind(' '));
    if (!IsWrappedInterpreter(shebang)) outside.push_back(line);
  }
  EXPECT_GT(scripts, 0);
  EXPECT_THAT(outside, IsEmpty());
}

}  // namespace
