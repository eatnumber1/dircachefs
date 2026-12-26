// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Each mode accepts a guest in it and refuses one in the other, and each
// departure alone: a mode half in effect is not the mode. The trees are what
// guest/init and run-qemu.sh leave in a guest.
#include "test/qemu/guest/kernel_mode.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

struct Guest {
  std::string_view writeback;
  std::string_view expire;
  std::string_view laptop = "0";
  std::string_view pressure = "100";
  int cpus;
  std::string_view cmdline;
};

constexpr Guest kQuietGuest = {.writeback = "0",
                               .expire = "8640000",
                               .cpus = 1,
                               .cmdline = "console=ttyS0 dcfs_accel=kvm"};
constexpr Guest kNoisyGuest = {
    .writeback = "500",
    .expire = "3000",
    .cpus = 2,
    .cmdline = "console=ttyS0 dcfs_noisy=1 dcfs_accel=kvm"};

class KernelModeTest : public testing::Test {
 protected:
  void TearDown() override { RemoveAll(root_); }

  std::vector<std::string> Problems(KernelMode mode, const Guest &guest) {
    RemoveAll(root_);
    for (std::string_view directory :
         {"", "/proc", "/proc/sys", "/proc/sys/vm"}) {
      EXPECT_THAT(MakeDirectory(absl::StrCat(root_, directory)), IsOk());
    }
    std::string cpuinfo;
    for (int cpu = 0; cpu < guest.cpus; ++cpu) {
      absl::StrAppend(&cpuinfo, "processor\t: ", cpu, "\nmodel name\t: x\n\n");
    }
    for (const auto &[name, text] :
         {std::pair<std::string_view, std::string_view>{
              "sys/vm/dirty_writeback_centisecs", guest.writeback},
          {"sys/vm/dirty_expire_centisecs", guest.expire},
          {"sys/vm/laptop_mode", guest.laptop},
          {"sys/vm/vfs_cache_pressure", guest.pressure},
          {"cpuinfo", cpuinfo},
          {"cmdline", guest.cmdline}}) {
      EXPECT_THAT(WriteStringToFile(absl::StrCat(root_, "/proc/", name),
                                    absl::StrCat(text, "\n")),
                  IsOk());
    }
    return KernelModeProblems(mode, root_);
  }

  std::string root_ = absl::StrCat(testing::TempDir(), "/guest");
};

TEST_F(KernelModeTest, AcceptsAGuestInIt) {
  EXPECT_THAT(Problems(KernelMode::kQuiet, kQuietGuest), IsEmpty());
  EXPECT_THAT(Problems(KernelMode::kNoisy, kNoisyGuest), IsEmpty());
}

TEST_F(KernelModeTest, RefusesAGuestInTheOther) {
  EXPECT_THAT(
      Problems(KernelMode::kQuiet, kNoisyGuest),
      ElementsAre(HasSubstr("dirty_writeback_centisecs reads '500'"),
                  HasSubstr("dirty_expire_centisecs reads '3000'"),
                  HasSubstr("2 vCPUs, not 1"), HasSubstr("has dcfs_noisy=1")));
  EXPECT_THAT(Problems(KernelMode::kNoisy, kQuietGuest),
              ElementsAre(HasSubstr("dirty_writeback_centisecs reads '0'"),
                          HasSubstr("dirty_expire_centisecs reads '8640000'"),
                          HasSubstr("1 vCPUs, not 2"),
                          HasSubstr("lacks dcfs_noisy=1")));
}

TEST_F(KernelModeTest, RefusesEachDepartureAlone) {
  for (const auto &[mode, good] :
       {std::pair{KernelMode::kQuiet, kQuietGuest},
        std::pair{KernelMode::kNoisy, kNoisyGuest}}) {
    const Guest &other = mode == KernelMode::kQuiet ? kNoisyGuest : kQuietGuest;
    Guest guest = good;
    guest.writeback = other.writeback;
    EXPECT_THAT(Problems(mode, guest),
                ElementsAre(HasSubstr("dirty_writeback_centisecs")));
    guest = good;
    guest.expire = other.expire;
    EXPECT_THAT(Problems(mode, guest),
                ElementsAre(HasSubstr("dirty_expire_centisecs")));
    guest = good;
    guest.laptop = "1";
    EXPECT_THAT(Problems(mode, guest), ElementsAre(HasSubstr("laptop_mode")));
    guest = good;
    guest.pressure = "1";
    EXPECT_THAT(Problems(mode, guest),
                ElementsAre(HasSubstr("vfs_cache_pressure")));
    guest = good;
    guest.cpus = other.cpus;
    EXPECT_THAT(Problems(mode, guest), ElementsAre(HasSubstr("vCPUs")));
    guest = good;
    guest.cmdline = other.cmdline;
    EXPECT_THAT(Problems(mode, guest), ElementsAre(HasSubstr("dcfs_noisy=1")));
  }
}

TEST_F(KernelModeTest, AWordThatOnlyBeginsLikeTheKnobIsNotIt) {
  Guest guest = kNoisyGuest;
  guest.cmdline = "console=ttyS0 dcfs_noisy=10";
  EXPECT_THAT(Problems(KernelMode::kNoisy, guest),
              ElementsAre(HasSubstr("lacks dcfs_noisy=1")));
}

TEST_F(KernelModeTest, AGuestThatCannotBeReadIsInNone) {
  EXPECT_THAT(KernelModeProblems(KernelMode::kQuiet, root_),
              testing::Contains(HasSubstr("NOT_FOUND")));
}

}  // namespace
}  // namespace dcfs
