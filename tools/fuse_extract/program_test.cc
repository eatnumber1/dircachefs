// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// Which functions are fs/fuse's, by what file, in every unit (program.h).
#include "tools/fuse_extract/program.h"

#include <memory>
#include <string>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/Decl.h"
#include "clang/AST/DeclBase.h"
#include "clang/Frontend/ASTUnit.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/fuse_extract/analysis.h"

namespace dcfs {
namespace {

using ::testing::Contains;
using ::testing::IsEmpty;
using ::testing::NotNull;

TEST(FuseProgramTest, AFunctionIsKnownByItsFileInTheTree) {
  absl::StatusOr<std::unique_ptr<clang::ASTUnit>> unit = ParseUnit(
      "int f(void) { return 1; }\n# 1 \"/src/include/linux/x.h\"\n"
      "static int g(void) { return 2; }",
      {"-std=gnu11"}, "/src/fs/fuse/dev.c");
  ASSERT_THAT(unit, absl_testing::IsOk());
  std::vector<clang::ASTContext *> units = {&(*unit)->getASTContext()};
  FuseProgram program(units, "/src");
  ASSERT_EQ(program.functions().size(), 1U);
  EXPECT_EQ(program.functions().front()->where, "fs/fuse/dev.c:f");
  EXPECT_THAT(program.Ours(program.functions().front()->decl), NotNull());
  // Clang's own types are in no file.
  std::vector<std::string> files;
  for (const clang::Decl *decl :
       units.front()->getTranslationUnitDecl()->decls()) {
    files.push_back(program.FileOf(decl));
  }
  EXPECT_THAT(files, Contains(IsEmpty()));
  EXPECT_THAT(files, Contains("include/linux/x.h"));
}

}  // namespace
}  // namespace dcfs
