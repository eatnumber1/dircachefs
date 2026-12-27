// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/sqlite_proof/module_text.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::Not;

// TextForCrux of a function `@f` whose body is `lines`.
absl::StatusOr<std::string> Body(std::string_view lines) {
  return TextForCrux(
      absl::StrCat("define void @f(ptr %p) {\nentry:\n", lines, "\n}\n"));
}

TEST(SplitAtCommasTest, KeepsWhatIsBracketedOrQuoted) {
  EXPECT_THAT(
      SplitAtCommas(R"(ptr @a, i32 (i32, ptr) %b, [2 x i8] c"x,", i64 1)"),
      IsOkAndHolds(ElementsAre("ptr @a", "i32 (i32, ptr) %b",
                               R"([2 x i8] c"x,")", "i64 1")));
  EXPECT_THAT(SplitAtCommas(""), IsOkAndHolds(ElementsAre()));
  EXPECT_THAT(SplitAtCommas("i32 (i32"),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(FunctionNameTest, TakesQuotedNames) {
  EXPECT_EQ(FunctionName("define internal i32 @f.1(ptr %p) {"), "@f.1");
  EXPECT_EQ(FunctionName(R"(define void @"$_0::x"() {)"), R"(@"$_0::x")");
  EXPECT_EQ(FunctionName("; no function"), "");
}

TEST(RewriteFunctionsTest, AFunctionWithNoEndIsAnError) {
  EXPECT_THAT(RewriteFunctions(
                  "define void @f() {\n  ret void\n",
                  [](std::vector<std::string> &) { return absl::OkStatus(); }),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(TextForCruxTest, UnsetPartsAreAnyValue) {
  EXPECT_THAT(Body("  %a = insertvalue { ptr, i64 } poison, ptr %p, 0"),
              IsOkAndHolds(HasSubstr("{ ptr, i64 } undef, ptr %p, 0")));
  EXPECT_THAT(Body("  %a = insertelement <2 x i64> poison, i64 1, i64 0"),
              IsOkAndHolds(HasSubstr("insertelement <2 x i64> undef, i64 1")));
}

TEST(TextForCruxTest, AShiftOfAByteAloneMayLoseBits) {
  EXPECT_THAT(Body("  %b = lshr exact i8 %a, 1"),
              IsOkAndHolds(HasSubstr("  %b = lshr i8 %a, 1\n")));
  EXPECT_THAT(Body("  %b = lshr exact i64 %a, 3"),
              IsOkAndHolds(HasSubstr("  %b = lshr exact i64 %a, 3\n")));
}

TEST(TextForCruxTest, BundlesAndBarriersGo) {
  EXPECT_THAT(
      Body(R"(  call void @llvm.assume(i1 true) [ "align"(ptr %p, i64 8) ])"),
      IsOkAndHolds(HasSubstr("call void @llvm.assume(i1 true)\n")));
  EXPECT_THAT(
      Body(R"(  %b = tail call noundef i64 asm "", "=r,0,~{fpsr}"(i64 %a) #1)"),
      IsOkAndHolds(HasSubstr("  %b = or i64 %a, 0\n")));
}

TEST(TextForCruxTest, SqliteTransientIsAnObject) {
  EXPECT_THAT(Body("  %a = icmp eq ptr %p, inttoptr (i64 -1 to ptr)"),
              IsOkAndHolds(HasSubstr("icmp eq ptr %p, @proof_minus_one")));
}

// A call lays the variable arguments out where va_start of the function then
// finds them: 8 bytes each, a long double 16 and aligned.
TEST(TextForCruxTest, VariableArgumentsAreAPointer) {
  absl::StatusOr<std::string> text =
      TextForCrux(R"(declare i32 @printf(ptr, ...)
define i32 @sum(i32 noundef %n, ...) {
  %list = alloca [1 x %va], align 16
  call void @llvm.va_start.p0(ptr %list)
  call void @llvm.va_end.p0(ptr %list)
  ret i32 0
}
define void @f(ptr %p) {
entry:
  %a = tail call i32 (i32, ...) @sum(i32 noundef 2, i32 noundef signext 7, x86_fp80 noundef %x)
  %b = call i32 (ptr, ...) @printf(ptr %p, i32 7)
  %c = call i32 (i32, ...) %p(i32 1)
  ret void
}
)");
  ASSERT_THAT(text, IsOk());
  EXPECT_THAT(
      *text,
      AllOf(
          HasSubstr("define i32 @sum(i32 noundef %n, ptr %proof.va) {"),
          HasSubstr("getelementptr i8, ptr %list, i64 8\n"),
          HasSubstr("store ptr %proof.va, ptr "),
          Not(HasSubstr("call void @llvm.va_")),
          HasSubstr("entry:\n  %proof.va.buf = alloca [32 x i8], align 16"),
          HasSubstr("getelementptr i8, ptr %proof.va.buf, i64 0\n"),
          HasSubstr("  store i32 7, ptr "),
          HasSubstr("getelementptr i8, ptr %proof.va.buf, i64 16\n"),
          HasSubstr("  store x86_fp80 %x, ptr "),
          HasSubstr("  %a = call i32 @sum(i32 noundef 2, ptr %proof.va.buf)\n"),
          // The C library's keeps its own way.
          HasSubstr("  %b = call i32 (ptr, ...) @printf(ptr %p, i32 7)\n"),
          HasSubstr("  %c = call i32 %p(i32 1, ptr %proof.va.buf)\n")));
}

TEST(TextForCruxTest, AVariableArgumentOfAnUnknownTypeIsAnError) {
  EXPECT_THAT(
      Body("  call void (i32, ...) %p(i32 1, <2 x i64> %v)"),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("<2 x i64> %v")));
}

TEST(TextForCruxTest, ACallWithAnOpenBracketIsAnError) {
  for (std::string_view call : {"  call void (i32 [, ...) %p(i32 1, i32 2)",
                                "  call void (i32, ...) %p(i32 1, i32 2"}) {
    EXPECT_THAT(Body(call), StatusIs(absl::StatusCode::kInvalidArgument,
                                     HasSubstr("an open bracket")));
  }
}

// The address goes with the prefetch only where nothing else has it.
TEST(TextForCruxTest, PrefetchesGo) {
  EXPECT_THAT(
      Body("  %1 = getelementptr i8, ptr %p, i64 64\n"
           "  %2 = getelementptr i8, ptr %1, i64 64\n"
           "  %3 = getelementptr i8, ptr %p, i64 8\n"
           "  call void @llvm.prefetch.p0(ptr %2, i32 0, i32 3, i32 1)\n"
           "  %4 = load i8, ptr %3, align 1"),
      IsOkAndHolds(AllOf(HasSubstr("  %1 = add i64 0, 0\n"),
                         HasSubstr("  %2 = add i64 0, 0\n"),
                         HasSubstr("  %3 = getelementptr i8, ptr %p, i64 8\n"),
                         Not(HasSubstr("prefetch")))));
}

TEST(TextForCruxTest, OrdersOfAddressesAreAsked) {
  EXPECT_THAT(
      Body("  %a = icmp uge ptr %p, %q\n"
           "  %b = icmp ult ptr %p, %q\n"
           "  %x = ptrtoint ptr %p to i64\n"
           "  %y = ptrtoint ptr %q to i64\n"
           "  %c = icmp ugt i64 %x, %y\n"
           "  %d = icmp ugt i64 %x, %n\n"
           "  %e = icmp ugt i64 %n, %x"),
      IsOkAndHolds(
          AllOf(HasSubstr("%a = call i1 @proof_address_from(ptr %p, ptr %q)"),
                HasSubstr("%b = call i1 @proof_address_above(ptr %q, ptr %p)"),
                HasSubstr("%c = call i1 @proof_address_above(ptr %p, ptr %q)"),
                HasSubstr("%d = icmp ugt i64 %x, %n"),
                HasSubstr("%e = icmp ugt i64 %n, %x"))));
}

TEST(TextForCruxTest, CopiesThatMayBeOfNothingAreAsked) {
  constexpr std::string_view kOfEight =
      "  call void @llvm.memcpy.p0.p0.i64(ptr %p, ptr %q, i64 8, i1 false)";
  EXPECT_THAT(
      Body(absl::StrCat("  call void @llvm.memcpy.p0.p0.i64(ptr align 1 %p, "
                        "ptr %q, i64 %n, i1 false), !dbg !7\n"
                        "  tail call void @llvm.memmove.p0.p0.i64(ptr %p, "
                        "ptr @c, i64 %n, i1 false)\n",
                        kOfEight)),
      IsOkAndHolds(AllOf(
          HasSubstr("  call void @proof_memcpy(ptr align 1 %p, ptr %q, "
                    "i64 %n, i1 false), !dbg !7\n"),
          HasSubstr("  tail call void @proof_memmove(ptr %p, ptr @c, i64 %n, "
                    "i1 false)\n"),
          HasSubstr(kOfEight))));
}

// The function that answers has the order that crux is asked.
TEST(TextForCruxTest, TheAnswerToAnOrderIsLeft) {
  constexpr std::string_view kAnswer =
      "define i1 @proof_address_from(ptr %a, ptr %b) {\n"
      "  %c = icmp uge ptr %a, %b\n  ret i1 %c\n}\n";
  EXPECT_THAT(TextForCrux(kAnswer), IsOkAndHolds(kAnswer));
}

}  // namespace
}  // namespace dcfs
