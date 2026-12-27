// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/sqlite_proof/snapshot_text.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::HasSubstr;

constexpr std::string_view kModule =
    R"(@.str = private constant [3 x i8] c"ab\00", align 1
@count = internal global i32 7, align 4
@list = global { ptr, i64, [2 x i8] } { ptr @.str, i64 1, [2 x i8] undef }, align 8
@mine = internal thread_local global i64 0, align 8
@other = external global ptr
define internal i32 @old(i32 %a) {
  ret i32 %a
}
define ptr @proof_heap_malloc(i64 %n) {
  %a = call ptr @malloc(i64 %n)
  ret ptr %a
}
define i32 @main() {
  %a = call ptr @malloc(i64 8)
  %b = call i32 @old(i32 1)
  %c = call i32 @old.12(i32 1)
  ret i32 0
}
)";

// Two runs: they agree on `count`, the address, the number and three bytes of
// the block; the rest was never written.
std::vector<std::string> TwoRuns() {
  return {
      "G @count 4\nr 2a\n"
      "G @list 18\np @proof_block_0 16 10010\nr ffffffffffffffff\nr 0\n"
      "H @proof_block_0 24\nr 8\nr 33\nr 5a5a5a5a5a020001\n",
      "G @count 4\nr 2a\n"
      "G @list 18\np @proof_block_0 16 20010\nr ffffffffffffffff\nr a5a5\n"
      "H @proof_block_0 24\nr 8\nr 33\nr a5a5a5a5a5020001\n"};
}

TEST(NativeHalfTest, HasATableAndItsOwnHeap) {
  EXPECT_THAT(
      NativeHalf(kModule),
      IsOkAndHolds(AllOf(
          HasSubstr("define i32 @proof_main() {\n"
                    "  %a = call ptr @proof_heap_malloc(i64 8)"),
          HasSubstr("  %a = call ptr @proof_native_malloc(i64 %n)"),
          HasSubstr(
              "{ ptr @count, i64 ptrtoint (ptr getelementptr (i32, ptr null, "
              "i32 1) to i64), ptr @proof.name1, i64 1 }"),
          HasSubstr("(ptr getelementptr ({ ptr, i64, [2 x i8] }, ptr null"),
          HasSubstr("{ ptr @old, i64 1, ptr @proof.name3, i64 2 }"),
          HasSubstr("@proof.name0 = private constant [6 x i8] c\"@.str\\00\""),
          HasSubstr("@proof_table_size = constant i64 5\n"))));
}

TEST(NativeHalfTest, KnowsEachFormOfALine) {
  EXPECT_THAT(
      NativeHalf(R"(@llvm.used = appending global [1 x ptr] [ptr @a]
@same = alias i32, ptr @a
@a = global %"class.x y" zeroinitializer, align 8
@b = global <2 x i64> zeroinitializer, align 16
define void @f(ptr %p) {
  call void @free(ptr %p)
  ret void
}
)"),
      IsOkAndHolds(AllOf(
          HasSubstr("(ptr getelementptr (%\"class.x y\", ptr null, i32 1)"),
          HasSubstr("(ptr getelementptr (<2 x i64>, ptr null, i32 1)"),
          HasSubstr("  call void @proof_heap_free(ptr %p)"),
          HasSubstr("@proof_table_size = constant i64 3\n"))));
  EXPECT_THAT(
      NativeHalf("define void @f() {\n"),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("no end of")));
}

TEST(ProofHalfTest, StartsFromTheDumps) {
  EXPECT_THAT(
      ProofHalf(kModule, kModule, TwoRuns(), {{"old=proof_new"}}),
      IsOkAndHolds(AllOf(
          HasSubstr("@.str = private constant [3 x i8] c\"ab\\00\", align 1\n"),
          HasSubstr("@count = internal global <{ i8, i8, i8, i8 }> "
                    "<{ i8 42, i8 0, i8 0, i8 0 }>, align 4\n"),
          HasSubstr("<{ ptr getelementptr (i8, ptr @proof_block_0, i64 16), "
                    "i64 -1, [2 x i8] undef }>, align 8\n"),
          HasSubstr("@mine = internal thread_local global i64 0, align 8\n"),
          HasSubstr("@proof_block_0 = global <{ i64, i64, i8, i8, i8, "
                    "[5 x i8] }> <{ i64 8, i64 51, i8 1, i8 0, i8 2, "
                    "[5 x i8] undef }>, align 16\n"),
          HasSubstr("define internal i32 @old(i32 %a) {"),
          HasSubstr("  %b = call i32 @proof_new(i32 1)"),
          HasSubstr("  %c = call i32 @proof_new(i32 1)"),
          HasSubstr("  %a = call ptr @malloc(i64 %n)"),
          HasSubstr("  %a = call ptr @proof_heap_malloc(i64 8)"))));
}

TEST(ProofHalfTest, ManyZerosAreOneField) {
  std::vector<std::string> runs = {
      "G @count 4\nr 0\nH @proof_block_0 40\nr 0\nr 0\nr 0\nr 0\nr 0\n"};
  EXPECT_THAT(ProofHalf(kModule, kModule, runs, {}),
              IsOkAndHolds(HasSubstr("@proof_block_0 = global <{ [40 x i8] }> "
                                     "<{ [40 x i8] zeroinitializer }>")));
}

TEST(ProofHalfTest, AFewZerosAreFieldsAndAnAlignmentIsAlwaysThere) {
  EXPECT_THAT(ProofHalf("@a = global [2 x i64] undef\n", "",
                        std::vector<std::string>{"G @a 16\nr 0\nr 1\n"}, {}),
              IsOkAndHolds(
                  "@a = global <{ i64, i64 }> <{ i64 0, i64 1 }>, align 16\n"));
}

// What is left of an address of something gone, or the address of something
// that the table lacks: not zero, which a check for null would take for null.
TEST(ProofHalfTest, AWordThatIsAnAddressInOneRunOnlyIsUndefinedWhereItDiffers) {
  std::vector<std::string> runs = {"H @proof_block_0 8\nr 7f0010\n",
                                   "H @proof_block_0 8\np @count 0 550010\n"};
  EXPECT_THAT(ProofHalf(kModule, kModule, runs, {}),
              IsOkAndHolds(HasSubstr(
                  "@proof_block_0 = global <{ i8, i8, [1 x i8], i8, i8, i8, "
                  "i8, i8 }> <{ i8 16, i8 0, [1 x i8] undef, i8 0, ")));
}

// A number of two bytes beside what is left of an address: the word looks like
// an address, here of two things, and the number is what it is.
TEST(ProofHalfTest, ANumberBesideWhatIsLeftOfAnAddressIsKept) {
  std::vector<std::string> runs = {
      "H @proof_block_0 8\np @count 1 550000010003\n",
      "H @proof_block_0 8\np @list 2 560000020003\n"};
  EXPECT_THAT(
      ProofHalf(kModule, kModule, runs, {}),
      IsOkAndHolds(HasSubstr(
          "@proof_block_0 = global <{ i8, i8, [1 x i8], i8, i8, [1 x i8], i8, "
          "i8 }> <{ i8 3, i8 0, [1 x i8] undef, i8 0, i8 0, [1 x i8] undef, "
          "i8 0, i8 0 }>")));
}

// The same object, but another byte of it: no address that the runs agree on.
TEST(ProofHalfTest, AnAddressOfAnotherByteIsUndefinedWhereItDiffers) {
  std::vector<std::string> runs = {"H @proof_block_0 8\np @list 1 10\n",
                                   "H @proof_block_0 8\np @list 2 11\n"};
  EXPECT_THAT(
      ProofHalf(kModule, kModule, runs, {}),
      IsOkAndHolds(HasSubstr("@proof_block_0 = global <{ [1 x i8], i8, ")));
}

TEST(ProofHalfTest, RefusesADumpThatIsNone) {
  auto refuses = [](std::string_view what) {
    return StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr(what));
  };
  auto half = [](const std::vector<std::string> &runs) {
    return ProofHalf(kModule, kModule, runs, {});
  };
  EXPECT_THAT(half({"X @count 4\nr 1"}), refuses("other objects at line 0"));
  EXPECT_THAT(half({"G @count 4\nz"}), refuses("no word of a dump: z"));
  EXPECT_THAT(half({"G @count 4\nr 1", "G @count 4\nz"}),
              refuses("no word of a dump: z"));
  EXPECT_THAT(half({"G @count 4\nr 10000000000000000"}),
              refuses("no word of a dump: r 1"));
}

TEST(ProofHalfTest, RefusesAModuleThatIsNone) {
  constexpr std::string_view kOpen = "@open = global [3 x i8 undef\n";
  std::vector<std::string> runs = {"H @proof_block_0 8\nr 1"};
  auto refuses = [](std::string_view what) {
    return StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr(what));
  };
  auto half = [&](std::string_view proved, std::string_view native) {
    return ProofHalf(proved, native, runs, {});
  };
  EXPECT_THAT(half(kOpen, kModule), refuses("an open bracket"));
  EXPECT_THAT(half(kModule, kOpen), refuses("an open bracket"));
  EXPECT_THAT(half("define void @f() {\n", ""), refuses("no end of"));
}

TEST(ProofHalfTest, TheSetupMayHaveGlobalsOfItsOwn) {
  std::vector<std::string> runs = TwoRuns();
  ASSERT_OK_AND_ASSIGN(std::string half, ProofHalf(kModule, kModule, runs, {}));
  EXPECT_THAT(
      ProofHalf(kModule, absl::StrCat(kModule, "@setup = constant i32 1\n"),
                runs, {}),
      IsOkAndHolds(half));
}

TEST(ProofHalfTest, RefusesWhatDoesNotFit) {
  std::vector<std::string> runs = TwoRuns();
  EXPECT_THAT(ProofHalf(kModule, "@.str = constant i32 1, align 4\n", runs, {}),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("@.str")));
  EXPECT_THAT(ProofHalf("@.str = constant i32 1, align 4\n", "", runs, {}),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("the proof's module has no ")));
  EXPECT_THAT(ProofHalf("@count = external global i32\n", "",
                        std::vector<std::string>{"G @count 4\nr 1"}, {}),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       "the proof's module has no @count"));
  EXPECT_THAT(ProofHalf(kModule, kModule, {}, {}),
              StatusIs(absl::StatusCode::kInvalidArgument, "no dump"));
  EXPECT_THAT(ProofHalf(kModule, kModule, runs, {{"gone=proof_new"}}),
              StatusIs(absl::StatusCode::kInvalidArgument, "no call of gone"));
  runs[1] = "G @list 4\nr 2a\n";
  EXPECT_THAT(ProofHalf(kModule, kModule, runs, {}),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       "dumps of different lengths"));
  EXPECT_THAT(
      ProofHalf(kModule, kModule,
                std::vector<std::string>{"G @count 4\nr 1", "G @list 4\nr 1"},
                {}),
      StatusIs(absl::StatusCode::kInvalidArgument,
               HasSubstr("the dumps have other objects at line 0")));
  EXPECT_THAT(ProofHalf(kModule, kModule,
                        std::vector<std::string>{"G @count 16\nr 1"}, {}),
              StatusIs(absl::StatusCode::kInvalidArgument, "a short dump"));
}

}  // namespace
}  // namespace dcfs
