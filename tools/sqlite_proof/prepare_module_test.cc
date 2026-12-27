// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Runs $PREPARE_MODULE, as snapshot_proof.bzl does, on small modules. What the
// two halves say is snapshot_text_test.cc's.
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::AllOf;
using ::testing::FieldsAre;
using ::testing::HasSubstr;

constexpr std::string_view kModule = R"(@count = global i32 7, align 4
define i32 @old() {
  ret i32 1
}
define i32 @main() {
  %a = call i32 @old()
  ret i32 0
}
)";
constexpr std::string_view kNoEnd = "define i32 @main() {\n  ret i32 0\n";

class PrepareModuleTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(work_, ScriptNewDirectory("work"));
    Put("module.ll", kModule);
    Put("no_end.ll", kNoEnd);
    Put("open.ll", "@open = global [3 x i8 zeroinitializer\n");
    Put("dump", "G @count 4\nr 2a\n");
  }

  std::string Path(std::string_view name) const {
    return absl::StrCat(work_, "/", name);
  }
  void Put(std::string_view name, std::string_view text) const {
    ASSERT_THAT(ScriptWriteFile(Path(name), text), IsOk());
  }
  // Runs the program with `mode`, the module, the output `out` and `others`.
  absl::StatusOr<ScriptOutcome> Prepare(
      std::string_view mode, std::string_view module,
      const std::vector<std::string> &others = {}) const {
    std::vector<std::string> arguments = {std::string(mode), Path(module),
                                          Path("out")};
    arguments.insert(arguments.end(), others.begin(), others.end());
    return RunScript(ScriptPathFromEnv("PREPARE_MODULE"), arguments);
  }

 private:
  std::string work_;
};

auto Refuses(std::string_view what) {
  return IsOkAndHolds(FieldsAre(1, HasSubstr(what)));
}

TEST_F(PrepareModuleTest, WritesTheNativeHalf) {
  EXPECT_THAT(Prepare("native", "module.ll"), IsOkAndHolds(FieldsAre(0, "")));
  EXPECT_THAT(ScriptReadFile(Path("out")),
              IsOkAndHolds(AllOf(HasSubstr("@proof_main("),
                                 HasSubstr("@proof_table = "))));
}

TEST_F(PrepareModuleTest, WritesTheProofHalf) {
  EXPECT_THAT(Prepare("proof", "module.ll",
                      {Path("module.ll"), Path("dump"), "old=proof_new"}),
              IsOkAndHolds(FieldsAre(0, "")));
  EXPECT_THAT(ScriptReadFile(Path("out")),
              IsOkAndHolds(AllOf(HasSubstr("<{ i8 42, i8 0, i8 0, i8 0 }>"),
                                 HasSubstr("call i32 @proof_new()"))));
}

TEST_F(PrepareModuleTest, SaysWhatItCannotDo) {
  EXPECT_THAT(RunScript(ScriptPathFromEnv("PREPARE_MODULE"), {"native"}),
              Refuses("usage: prepare_module"));
  EXPECT_THAT(Prepare("native", "absent"), Refuses("absent"));
  EXPECT_THAT(Prepare("native", "no_end.ll"), Refuses("no end of"));
  EXPECT_THAT(Prepare("native", "open.ll"), Refuses("an open bracket"));
  EXPECT_THAT(Prepare("proof", "module.ll"), Refuses("no SETUP"));
  EXPECT_THAT(Prepare("proof", "module.ll", {Path("absent")}),
              Refuses("absent"));
  EXPECT_THAT(Prepare("proof", "module.ll", {Path("no_end.ll")}),
              Refuses("no end of"));
  EXPECT_THAT(Prepare("proof", "module.ll", {Path("module.ll")}),
              Refuses("no dump"));
}

}  // namespace
}  // namespace dcfs
