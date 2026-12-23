// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/mount_context.h"

#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::Eq;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::Not;
using ::testing::Optional;

// The value goes to libfuse in double quotes, so that the kernel's SELinux
// parser keeps an MLS range with its comma whole, and `\` and `,` are
// escaped for libfuse itself, which turns them back before it appends the
// option to the kernel's data.
// The value is quoted and otherwise as written: the mount's data reaches the
// kernel as dcfs makes it, with nothing between to unescape.
TEST(ContextMountOptionTest, TheValueIsQuotedAsTheKernelReadsIt) {
  EXPECT_THAT(ContextMountOption("system_u:object_r:t:s0"),
              IsOkAndHolds(R"(context="system_u:object_r:t:s0")"));
  EXPECT_THAT(ContextMountOption("system_u:object_r:t:s0:c1,c2"),
              IsOkAndHolds(R"(context="system_u:object_r:t:s0:c1,c2")"));
  EXPECT_THAT(ContextMountOption(R"(a\b)"), IsOkAndHolds(R"(context="a\b")"));
}

TEST(ContextMountOptionTest, EmptyAndQuotedValuesAreRefused) {
  EXPECT_THAT(ContextMountOption(""),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("dcfs.context needs a label")));
  EXPECT_THAT(
      ContextMountOption(R"(a"b)"),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("double quote")));
}

// /sys/kernel/security/lsm lists the active modules, comma separated, with a
// newline at the end.
TEST(SelinuxStateTest, ItIsFromTheListOfActiveModules) {
  EXPECT_EQ(SelinuxStateOf("lockdown,capability,selinux,bpf\n"),
            SelinuxState::kActive);
  EXPECT_EQ(SelinuxStateOf("selinux"), SelinuxState::kActive);
  EXPECT_EQ(SelinuxStateOf("capability,landlock,yama,apparmor\n"),
            SelinuxState::kInactive);
  EXPECT_EQ(SelinuxStateOf("notselinux,selinuxish\n"), SelinuxState::kInactive);
  EXPECT_EQ(SelinuxStateOf(""), SelinuxState::kInactive);
}

// Not being able to observe is not "inactive": securityfs may not be mounted.
TEST(SelinuxStateTest, AnUnreadableListIsUnknown) {
  EXPECT_EQ(SelinuxStateOf(std::nullopt), SelinuxState::kUnknown);
}

TEST(CheckContextCanApplyTest, OnlyAKnownInactiveSelinuxIsRefused) {
  EXPECT_THAT(CheckContextCanApply(SelinuxState::kActive), IsOk());
  EXPECT_THAT(CheckContextCanApply(SelinuxState::kUnknown), IsOk());
  EXPECT_THAT(CheckContextCanApply(SelinuxState::kInactive),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       AllOf(HasSubstr("dcfs.context"),
                             HasSubstr("SELinux is not an active"))));
}

// What the active modules read as, and whether they were read.
class FakeModules {
 public:
  explicit FakeModules(absl::StatusOr<std::string> modules)
      : modules_(std::move(modules)) {}
  absl::StatusOr<std::string> operator()() {
    read_ = true;
    return modules_;
  }
  bool read() const { return read_; }

 private:
  absl::StatusOr<std::string> modules_;
  bool read_ = false;
};

// Matches the optional ContextChoice of `option` and `state`.
auto ChoiceIs(std::string_view option, SelinuxState state) {
  return Optional(AllOf(Field("option", &ContextChoice::option, Eq(option)),
                        Field("state", &ContextChoice::state, state)));
}

// The label is read for only when there is one, and the list of modules is
// the three cases of /sys/kernel/security/lsm.
TEST(ChooseContextTest, NoLabelIsNoChoiceAndReadsNothing) {
  FakeModules modules(std::string("selinux"));
  EXPECT_THAT(ChooseContext(std::nullopt, modules),
              IsOkAndHolds(Eq(std::nullopt)));
  EXPECT_FALSE(modules.read());
}

TEST(ChooseContextTest, TheThreeStatesOfTheActiveModules) {
  FakeModules active(std::string("bpf,selinux\n"));
  EXPECT_THAT(ChooseContext("system_u:object_r:t:s0", active),
              IsOkAndHolds(ChoiceIs(R"(context="system_u:object_r:t:s0")",
                                    SelinuxState::kActive)));
  EXPECT_TRUE(active.read());

  FakeModules unknown(absl::NotFoundError("no securityfs"));
  EXPECT_THAT(ChooseContext("system_u:object_r:t:s0", unknown),
              IsOkAndHolds(ChoiceIs(R"(context="system_u:object_r:t:s0")",
                                    SelinuxState::kUnknown)));

  FakeModules inactive(std::string("capability,yama\n"));
  EXPECT_THAT(ChooseContext("system_u:object_r:t:s0", inactive),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("SELinux is not an active")));
}

TEST(ChooseContextTest, ABadLabelIsRefusedBeforeTheModulesAreRead) {
  FakeModules modules(std::string("selinux"));
  EXPECT_THAT(
      ChooseContext(R"(a"b)", modules),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("double quote")));
  EXPECT_FALSE(modules.read());
}

TEST(ExplainContextFailureTest, TheKernelsRefusalNamesTheOption) {
  absl::Status kernel = absl::InvalidArgumentError("mount(2): EINVAL");
  absl::Status unknown = ExplainContextFailure(
      kernel, ContextChoice{.option = "x", .state = SelinuxState::kUnknown});
  EXPECT_THAT(unknown, StatusIs(absl::StatusCode::kInvalidArgument,
                                AllOf(HasSubstr("dcfs.context"),
                                      HasSubstr("mount(2): EINVAL"),
                                      HasSubstr("could not be confirmed"))));
  absl::Status active = ExplainContextFailure(
      kernel, ContextChoice{.option = "x", .state = SelinuxState::kActive});
  EXPECT_THAT(active,
              StatusIs(absl::StatusCode::kInvalidArgument,
                       AllOf(HasSubstr("dcfs.context"),
                             Not(HasSubstr("could not be confirmed")))));
}

// A mount without dcfs.context fails as it is: nothing of the label.
TEST(ExplainContextFailureTest, NoContextLeavesTheFailureAlone) {
  absl::Status kernel = absl::InvalidArgumentError("mount(2): EINVAL");
  absl::Status unchanged = ExplainContextFailure(kernel, std::nullopt);
  EXPECT_THAT(unchanged, StatusIs(absl::StatusCode::kInvalidArgument,
                                  AllOf(HasSubstr("mount(2): EINVAL"),
                                        Not(HasSubstr("dcfs.context")))));
}

}  // namespace
}  // namespace dcfs
