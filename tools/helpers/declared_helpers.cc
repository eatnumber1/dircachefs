// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/helpers/declared_helpers.h"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/Attr.h"
#include "clang/AST/Decl.h"
#include "clang/AST/DeclBase.h"
#include "clang/AST/DeclCXX.h"
#include "clang/AST/DeclTemplate.h"
#include "clang/AST/RawCommentList.h"
#include "clang/Basic/IdentifierTable.h"
#include "clang/Basic/SourceLocation.h"
#include "clang/Basic/SourceManager.h"
#include "clang/Basic/Specifiers.h"
#include "clang/Frontend/CompilerInstance.h"
#include "clang/Lex/Lexer.h"
#include "clang/Lex/MacroInfo.h"
#include "clang/Lex/Preprocessor.h"
#include "clang/Lex/Token.h"
#include "llvm/Support/Casting.h"
#include "tools/dedup/parsed_source.h"
#include "tools/helpers/helper.h"

namespace dcfs {
namespace {

// The first sentence of a comment's text, on one line: what is before a blank
// line, up to a full stop that no small letter follows ("e.g. this").
std::string FirstSentence(std::string_view comment) {
  std::vector<std::string_view> lines;
  for (std::string_view line : absl::StrSplit(comment, '\n')) {
    line = absl::StripAsciiWhitespace(line);
    if (line.starts_with("NOLINT")) continue;  // for clang-tidy
    if (line.empty()) break;
    lines.push_back(line);
  }
  std::string text = absl::StrJoin(lines, " ");
  absl::RemoveExtraAsciiWhitespace(&text);
  for (size_t stop = text.find(". "); stop != std::string::npos;
       stop = text.find(". ", stop + 1)) {
    if (!absl::ascii_islower(static_cast<unsigned char>(text[stop + 2]))) {
      return text.substr(0, stop + 1);
    }
  }
  return text;
}

class HelperCollector {
 public:
  HelperCollector(std::string_view header, std::string_view target,
                  clang::CompilerInstance &compiler,
                  std::vector<Helper> &helpers)
      : header_(header),
        target_(target),
        preprocessor_(compiler.getPreprocessor()),
        context_(compiler.getASTContext()),
        sources_(compiler.getSourceManager()),
        helpers_(helpers) {
    const auto *comments =
        context_.Comments.getCommentsInFile(sources_.getMainFileID());
    if (comments == nullptr) return;
    for (const auto &[offset, comment] : *comments) {
      clang::SourceLocation begin = comment->getBeginLoc();
      // One after code is of that code.
      if (clang::Lexer::getIndentationForLine(begin, sources_).size() + 1 !=
          sources_.getSpellingColumnNumber(begin)) {
        continue;
      }
      comments_[LineOf(comment->getEndLoc())] = FirstSentence(
          comment->getFormattedText(sources_, context_.getDiagnostics()));
    }
  }

  void Collect() {
    std::vector<const clang::DeclContext *> spaces = {
        context_.getTranslationUnitDecl()};
    while (!spaces.empty()) {
      const clang::DeclContext *space = spaces.back();
      spaces.pop_back();
      for (const clang::Decl *member : space->decls()) {
        if (!IsPublic(*member)) continue;
        if (const clang::DeclContext *members = AddMember(*member);
            members != nullptr) {
          spaces.push_back(members);
        }
      }
    }
    for (const auto &[name, state] : preprocessor_.macros()) AddMacro(*name);
    std::ranges::stable_sort(helpers_, {}, &Helper::line);
  }

 private:
  int LineOf(clang::SourceLocation location) const {
    return static_cast<int>(sources_.getExpansionLineNumber(location));
  }

  // Whether `location` is in the header itself. SourceManager::isInMainFile
  // says so of the macros that the compiler predefines too.
  bool IsHere(clang::SourceLocation location) const {
    return sources_.getFileID(sources_.getExpansionLoc(location)) ==
           sources_.getMainFileID();
  }

  // The tokens from `begin` to the one at `end`, or to the one before `stop` if
  // it is valid, with one space where the source has any.
  std::string TextBetween(clang::SourceLocation begin,
                          clang::SourceLocation end,
                          clang::SourceLocation stop) const {
    begin = sources_.getExpansionLoc(begin);
    end = sources_.getExpansionRange(end).getEnd();
    stop = sources_.getExpansionLoc(stop);
    std::string text;
    clang::SourceLocation text_end = begin;
    constexpr bool kSkipSpace = true;
    std::optional<clang::Token> token(std::in_place);
    clang::Lexer::getRawToken(begin, *token, sources_, context_.getLangOpts(),
                              kSkipSpace);
    while (token.has_value() && token->getLocation() != stop &&
           !sources_.isBeforeInTranslationUnit(end, token->getLocation())) {
      if (token->getLocation() != text_end && !text.ends_with('(')) text += ' ';
      absl::StrAppend(&text, clang::Lexer::getSpelling(*token, sources_,
                                                       context_.getLangOpts()));
      text_end = token->getEndLoc();
      token = clang::Lexer::findNextToken(token->getLocation(), sources_,
                                          context_.getLangOpts());
    }
    return text;
  }

  void Add(int first_line, int line, std::string name, std::string signature) {
    auto comment = comments_.find(first_line - 1);
    helpers_.push_back(
        {.header = std::string(header_),
         .line = line,
         .name = std::move(name),
         .signature = std::move(signature),
         .summary = comment == comments_.end() ? "" : comment->second,
         .target = std::string(target_)});
  }

  void AddMacro(const clang::IdentifierInfo &name) {
    const clang::MacroInfo *macro = preprocessor_.getMacroInfo(&name);
    if (macro == nullptr || macro->isUsedForHeaderGuard() ||
        !IsHere(macro->getDefinitionLoc())) {
      return;
    }
    std::string signature = absl::StrCat("#define ", name.getName().str());
    if (macro->isFunctionLike()) {
      std::vector<std::string> parameters;
      for (const clang::IdentifierInfo *parameter : macro->params()) {
        parameters.push_back(parameter->getName().str());
      }
      if (macro->isC99Varargs()) parameters.back() = "...";
      absl::StrAppend(&signature, "(", absl::StrJoin(parameters, ", "), ")");
    }
    int line = LineOf(macro->getDefinitionLoc());
    Add(line, line, name.getName().str(), std::move(signature));
  }

  // Adds `named`, whose text is that of `whole`: itself, or its template.
  void AddDeclaration(const clang::NamedDecl &named, const clang::Decl &whole,
                      clang::SourceLocation stop) {
    // An attribute may stand before what Clang calls the beginning.
    int first_line = LineOf(whole.getBeginLoc());
    for (const clang::Attr *attribute : named.attrs()) {
      if (IsHere(attribute->getLocation())) {
        first_line = std::min(first_line, LineOf(attribute->getLocation()));
      }
    }
    Add(first_line, LineOf(named.getLocation()),
        named.getQualifiedNameAsString(),
        TextBetween(whole.getBeginLoc(), whole.getEndLoc(), stop));
  }

  // A specialization is not the first declaration of its function: the one that
  // the template gives is.
  void AddFunction(const clang::FunctionDecl &function,
                   const clang::Decl &whole) {
    const auto *method = llvm::dyn_cast<clang::CXXMethodDecl>(&function);
    if (!function.getDeclName().isIdentifier() || function.isDeleted() ||
        !function.isFirstDecl() ||
        (method != nullptr && method->size_overridden_methods() > 0)) {
      return;
    }
    AddDeclaration(function, whole,
                   function.doesThisDeclarationHaveABody()
                       ? function.getBody()->getBeginLoc()
                       : clang::SourceLocation());
  }

  bool AddType(const clang::TagDecl &type, const clang::Decl &whole) {
    if (!type.isThisDeclarationADefinition() || !type.getIdentifier() ||
        llvm::isa<clang::ClassTemplateSpecializationDecl>(type)) {
      return false;
    }
    AddDeclaration(type, whole, type.getBraceRange().getBegin());
    return true;
  }

  // Whether `member` is of the header, and of what others may use.
  bool IsPublic(const clang::Decl &member) const {
    if (const auto *space = llvm::dyn_cast<clang::NamespaceDecl>(&member);
        space != nullptr && (space->isAnonymousNamespace() ||
                             space->getName().ends_with("internal"))) {
      return false;
    }
    return !member.isImplicit() && member.getAccess() != clang::AS_private &&
           member.getAccess() != clang::AS_protected &&
           IsHere(member.getLocation());
  }

  // Adds `member` if it is a helper, and returns it if it has members of its
  // own to look at.
  const clang::DeclContext *absl_nullable AddMember(const clang::Decl &member) {
    const clang::Decl *declared = &member;
    if (const auto *of = llvm::dyn_cast<clang::TemplateDecl>(&member);
        of != nullptr && of->getTemplatedDecl() != nullptr) {
      declared = of->getTemplatedDecl();
    }
    if (const auto *function = llvm::dyn_cast<clang::FunctionDecl>(declared)) {
      AddFunction(*function, member);
      return nullptr;
    }
    if (const auto *type = llvm::dyn_cast<clang::TagDecl>(declared)) {
      return AddType(*type, member) ? type : nullptr;
    }
    if (llvm::isa<clang::TypedefNameDecl, clang::ConceptDecl>(declared)) {
      AddDeclaration(llvm::cast<clang::NamedDecl>(*declared), member,
                     clang::SourceLocation());
      return nullptr;
    }
    if (llvm::isa<clang::NamespaceDecl, clang::LinkageSpecDecl>(declared)) {
      return llvm::cast<clang::DeclContext>(declared);
    }
    return nullptr;
  }

  std::string_view header_;
  std::string_view target_;
  clang::Preprocessor &preprocessor_;
  clang::ASTContext &context_;
  const clang::SourceManager &sources_;
  std::vector<Helper> &helpers_;
  // The first sentence of the comment that ends on each line.
  absl::flat_hash_map<int, std::string> comments_;
};

}  // namespace

absl::StatusOr<std::vector<Helper>> DeclaredHelpers(
    std::string_view header, std::string_view target,
    std::vector<std::string> command) {
  // Clang otherwise keeps only the comments that Doxygen would read.
  command.emplace_back("-fparse-all-comments");
  std::vector<Helper> helpers;
  RETURN_IF_ERROR(
      ReadParsedSource(command, [&](clang::CompilerInstance &compiler) {
        HelperCollector(header, target, compiler, helpers).Collect();
      }));
  return helpers;
}

}  // namespace dcfs
