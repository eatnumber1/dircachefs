// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Links the repository's build of Clang's libraries: exits with 0 when the
// parser reads one function.
#include <memory>

#include "clang/Analysis/CFG.h"
#include "clang/Frontend/ASTUnit.h"
#include "clang/Tooling/Tooling.h"

int main() {
  std::unique_ptr<clang::ASTUnit> unit =
      clang::tooling::buildASTFromCode("int f(int x) { return x ? 1 : 2; }");
  if (unit == nullptr) return 1;
  for (const clang::Decl *decl : unit->getASTContext()
                                     .getTranslationUnitDecl()
                                     ->decls()) {
    const clang::FunctionDecl *function = decl->getAsFunction();
    if (function == nullptr || !function->hasBody()) continue;
    std::unique_ptr<clang::CFG> cfg = clang::CFG::buildCFG(
        function, function->getBody(), &unit->getASTContext(),
        clang::CFG::BuildOptions());
    return cfg != nullptr && cfg->getNumBlockIDs() > 2 ? 0 : 1;
  }
  return 1;
}
