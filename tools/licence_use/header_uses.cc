// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/licence_use/header_uses.h"

#include <cstddef>
#include <iterator>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"
#include "clang/AST/ASTConsumer.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/Decl.h"
#include "clang/AST/DeclBase.h"
#include "clang/AST/DeclCXX.h"
#include "clang/AST/DynamicRecursiveASTVisitor.h"
#include "clang/AST/Expr.h"
#include "clang/AST/ExprCXX.h"
#include "clang/AST/TypeLoc.h"
#include "clang/Basic/FileManager.h"
#include "clang/Basic/FileSystemOptions.h"
#include "clang/Basic/SourceLocation.h"
#include "clang/Basic/SourceManager.h"
#include "clang/Frontend/CompilerInstance.h"
#include "clang/Frontend/FrontendAction.h"
#include "clang/Frontend/FrontendActions.h"
#include "clang/Lex/MacroInfo.h"
#include "clang/Lex/PPCallbacks.h"
#include "clang/Lex/Preprocessor.h"
#include "clang/Lex/Token.h"
#include "clang/Tooling/Tooling.h"
#include "llvm/ADT/IntrusiveRefCntPtr.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/iterator_range.h"
#include "llvm/Support/Casting.h"
#include "tools/licence_use/notice.h"

namespace dcfs {
namespace {

// A name of an LGPL header.
struct HeaderName {
  std::string header;
  std::string_view kind;
  std::string name;
  unsigned lines = 1;
};

// The rows of one translation unit. It lives as long as its action, beyond the
// preprocessor's and the syntax tree's callbacks that fill it.
class Recorder {
 public:
  explicit Recorder(HeaderUseRows &rows) : rows_(rows) {}

  // Whether `location` is written in an LGPL header. What a macro makes is
  // where the macro is expanded.
  bool IsInLgplHeader(const clang::SourceManager &sources,
                      clang::SourceLocation location) {
    clang::FileID file = sources.getFileID(sources.getExpansionLoc(location));
    auto [known, is_new] = is_lgpl_.try_emplace(file.getHashValue(), false);
    if (is_new && file != sources.getMainFileID()) {
      known->second = NoticeAtTop(sources.getBufferData(file)) == Notice::kLgpl;
    }
    return known->second;
  }

  static std::string FileOf(const clang::SourceManager &sources,
                            clang::SourceLocation location) {
    return sources.getFilename(sources.getExpansionLoc(location)).str();
  }

  static unsigned LinesOf(const clang::SourceManager &sources,
                          clang::SourceRange range) {
    return sources.getExpansionLineNumber(range.getEnd()) -
           sources.getExpansionLineNumber(range.getBegin()) + 1;
  }

  void Defines(const HeaderName &name) {
    rows_.insert(absl::StrCat("defines | ", name.header, " | ", name.kind,
                              " | ", name.name));
  }

  void Uses(const HeaderName &name, std::string_view file) {
    rows_.insert(absl::StrCat("uses | ", name.header, " | ", name.kind, " | ",
                              name.name, " | ", name.lines, " | ", file));
  }

  // A macro of an LGPL header that is expanded at `location` of one: `file`
  // uses it if it uses the function there (UsesOfMacrosIn).
  void ExpandedInHeader(HeaderName name, clang::SourceLocation location) {
    expanded_in_headers_.emplace_back(std::move(name), location);
  }

  void UsesOfMacrosIn(const clang::SourceManager &sources,
                      clang::SourceRange range, std::string_view file) {
    for (const auto &[name, location] : expanded_in_headers_) {
      if (sources.isPointWithin(location, range.getBegin(), range.getEnd())) {
        Uses(name, file);
      }
    }
  }

 private:
  HeaderUseRows &rows_;
  absl::flat_hash_map<unsigned, bool> is_lgpl_;
  std::vector<std::pair<HeaderName, clang::SourceLocation>>
      expanded_in_headers_;
};

class MacroUses : public clang::PPCallbacks {
 public:
  MacroUses(const clang::SourceManager &sources, Recorder &recorder)
      : sources_(sources), recorder_(recorder) {}

  void MacroDefined(
      const clang::Token &name,
      const clang::MacroDirective *absl_nonnull directive) override {
    const clang::MacroInfo &macro = *directive->getMacroInfo();
    // The guard of an include is no name that anyone uses.
    if (macro.getNumTokens() == 0) return;
    if (recorder_.IsInLgplHeader(sources_, macro.getDefinitionLoc())) {
      recorder_.Defines(NameOf(name, macro));
    }
  }

  void MacroExpands(const clang::Token &name,
                    const clang::MacroDefinition &definition,
                    clang::SourceRange range,
                    const clang::MacroArgs *absl_nullable) override {
    const clang::MacroInfo &macro = *definition.getMacroInfo();
    if (!macro.getDefinitionLoc().isValid() ||
        !recorder_.IsInLgplHeader(sources_, macro.getDefinitionLoc())) {
      return;
    }
    clang::SourceLocation location = sources_.getExpansionLoc(range.getBegin());
    if (recorder_.IsInLgplHeader(sources_, location)) {
      recorder_.ExpandedInHeader(NameOf(name, macro), location);
    } else {
      recorder_.Uses(NameOf(name, macro), Recorder::FileOf(sources_, location));
    }
  }

 private:
  HeaderName NameOf(const clang::Token &name,
                    const clang::MacroInfo &macro) const {
    return {.header = Recorder::FileOf(sources_, macro.getDefinitionLoc()),
            .kind = "macro",
            .name = name.getIdentifierInfo()->getName().str(),
            .lines = Recorder::LinesOf(
                sources_, clang::SourceRange(macro.getDefinitionLoc(),
                                             macro.getDefinitionEndLoc()))};
  }

  const clang::SourceManager &sources_;
  Recorder &recorder_;
};

// The declaration of the file or namespace that `declaration` is part of: a
// member's structure, an enumerator's or a parameter's own outermost one.
const clang::NamedDecl &Outermost(const clang::NamedDecl &declaration) {
  const clang::Decl *outermost = &declaration;
  while (!outermost->getDeclContext()->getRedeclContext()->isFileContext()) {
    outermost = llvm::cast<clang::Decl>(
        outermost->getDeclContext()->getRedeclContext());
  }
  return llvm::cast<clang::NamedDecl>(*outermost);
}

std::string_view KindOf(const clang::Decl &declaration) {
  if (llvm::isa<clang::RecordDecl>(declaration)) return "struct";
  if (llvm::isa<clang::EnumDecl>(declaration)) return "enum";
  if (llvm::isa<clang::EnumConstantDecl>(declaration)) return "number";
  if (llvm::isa<clang::FunctionDecl>(declaration)) return "function";
  if (llvm::isa<clang::TypedefNameDecl>(declaration)) return "type";
  return "other";
}

// The name of `declaration`, or that of the typedef that names it.
std::string NameOfDeclaration(const clang::NamedDecl &declaration) {
  if (const auto *tag = llvm::dyn_cast<clang::TagDecl>(&declaration);
      tag != nullptr && tag->getIdentifier() == nullptr) {
    const clang::TypedefNameDecl *alias = tag->getTypedefNameForAnonDecl();
    return alias == nullptr ? "(unnamed)" : alias->getNameAsString();
  }
  return declaration.getNameAsString();
}

class DeclarationUses : public clang::DynamicRecursiveASTVisitor {
 public:
  DeclarationUses(const clang::SourceManager &sources, Recorder &recorder)
      : sources_(sources), recorder_(recorder) {
    // What a template does with the header once it is instantiated is a use.
    ShouldVisitTemplateInstantiations = true;
    ShouldVisitImplicitCode = true;
  }

  bool VisitNamedDecl(clang::NamedDecl *absl_nonnull declaration) override {
    if (declaration->getDeclContext()->getRedeclContext()->isFileContext() &&
        recorder_.IsInLgplHeader(sources_, declaration->getLocation())) {
      recorder_.Defines(Named(*declaration));
    }
    return true;
  }

  bool VisitDeclRefExpr(clang::DeclRefExpr *absl_nonnull use) override {
    Use(*use->getDecl(), use->getLocation());
    return true;
  }
  bool VisitMemberExpr(clang::MemberExpr *absl_nonnull use) override {
    Use(*use->getMemberDecl(), use->getMemberLoc());
    return true;
  }
  bool VisitCXXConstructExpr(
      clang::CXXConstructExpr *absl_nonnull use) override {
    Use(*use->getConstructor(), use->getLocation());
    return true;
  }
  bool VisitTagTypeLoc(clang::TagTypeLoc use) override {
    Use(*use.getDecl(), use.getNameLoc());
    return true;
  }
  bool VisitTypedefTypeLoc(clang::TypedefTypeLoc use) override {
    Use(*use.getDecl(), use.getNameLoc());
    return true;
  }
  bool VisitUsingShadowDecl(clang::UsingShadowDecl *absl_nonnull use) override {
    Use(*use->getTargetDecl(), use->getLocation());
    return true;
  }

 private:
  void Use(clang::NamedDecl &declaration, clang::SourceLocation location) {
    if (!recorder_.IsInLgplHeader(sources_, declaration.getLocation())) return;
    std::string file = user_;
    if (file.empty()) {
      // The header's own uses are no one's until its function is used.
      if (recorder_.IsInLgplHeader(sources_, location)) return;
      file = Recorder::FileOf(sources_, location);
    }
    recorder_.Uses(Named(Outermost(declaration)), file);
    auto *function = llvm::dyn_cast<clang::FunctionDecl>(&declaration);
    // A constructor or an assignment that no one wrote is the layout's.
    if (function == nullptr || function->isImplicit()) return;
    recorder_.Uses(Named(*function), file);
    clang::FunctionDecl *definition = function->getDefinition();
    if (definition == nullptr || !read_.emplace(definition, file).second) {
      return;
    }
    std::string outer = std::exchange(user_, file);
    recorder_.UsesOfMacrosIn(sources_, definition->getSourceRange(), file);
    TraverseDecl(definition);
    user_ = outer;
  }

  HeaderName Named(const clang::NamedDecl &declaration) const {
    HeaderName name = {
        .header = Recorder::FileOf(sources_, declaration.getLocation()),
        .kind = KindOf(declaration),
        .name = NameOfDeclaration(declaration)};
    if (const auto *function =
            llvm::dyn_cast<clang::FunctionDecl>(&declaration)) {
      const clang::FunctionDecl *definition = function->getDefinition();
      name.lines =
          definition == nullptr
              ? 0
              : Recorder::LinesOf(sources_, definition->getSourceRange());
    }
    return name;
  }

  const clang::SourceManager &sources_;
  Recorder &recorder_;
  // The file that uses the function of a header whose body is being read;
  // empty outside one.
  std::string user_;
  absl::flat_hash_set<std::pair<const clang::FunctionDecl *, std::string>>
      read_;
};

class Consumer : public clang::ASTConsumer {
 public:
  explicit Consumer(Recorder &recorder) : recorder_(recorder) {}

  void HandleTranslationUnit(clang::ASTContext &context) override {
    DeclarationUses(context.getSourceManager(), recorder_)
        .TraverseDecl(context.getTranslationUnitDecl());
  }

 private:
  Recorder &recorder_;
};

class UsesAction : public clang::ASTFrontendAction {
 public:
  explicit UsesAction(HeaderUseRows &rows) : recorder_(rows) {}

 protected:
  absl_nonnull std::unique_ptr<clang::ASTConsumer> CreateASTConsumer(
      clang::CompilerInstance &compiler, llvm::StringRef) override {
    compiler.getPreprocessor().addPPCallbacks(
        std::make_unique<MacroUses>(compiler.getSourceManager(), recorder_));
    return std::make_unique<Consumer>(recorder_);
  }

 private:
  Recorder recorder_;
};

class NoticesAction : public clang::PreprocessOnlyAction {
 public:
  explicit NoticesAction(HeaderUseRows &rows) : rows_(rows) {}

 protected:
  void EndSourceFileAction() override {
    const clang::SourceManager &sources =
        getCompilerInstance().getSourceManager();
    for (const auto &[file, content] :
         llvm::make_range(sources.fileinfo_begin(), sources.fileinfo_end())) {
      if (file.getName() == getCurrentFile()) continue;
      // What is not loaded, the compiler did not read either.
      Notice notice =
          NoticeAtTop(content->getBufferDataIfLoaded().value_or(""));
      if (notice != Notice::kLgpl && notice != Notice::kGpl) continue;
      rows_.insert(absl::StrCat("includes | ",
                                notice == Notice::kLgpl ? "lgpl" : "gpl", " | ",
                                std::string_view(file.getName()), " | ",
                                std::string_view(getCurrentFile())));
    }
  }

 private:
  HeaderUseRows &rows_;
};

// Whether the source that `command` compiles was read.
bool Run(const std::vector<std::string> &command,
         absl_nonnull std::unique_ptr<clang::FrontendAction> action) {
  llvm::IntrusiveRefCntPtr<clang::FileManager> files(
      new clang::FileManager(clang::FileSystemOptions()));
  return clang::tooling::ToolInvocation(command, std::move(action), files.get())
      .run();
}

}  // namespace

absl_nonnull std::unique_ptr<clang::FrontendAction> NoticedHeadersAction(
    HeaderUseRows &rows) {
  return std::make_unique<NoticesAction>(rows);
}

absl_nonnull std::unique_ptr<clang::FrontendAction> HeaderUsesAction(
    HeaderUseRows &rows) {
  return std::make_unique<UsesAction>(rows);
}

absl::Status WriteHeaderUses(std::span<const std::string> arguments) {
  constexpr size_t kBeforeFlags = 3;
  if (arguments.size() < kBeforeFlags) {
    return InvalidArgumentErrorBuilder()
           << "usage: header_uses OUTPUT COMPILER SOURCE FLAG...";
  }
  const std::string &source = arguments[2];
  std::vector<std::string> command = {arguments[1], "--driver-mode=g++"};
  absl::c_copy(arguments.subspan(kBeforeFlags), std::back_inserter(command));
  // The warnings are the build's business; what does not parse is an error.
  command.insert(command.end(), {"-w", "-fsyntax-only", source});

  HeaderUseRows rows;
  bool read = Run(command, NoticedHeadersAction(rows));
  if (read && absl::c_any_of(rows, [](std::string_view row) {
        return absl::StartsWith(row, "includes | lgpl | ");
      })) {
    read = Run(command, HeaderUsesAction(rows));
  }
  if (!read) return InvalidArgumentErrorBuilder() << "cannot read " << source;
  std::string text;
  for (const std::string &row : rows) absl::StrAppend(&text, row, "\n");
  return WriteStringToFile(arguments[0], text);
}

}  // namespace dcfs
