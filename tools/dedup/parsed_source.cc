// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/dedup/parsed_source.h"

#include <memory>
#include <string>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/strings/str_join.h"
#include "bedrock/status.h"
#include "clang/AST/ASTConsumer.h"
#include "clang/AST/ASTContext.h"
#include "clang/Basic/FileManager.h"
#include "clang/Basic/FileSystemOptions.h"
#include "clang/Frontend/CompilerInstance.h"
#include "clang/Frontend/FrontendAction.h"
#include "clang/Tooling/Tooling.h"
#include "llvm/ADT/IntrusiveRefCntPtr.h"
#include "llvm/ADT/StringRef.h"

namespace dcfs {
namespace {

using Reader = absl::FunctionRef<void(clang::CompilerInstance &)>;

class ReadingConsumer final : public clang::ASTConsumer {
 public:
  ReadingConsumer(clang::CompilerInstance &compiler, Reader read)
      : compiler_(compiler), read_(read) {}

  void HandleTranslationUnit(clang::ASTContext & /*context*/) override {
    read_(compiler_);
  }

 private:
  clang::CompilerInstance &compiler_;
  Reader read_;
};

class ReadingAction final : public clang::ASTFrontendAction {
 public:
  explicit ReadingAction(Reader read) : read_(read) {}

 protected:
  absl_nonnull std::unique_ptr<clang::ASTConsumer> CreateASTConsumer(
      clang::CompilerInstance &compiler, llvm::StringRef /*file*/) override {
    return std::make_unique<ReadingConsumer>(compiler, read_);
  }

 private:
  Reader read_;
};

}  // namespace

absl::Status ReadParsedSource(
    const std::vector<std::string> &command,
    absl::FunctionRef<void(clang::CompilerInstance &)> read) {
  llvm::IntrusiveRefCntPtr<clang::FileManager> files =
      llvm::makeIntrusiveRefCnt<clang::FileManager>(clang::FileSystemOptions());
  clang::tooling::ToolInvocation invocation(
      command, std::make_unique<ReadingAction>(read), files.get());
  // Clang has said why on standard error.
  if (!invocation.run()) {
    return InvalidArgumentErrorBuilder()
           << "clang refuses " << absl::StrJoin(command, " ");
  }
  return absl::OkStatus();
}

}  // namespace dcfs
