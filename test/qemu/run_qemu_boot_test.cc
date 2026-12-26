// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// scripts/run-qemu.sh's verdict for a guest that ran out of memory, and its
// message for a serial log with no MEM line (pressure_probe --boot-check).
// The messages of a guest that died while booting are those of
// run_qemu_verdict_cc_test. A fake qemu (fake_qemu.cc) prints the canned log.
#include <cstddef>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"
#include "gtest/gtest.h"
#include "test/qemu/run_qemu_fake.h"

namespace dcfs {
namespace {

class RunQemuBootTest : public RunQemuFake {};

// `path` with its links resolved, or as it is if it names nothing.
std::string Real(const std::string &path) {
  absl::StatusOr<std::string> real = syscalls::realpath(path);
  return real.ok() ? *real : path;
}

constexpr std::string_view kMemLine =
    "MEM total=268435456 min_avail=200000000 peak_used=50000000 "
    "peak_shmem=1000000\n";

TEST_F(RunQemuBootTest, AnOomLineFailsTheRunWhateverElseItSaid) {
  int status = -1;
  std::string out = Run(
      "boot.sh",
      absl::StrCat(kMemLine, "MEM-OOM: Out of memory: Killed process 4 (x)\n",
                   "ALL-TESTS-PASSED\n"),
      &status);
  EXPECT_NE(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(out, "the guest ran out of memory (-m "))
      << out;
  EXPECT_TRUE(absl::StrContains(out, "MEM-OOM: Out of memory: Killed process"))
      << out;
  EXPECT_TRUE(absl::StrContains(out, "== RESULT: FAIL (guest out of memory"))
      << out;
}

TEST_F(RunQemuBootTest, OnlyTheFirstTenOomLinesAreShown) {
  constexpr int kLinesLogged = 12;  // more than the ten shown
  std::string log(kMemLine);
  for (int i = 0; i < kLinesLogged; ++i) {
    absl::StrAppend(&log, "MEM-OOM: line ", i, "\n");
  }
  int status = -1;
  std::string out = Run("boot.sh", log, &status);
  // The lines of the message, not the log that follows it.
  size_t from = out.find("the guest ran out of memory");
  out = out.substr(
      from, out.find("run-qemu.sh: raise this test's mem=", from) - from);
  EXPECT_TRUE(absl::StrContains(out, "MEM-OOM: line 9\n")) << out;
  EXPECT_FALSE(absl::StrContains(out, "MEM-OOM: line 10\n")) << out;
}

TEST_F(RunQemuBootTest, ALogWithNoMemLineSaysSo) {
  int status = -1;
  std::string out = Run("boot.sh", "ALL-TESTS-PASSED\n", &status);
  EXPECT_NE(status, 0) << out;
  EXPECT_TRUE(absl::StrContains(
      out, "no MEM line in the serial log (guest/init's memory sampler)"))
      << out;
}

// run-qemu.sh runs under the declared sh with PATH the declared tools alone
// (host_sh_launcher, row F1544), not under the machine's /bin/sh with
// whatever environment the test has: what a hostile SHELL, PATH, BASH_ENV
// and ENV hold does not reach the tools it starts.
TEST_F(RunQemuBootTest, RunsOnTheDeclaredShellAndTools) {
  std::string report = (work_ / "shell-environment").string();
  env_ = absl::StrCat(
      "SHELL=/nonexistent/hostile-sh PATH=/nonexistent/hostile-bin "
      "BASH_ENV=/nonexistent/hostile ENV=/nonexistent/hostile FAKE_QEMU_ENV=",
      report, " ");
  int status = -1;
  std::string out =
      Run("boot.sh", absl::StrCat(kMemLine, "ALL-TESTS-PASSED\n"), &status);
  EXPECT_EQ(status, 0) << out;
  // DCFS_HOST_TOOLS names the declared tools' APPLETS file, which no other
  // directory holds. A sandbox stages each runfile as a link, so the
  // directories differ by staging; the files they hold are compared.
  std::string applets = Absolute(Variable("DCFS_HOST_TOOLS"));
  std::string tools = applets.substr(0, applets.rfind('/'));
  absl::StatusOr<std::string> reported = ReadFileToString(report);
  ASSERT_TRUE(reported.ok()) << reported.status();
  int seen = 0;
  for (std::string_view line :
       absl::StrSplit(*reported, '\n', absl::SkipEmpty())) {
    ++seen;
    if (absl::ConsumePrefix(&line, "PATH=")) {
      EXPECT_EQ(Real(absl::StrCat(line, "/APPLETS")), Real(applets));
    } else if (absl::ConsumePrefix(&line, "SHELL=")) {
      EXPECT_EQ(Real(std::string(line)), Real(absl::StrCat(tools, "/sh")));
    }
  }
  EXPECT_GT(seen, 0) << "the fake qemu reported nothing";
}

}  // namespace
}  // namespace dcfs
