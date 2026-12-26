// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/dedup/defined_functions.h"

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_join.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "clang/AST/ASTConsumer.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/Decl.h"
#include "clang/AST/DynamicRecursiveASTVisitor.h"
#include "clang/AST/Stmt.h"
#include "clang/Basic/FileManager.h"
#include "clang/Basic/FileSystemOptions.h"
#include "clang/Basic/SourceLocation.h"
#include "clang/Basic/SourceManager.h"
#include "clang/Basic/TokenKinds.h"
#include "clang/Frontend/CompilerInstance.h"
#include "clang/Frontend/FrontendAction.h"
#include "clang/Lex/Lexer.h"
#include "clang/Lex/Token.h"
#include "clang/Tooling/Tooling.h"
#include "llvm/ADT/IntrusiveRefCntPtr.h"
#include "llvm/ADT/StringRef.h"
#include "tools/dedup/similar_functions.h"

namespace dcfs {
namespace {

// The class of `token` (FunctionTokens::tokens), or its text.
std::string TokenClass(const clang::Token &token, clang::ASTContext &context) {
  if (clang::tok::isStringLiteral(token.getKind())) return "STR";
  if (token.is(clang::tok::numeric_constant)) return "NUM";
  if (token.isOneOf(clang::tok::char_constant, clang::tok::wide_char_constant,
                    clang::tok::utf8_char_constant,
                    clang::tok::utf16_char_constant,
                    clang::tok::utf32_char_constant)) {
    return "CHR";
  }
  std::string text = clang::Lexer::getSpelling(
      token, context.getSourceManager(), context.getLangOpts());
  if (token.is(clang::tok::raw_identifier) &&
      !context.Idents.get(text).isKeyword(context.getLangOpts())) {
    return "ID";
  }
  return text;
}

// The classes of the tokens from `begin` to the one at `end`. A qualified name
// is one ID, so that a copy in another namespace is the same.
std::vector<std::string> TokensBetween(clang::SourceLocation begin,
                                       clang::SourceLocation end,
                                       clang::ASTContext &context) {
  const clang::SourceManager &sources = context.getSourceManager();
  std::vector<std::string> tokens;
  bool qualified = false;
  constexpr bool kSkipSpace = true;
  std::optional<clang::Token> token(std::in_place);
  bool unreadable = clang::Lexer::getRawToken(
      begin, *token, sources, context.getLangOpts(), kSkipSpace);
  if (unreadable) return {};
  while (token.has_value() &&
         !sources.isBeforeInTranslationUnit(end, token->getLocation())) {
    std::string next = TokenClass(*token, context);
    if (next == "::") {
      qualified = true;
    } else {
      // The first token, which no "::" is, is always taken.
      if (!qualified || next != "ID" || tokens.back() != "ID") {
        tokens.push_back(std::move(next));
      }
      qualified = false;
    }
    token = clang::Lexer::findNextToken(token->getLocation(), sources,
                                        context.getLangOpts());
  }
  return tokens;
}

class FunctionCollector final : public clang::DynamicRecursiveASTVisitor {
 public:
  FunctionCollector(clang::ASTContext &context,
                    std::vector<FunctionTokens> &functions)
      : context_(context), functions_(functions) {}

  bool VisitFunctionDecl(clang::FunctionDecl *absl_nonnull function) override {
    if (!function->doesThisDeclarationHaveABody()) return true;
    const clang::Stmt *body = function->getBody();
    const clang::SourceManager &sources = context_.getSourceManager();
    clang::SourceLocation begin = sources.getFileLoc(body->getBeginLoc());
    clang::SourceLocation end = sources.getFileLoc(body->getEndLoc());
    // A header found through `-I.` or `-iquote .` has a "./" before it.
    std::string path(absl::StripPrefix(sources.getFilename(begin).str(), "./"));
    if (!IsOurs(path)) return true;
    std::string name = function->getQualifiedNameAsString();
    functions_.push_back(
        {.path = std::move(path),
         .first_line = static_cast<int>(sources.getSpellingLineNumber(begin)),
         .last_line = static_cast<int>(sources.getSpellingLineNumber(end)),
         .name = std::string(absl::StripSuffix(name, "::TestBody")),
         .tokens = TokensBetween(begin, end, context_)});
    return true;
  }

 private:
  clang::ASTContext &context_;
  std::vector<FunctionTokens> &functions_;
};

class CollectingConsumer final : public clang::ASTConsumer {
 public:
  explicit CollectingConsumer(std::vector<FunctionTokens> &functions)
      : functions_(functions) {}

  void HandleTranslationUnit(clang::ASTContext &context) override {
    FunctionCollector(context, functions_)
        .TraverseDecl(context.getTranslationUnitDecl());
  }

 private:
  std::vector<FunctionTokens> &functions_;
};

class CollectingAction final : public clang::ASTFrontendAction {
 public:
  explicit CollectingAction(std::vector<FunctionTokens> &functions)
      : functions_(functions) {}

 protected:
  absl_nonnull std::unique_ptr<clang::ASTConsumer> CreateASTConsumer(
      clang::CompilerInstance & /*compiler*/,
      llvm::StringRef /*file*/) override {
    return std::make_unique<CollectingConsumer>(functions_);
  }

 private:
  std::vector<FunctionTokens> &functions_;
};

}  // namespace

absl::StatusOr<std::vector<FunctionTokens>> DefinedFunctions(
    const std::vector<std::string> &command) {
  std::vector<FunctionTokens> functions;
  llvm::IntrusiveRefCntPtr<clang::FileManager> files =
      llvm::makeIntrusiveRefCnt<clang::FileManager>(clang::FileSystemOptions());
  clang::tooling::ToolInvocation invocation(
      command, std::make_unique<CollectingAction>(functions), files.get());
  // Clang has said why on standard error.
  if (!invocation.run()) {
    return InvalidArgumentErrorBuilder()
           << "clang refuses " << absl::StrJoin(command, " ");
  }
  return functions;
}

bool IsOurs(std::string_view path) {
  return !path.starts_with('/') && !path.starts_with("external/") &&
         !path.starts_with("bazel-out/");
}

}  // namespace dcfs
