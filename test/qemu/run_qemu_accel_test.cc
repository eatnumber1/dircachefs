// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The accelerator scripts/run-qemu.sh gives a guest: KVM when the KVM device
// is writable, TCG when it is not or when DCFS_FORCE_TCG is set, and a TCG run
// says so. A fake qemu records its command line; DCFS_KVM_DEVICE names a
// file for the device, so a host with no /dev/kvm (an executor) shows both
// choices. This is the claim guest/kvm_boot_test.cc used to make from inside a
// guest, which only a host with KVM could run.
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/run_qemu_fake.h"

namespace dcfs::testonly {
namespace {

constexpr std::string_view kPassed =
    "MEM total=268435456 min_avail=200000000 peak_used=50000000 "
    "peak_shmem=1000000\nALL-TESTS-PASSED\n";

class RunQemuAccelTest : public RunQemuFake {
 protected:
  // The accelerator QEMU was asked for (the word after -accel), and whether
  // the kernel's command line carries dcfs_accel=<it>.
  struct Chosen {
    std::string accel;
    bool cmdline_agrees = false;
  };

  Chosen Boot(std::string_view device_env, std::string_view force_tcg,
              std::string *out) {
    const std::string args = (work_ / "args").string();
    env_ = absl::StrCat("FAKE_QEMU_ARGS=", args, " ", device_env,
                        " DCFS_FORCE_TCG=", force_tcg, " ");
    int status = -1;
    *out = Run("boot.sh", kPassed, &status);
    EXPECT_EQ(status, 0) << *out;
    Chosen chosen;
    std::ifstream in(args);
    std::vector<std::string> lines;
    for (std::string line; std::getline(in, line);) lines.push_back(line);
    for (size_t i = 0; i + 1 < lines.size(); ++i) {
      if (lines[i] == "-accel") chosen.accel = lines[i + 1];
    }
    for (const std::string &line : lines) {
      if (absl::StrContains(line, absl::StrCat("dcfs_accel=", chosen.accel))) {
        chosen.cmdline_agrees = true;
      }
    }
    return chosen;
  }

  std::string UsableDevice() {
    std::ofstream(work_ / "kvm") << "";
    return absl::StrCat("DCFS_KVM_DEVICE=", (work_ / "kvm").string());
  }
};

TEST_F(RunQemuAccelTest, AUsableKvmDeviceGetsKvmAndSaysNothingOfTcg) {
  std::string out;
  const Chosen chosen = Boot(UsableDevice(), "", &out);
  EXPECT_EQ(chosen.accel, "kvm") << out;
  EXPECT_TRUE(chosen.cmdline_agrees) << out;
  EXPECT_THAT(out, testing::Not(testing::HasSubstr("using tcg"))) << out;
}

TEST_F(RunQemuAccelTest, NoKvmDeviceGetsTcgAndSaysSo) {
  std::string out;
  const Chosen chosen = Boot(
      absl::StrCat("DCFS_KVM_DEVICE=", (work_ / "no-such-device").string()), "",
      &out);
  EXPECT_EQ(chosen.accel, "tcg") << out;
  EXPECT_TRUE(chosen.cmdline_agrees) << out;
  EXPECT_THAT(out, testing::HasSubstr("run-qemu.sh: using tcg")) << out;
}

TEST_F(RunQemuAccelTest, ForcedTcgBeatsAUsableKvmDeviceAndSaysSo) {
  std::string out;
  const Chosen chosen = Boot(UsableDevice(), "1", &out);
  EXPECT_EQ(chosen.accel, "tcg") << out;
  EXPECT_TRUE(chosen.cmdline_agrees) << out;
  EXPECT_THAT(out, testing::HasSubstr("run-qemu.sh: using tcg")) << out;
}

}  // namespace
}  // namespace dcfs::testonly
