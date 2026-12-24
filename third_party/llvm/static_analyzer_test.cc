// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// A checker of ours can be registered with Clang's Static Analyzer without a
// plugin, and it runs: the libraries of //third_party/llvm:static_analyzer
// link, the analyzer is driven by tooling::runToolOnCodeWithArgs, and a
// path-sensitive checker reads the value the program state binds to an
// argument. Read at llvmorg-22.1.8: clang/unittests/StaticAnalyzer/
// CheckerRegistration.h (AnalysisASTConsumer::AddCheckerRegistrationFn,
// CreateAnalysisConsumer, CheckersAndPackages) and
// clang/include/clang/StaticAnalyzer/Core/CheckerRegistry.h (addChecker).

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "absl/base/no_destructor.h"
#include "clang/AST/ASTConsumer.h"
#include "clang/Basic/IdentifierTable.h"
#include "clang/Frontend/CompilerInstance.h"
#include "clang/Frontend/FrontendAction.h"
#include "clang/StaticAnalyzer/Core/AnalyzerOptions.h"
#include "clang/StaticAnalyzer/Core/Checker.h"
#include "clang/StaticAnalyzer/Core/PathSensitive/CallEvent.h"
#include "clang/StaticAnalyzer/Core/PathSensitive/CheckerContext.h"
#include "clang/StaticAnalyzer/Core/PathSensitive/SVals.h"
#include "clang/StaticAnalyzer/Frontend/AnalysisConsumer.h"
#include "clang/StaticAnalyzer/Frontend/CheckerRegistry.h"
#include "clang/Tooling/Tooling.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "llvm/ADT/StringRef.h"

namespace {

using clang::ento::CallEvent;
using clang::ento::CheckerContext;

// What the checker saw. The checker is built by the
// registry with no arguments, so this is where it leaves its findings.
absl::NoDestructor<std::vector<int64_t>> g_sent_values;

// Reports, for each call of send(), the value the state binds to its first
// argument.
class SendChecker : public clang::ento::Checker<clang::ento::check::PreCall> {
 public:
  static void checkPreCall(const CallEvent &call, CheckerContext &) {
    const clang::IdentifierInfo *callee = call.getCalleeIdentifier();
    if (callee == nullptr || callee->getName() != "send") {
      return;
    }
    auto value = call.getArgSVal(0).getAs<clang::ento::nonloc::ConcreteInt>();
    if (value) {
      g_sent_values->push_back(value->getValue()->getExtValue());
    }
  }
};

class SendAction : public clang::ASTFrontendAction {
 public:
  explicit SendAction(bool enabled) : enabled_(enabled) {}

 protected:
  std::unique_ptr<clang::ASTConsumer> CreateASTConsumer(
      clang::CompilerInstance &compiler, llvm::StringRef) override {
    std::unique_ptr<clang::ento::AnalysisASTConsumer> consumer =
        clang::ento::CreateAnalysisConsumer(compiler);
    consumer->AddCheckerRegistrationFn([](clang::ento::CheckerRegistry &r) {
      r.addChecker<SendChecker>("dcfs.Send", "the value sent", "");
    });
    if (enabled_) {
      compiler.getAnalyzerOpts().CheckersAndPackages = {{"dcfs.Send", true}};
    }
    return consumer;
  }

 private:
  bool enabled_;
};

constexpr char kCode[] =
    "void send(int);\n"
    "void f(void) { int x = 3; send(x); }\n"
    "void g(void) { send(7); }\n";

bool Analyze(bool enabled) {
  g_sent_values->clear();
  return clang::tooling::runToolOnCodeWithArgs(
      std::make_unique<SendAction>(enabled), kCode, {"-x", "c"}, "t.c");
}

TEST(StaticAnalyzerTest, EnabledCheckerSeesEachCallAndItsBoundValue) {
  ASSERT_TRUE(Analyze(true));
  // The analyzer visits g before f; the order is not the test's concern.
  EXPECT_THAT(*g_sent_values, testing::UnorderedElementsAre(3, 7));
}

TEST(StaticAnalyzerTest, RegisteredButNotEnabledCheckerSeesNothing) {
  ASSERT_TRUE(Analyze(false));
  EXPECT_TRUE(g_sent_values->empty());
}

}  // namespace
