// EXPERIMENT (klee-llvm22): two jobs on a bitcode file, with LLVM 22.
//
//   ir_tool cut IN.bc OUT.bc    keep what main reaches (internalize all but
//                               main, then GlobalDCE): nothing else changes,
//                               initialisers stay.
//   ir_tool tokens IN.bc        print each distinct word of the module's
//                               text with its count.
//   ir_tool gate IN.bc          refuse (exit 1, one line each) every word of
//                               the module's text and every intrinsic that is
//                               not on the closed lists of ir_lists.h.
//
// The gate is the "refuse what the interpreter has no rule for" check: KLEE
// steps over, or runs natively, what it does not know (docs/plan/notes/
// klee-llvm22-port-2026-12-24.md, section 3).
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "llvm/Bitcode/BitcodeWriter.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IRReader/IRReader.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Transforms/IPO/GlobalDCE.h"
#include "llvm/Transforms/IPO/Internalize.h"
#include "tools/klee_port/ir_lists.h"

namespace {

std::unique_ptr<llvm::Module> Load(const char *path, llvm::LLVMContext &ctx) {
  llvm::SMDiagnostic error;
  auto module = llvm::parseIRFile(path, error, ctx);
  if (!module) {
    error.print("ir_tool", llvm::errs());
    std::exit(2);
  }
  return module;
}

int Cut(const char *in, const char *out) {
  llvm::LLVMContext ctx;
  auto module = Load(in, ctx);
  // The static constructors are not run: libc++'s and Abseil's would call
  // newlocale and the rest of libc, none of it on the decoder's paths. Each
  // one dropped is named on stderr, for a reader to look for the decoder's
  // own (a name with "dcfs" in it).
  for (const char *name : {"llvm.global_ctors", "llvm.global_dtors"}) {
    llvm::GlobalVariable *list = module->getGlobalVariable(name);
    if (list == nullptr) continue;
    if (const auto *entries =
            llvm::dyn_cast_or_null<llvm::ConstantArray>(list->getInitializer())) {
      for (const llvm::Use &entry : entries->operands()) {
        const auto *pair = llvm::cast<llvm::ConstantStruct>(entry.get());
        llvm::errs() << "dropped " << name << " entry: "
                     << pair->getOperand(1)->getName() << "\n";
      }
    }
    list->eraseFromParent();
  }
  llvm::LoopAnalysisManager lam;
  llvm::FunctionAnalysisManager fam;
  llvm::CGSCCAnalysisManager cgam;
  llvm::ModuleAnalysisManager mam;
  llvm::PassBuilder pb;
  pb.registerModuleAnalyses(mam);
  pb.registerCGSCCAnalyses(cgam);
  pb.registerFunctionAnalyses(fam);
  pb.registerLoopAnalyses(lam);
  pb.crossRegisterProxies(lam, fam, cgam, mam);
  llvm::ModulePassManager mpm;
  mpm.addPass(llvm::InternalizePass(
      [](const llvm::GlobalValue &gv) { return gv.getName() == "main"; }));
  mpm.addPass(llvm::GlobalDCEPass());
  mpm.run(*module, mam);
  std::error_code ec;
  llvm::raw_fd_ostream os(out, ec);
  if (ec) {
    llvm::errs() << "ir_tool: " << ec.message() << "\n";
    return 2;
  }
  llvm::WriteBitcodeToFile(*module, os);
  return 0;
}

bool IsStart(char c) { return std::isalpha(static_cast<unsigned char>(c)) || c == '_'; }
bool IsPart(char c) {
  return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '.';
}

// The words of the module's text that are keywords: not a name (after %, @,
// !, # or $), not inside quotes, not a number, and "i32" is "iN".
std::vector<std::string> Words(const std::string &text) {
  std::vector<std::string> words;
  size_t i = 0;
  while (i < text.size()) {
    char c = text[i];
    if (c == '"') {
      size_t j = text.find('"', i + 1);
      while (j != std::string::npos && text[j - 1] == '\\') j = text.find('"', j + 1);
      i = j == std::string::npos ? text.size() : j + 1;
    } else if (c == ';') {
      size_t j = text.find('\n', i);
      i = j == std::string::npos ? text.size() : j;
    } else if (c == '%' || c == '@' || c == '!' || c == '#' || c == '$') {
      ++i;
      while (i < text.size() && (IsPart(text[i]) || text[i] == '-' || text[i] == '$')) ++i;
    } else if (std::isdigit(static_cast<unsigned char>(c)) || c == '-') {
      ++i;
      while (i < text.size() && (IsPart(text[i]) || text[i] == '+' || text[i] == '-')) ++i;
    } else if (IsStart(c)) {
      size_t j = i;
      while (j < text.size() && IsPart(text[j])) ++j;
      std::string word = text.substr(i, j - i);
      bool int_type = word.size() > 1 && word[0] == 'i';
      for (size_t k = 1; int_type && k < word.size(); ++k)
        int_type = std::isdigit(static_cast<unsigned char>(word[k])) != 0;
      words.push_back(int_type ? "iN" : word);
      i = j;
    } else {
      ++i;
    }
  }
  return words;
}

std::string TextOf(const llvm::Module &module) {
  std::string text;
  llvm::raw_string_ostream os(text);
  module.print(os, nullptr);
  return text;
}

int Tokens(const char *in) {
  llvm::LLVMContext ctx;
  auto module = Load(in, ctx);
  absl::btree_map<std::string, int> counts;
  for (const std::string &word : Words(TextOf(*module))) ++counts[word];
  for (const auto &[word, count] : counts)
    std::printf("%s %d\n", word.c_str(), count);
  return 0;
}

int Gate(const char *in) {
  llvm::LLVMContext ctx;
  auto module = Load(in, ctx);
  absl::flat_hash_set<std::string_view> known;
  for (const auto &list : {std::span<const std::string_view>(ir_lists::kSyntax),
                           std::span<const std::string_view>(ir_lists::kOpcodes),
                           std::span<const std::string_view>(ir_lists::kPoisonWords),
                           std::span<const std::string_view>(ir_lists::kAssumptions)})
    known.insert(list.begin(), list.end());
  absl::btree_map<std::string, int> refused;
  for (const std::string &word : Words(TextOf(*module)))
    if (!known.contains(word)) ++refused[absl::StrCat("word ", word)];
  for (const llvm::Function &function : *module) {
    if (!function.isIntrinsic()) continue;
    std::string_view name = function.getName();
    bool ok = false;
    for (std::string_view prefix : ir_lists::kKnownIntrinsics)
      ok = ok || absl::StartsWith(name, prefix);
    if (!ok) ++refused[absl::StrCat("intrinsic ", name)];
  }
  for (const auto &[what, count] : refused)
    std::printf("REFUSED %s (%d)\n", what.c_str(), count);
  if (!refused.empty()) {
    // Where each refused word is: the first function whose text has it.
    absl::btree_map<std::string, std::string> where;
    for (const llvm::Function &function : *module) {
      std::string text;
      llvm::raw_string_ostream os(text);
      function.print(os);
      for (const std::string &word : Words(text)) {
        std::string key = absl::StrCat("word ", word);
        if (refused.contains(key)) where.emplace(key, function.getName().str());
      }
    }
    for (const auto &[what, name] : where)
      std::printf("  %s first in %s\n", what.c_str(), name.c_str());
  }
  absl::btree_map<std::string, int> poison;
  for (const std::string &word : Words(TextOf(*module)))
    for (std::string_view flag : ir_lists::kPoisonWords)
      if (word == flag) ++poison[word];
  for (const auto &[word, count] : poison)
    std::printf("NOTE accepted, not checked (poison or assumption): %s (%d)\n",
                word.c_str(), count);
  return refused.empty() ? 0 : 1;
}

}  // namespace

int main(int argc, char **argv) {
  std::string_view mode = argc > 1 ? argv[1] : "";
  if (mode == "cut" && argc == 4) return Cut(argv[2], argv[3]);
  if (mode == "tokens" && argc == 3) return Tokens(argv[2]);
  if (mode == "gate" && argc == 3) return Gate(argv[2]);
  std::fprintf(stderr, "usage: ir_tool cut IN OUT | tokens IN | gate IN\n");
  return 2;
}
