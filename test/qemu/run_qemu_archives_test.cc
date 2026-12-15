// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The archives scripts/run-qemu.sh appends to the initramfs (--modules, and
// --scripts, the guest scripts of the one test: row F1479): all of them, in
// the order given, with the digest of each in the serial log and of the whole.
// A fake qemu (fake_qemu.cc) stands for the guest; nothing here needs root or
// a kernel. Environment, from BUILD.bazel: RUN_QEMU, FAKE_QEMU.
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <ios>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/run_qemu_fake.h"
#include "test/qemu/spawn.h"

namespace dcfs::testonly {
namespace {

using ::testing::HasSubstr;

// The digits of a SHA-256 digest in hex.
constexpr size_t kHexDigits = 64;

class RunQemuArchivesTest : public RunQemuFake {
 protected:
  // The hex digest of `bytes`, as sha256sum prints it.
  std::string Digest(std::string_view bytes) {
    std::filesystem::path file = work_ / "digest-input";
    std::ofstream(file, std::ios::binary) << bytes;
    // The host's own sha256sum: the declared busybox's applet.
    std::string tools = Variable("DCFS_HOST_TOOLS");
    std::string tool =
        absl::StrCat(tools.substr(0, tools.rfind('/') + 1), "sha256sum");
    absl::StatusOr<SpawnResult> result =
        Spawn(tool, std::vector<std::string>{"sha256sum"},
              {.capture = SpawnCapture::kStdout, .stdin_file = file.string()});
    EXPECT_TRUE(result.ok()) << result.status();
    // "<64 hex digits>  -\n"
    return result.ok() ? result->output.substr(0, kHexDigits) : "";
  }

  std::string Serial() {
    std::ifstream in(work_ / "out" / "serial.log", std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    return text.str();
  }

  // Boots with the archives the flags name; MODULES and SCRIPTS are what
  // the two files hold.
  std::string Boot(std::string_view flags) {
    std::ofstream(work_ / "modules.cpio.gz", std::ios::binary) << "MODULES";
    std::ofstream(work_ / "scripts.cpio.gz", std::ios::binary) << "SCRIPTS";
    flags_ = absl::StrCat(flags, " ");
    int status = -1;
    std::string out =
        Run("boot.sh",
            "MEM total=268435456 min_avail=200000000 peak_used=50000000 "
            "peak_shmem=1000000\nALL-TESTS-PASSED\n",
            &status);
    EXPECT_EQ(status, 0) << out;
    return Serial();
  }

  std::string Path(std::string_view name) { return (work_ / name).string(); }
};

TEST_F(RunQemuArchivesTest, TheScriptsFollowTheModules) {
  std::string serial =
      Boot(absl::StrCat("--modules ", Path("modules.cpio.gz"), " --scripts ",
                        Path("scripts.cpio.gz")));
  EXPECT_THAT(serial, HasSubstr(absl::StrCat("sha256 initramfs ",
                                             Digest("MODULESSCRIPTS"), " ")));
  EXPECT_THAT(serial,
              HasSubstr(absl::StrCat("sha256 modules ", Digest("MODULES"), " ",
                                     Path("modules.cpio.gz"))));
  EXPECT_THAT(serial,
              HasSubstr(absl::StrCat("sha256 modules ", Digest("SCRIPTS"), " ",
                                     Path("scripts.cpio.gz"))));
}

TEST_F(RunQemuArchivesTest, TheOrderIsTheOrderGiven) {
  std::string serial =
      Boot(absl::StrCat("--scripts ", Path("scripts.cpio.gz"), " --modules ",
                        Path("modules.cpio.gz")));
  EXPECT_THAT(serial, HasSubstr(absl::StrCat("sha256 initramfs ",
                                             Digest("SCRIPTSMODULES"), " ")));
}

TEST_F(RunQemuArchivesTest, ScriptsAloneAreAppendedToo) {
  std::string serial =
      Boot(absl::StrCat("--scripts ", Path("scripts.cpio.gz")));
  EXPECT_THAT(serial, HasSubstr(absl::StrCat("sha256 initramfs ",
                                             Digest("SCRIPTS"), " ")));
}

}  // namespace
}  // namespace dcfs::testonly
