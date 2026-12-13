// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The archives scripts/run-qemu.sh appends to the initramfs (--modules, and
// --scripts, the guest scripts of the one test: row F1479): all of them, in
// the order given, with the digest of each in the serial log and of the whole.
// A fake qemu (fake_qemu.cc) stands for the guest; nothing here needs root or
// a kernel. Environment, from BUILD.bazel: RUN_QEMU, FAKE_QEMU.
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>

#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/run_qemu_fake.h"

namespace dcfs::testonly {
namespace {

using ::testing::HasSubstr;

class RunQemuArchivesTest : public RunQemuFake {
 protected:
  // The hex digest of `bytes`, as sha256sum prints it.
  std::string Digest(std::string_view bytes) {
    const std::filesystem::path file = work_ / "digest-input";
    std::ofstream(file, std::ios::binary) << bytes;
    FILE *pipe = popen(absl::StrCat("sha256sum <", file.string()).c_str(), "r");
    char hex[65] = {};
    EXPECT_NE(pipe, nullptr);
    if (pipe != nullptr) {
      EXPECT_EQ(fread(hex, 1, 64, pipe), 64u);
      pclose(pipe);
    }
    return hex;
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
    const std::string out =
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
  const std::string serial =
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
  const std::string serial =
      Boot(absl::StrCat("--scripts ", Path("scripts.cpio.gz"), " --modules ",
                        Path("modules.cpio.gz")));
  EXPECT_THAT(serial, HasSubstr(absl::StrCat("sha256 initramfs ",
                                             Digest("SCRIPTSMODULES"), " ")));
}

TEST_F(RunQemuArchivesTest, ScriptsAloneAreAppendedToo) {
  const std::string serial =
      Boot(absl::StrCat("--scripts ", Path("scripts.cpio.gz")));
  EXPECT_THAT(serial, HasSubstr(absl::StrCat("sha256 initramfs ",
                                             Digest("SCRIPTS"), " ")));
}

}  // namespace
}  // namespace dcfs::testonly
