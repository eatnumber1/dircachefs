// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "third_party/linux/qemu_boot_needs.h"

#include <array>
#include <string>
#include <string_view>

#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs::linux_boot {
namespace {

using ::testing::AllOf;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

constexpr std::string_view kProvides =
    "# the needs\n"
    "\n"
    "aio | CONFIG_AIO=y\n"
    "kprobes | CONFIG_KPROBE_EVENTS=y\n"
    "fscrypt | CONFIG_FS_ENCRYPTION=y\n";
constexpr std::array<std::string_view, 1> kExempt = {"fscrypt"};

TEST(NeedProblemsTest, TheProvidedNeedsLessTheExemptOnesThatWorkPass) {
  EXPECT_THAT(NeedProblems("QEMU-BOOT-RELEASE [6.18]\r\n"
                           "QEMU-BOOT-NEED-AIO [works]\r\n"
                           "QEMU-BOOT-NEED-KPROBES [works]\r\n"
                           "QEMU-BOOT-USERSPACE\r\n",
                           kProvides, kExempt),
              IsEmpty());
}

TEST(NeedProblemsTest, ACheckThatDoesNotWorkIsAProblemWithItsReason) {
  EXPECT_THAT(NeedProblems("QEMU-BOOT-NEED-AIO [works]\n"
                           "QEMU-BOOT-NEED-KPROBES [mount: No such file]\n",
                           kProvides, kExempt),
              ElementsAre(AllOf(HasSubstr("kprobes"),
                                HasSubstr("mount: No such file"))));
}

TEST(NeedProblemsTest, ACheckOfANeedThatIsNotExpectedIsAProblem) {
  // Exempt: the guest has a check the test does not know about.
  EXPECT_THAT(
      NeedProblems("QEMU-BOOT-NEED-AIO [works]\n"
                   "QEMU-BOOT-NEED-KPROBES [works]\n"
                   "QEMU-BOOT-NEED-FSCRYPT [works]\n",
                   kProvides, kExempt),
      ElementsAre(AllOf(HasSubstr("fscrypt"), HasSubstr("not expected"))));
  // Not provided at all.
  EXPECT_THAT(NeedProblems("QEMU-BOOT-NEED-AIO [works]\n"
                           "QEMU-BOOT-NEED-KPROBES [works]\n"
                           "QEMU-BOOT-NEED-RSEQ [works]\n",
                           kProvides, kExempt),
              ElementsAre(AllOf(HasSubstr("rseq"), HasSubstr("not expected"))));
}

TEST(NeedProblemsTest, AProvidedNeedWithNeitherACheckNorAnExemptionIsAProblem) {
  EXPECT_THAT(
      NeedProblems("QEMU-BOOT-NEED-AIO [works]\n", kProvides, kExempt),
      ElementsAre(AllOf(HasSubstr("kprobes"),
                        HasSubstr("neither a check nor an exemption"))));
}

TEST(NeedProblemsTest, ANeedWithTwoLinesIsAProblemWhateverTheOrder) {
  // A failure followed by a success must not read as a success.
  EXPECT_THAT(NeedProblems("QEMU-BOOT-NEED-AIO [works]\n"
                           "QEMU-BOOT-NEED-KPROBES [bpf: unimplemented]\n"
                           "QEMU-BOOT-NEED-KPROBES [works]\n",
                           kProvides, kExempt),
              Contains(AllOf(HasSubstr("kprobes"), HasSubstr("two lines"))));
}

TEST(NeedProblemsTest, ALineOfANeedThatDoesNotParseIsAProblem) {
  for (std::string_view line :
       {"QEMU-BOOT-NEED-KPROBES works", "QEMU-BOOT-NEED-KPROBES [works",
        "QEMU-BOOT-NEED-KPROBES", "QEMU-BOOT-NEED- []"}) {
    std::string output =
        absl::StrCat("QEMU-BOOT-NEED-AIO [works]\n", line, "\n");
    EXPECT_THAT(NeedProblems(output, kProvides, kExempt),
                Contains(HasSubstr("does not parse")))
        << line;
  }
}

}  // namespace
}  // namespace dcfs::linux_boot
