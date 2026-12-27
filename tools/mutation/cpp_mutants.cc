// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/cpp_mutants.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/status.h"
#include "re2/re2.h"
#include "tools/mutation/cpp_arid.h"
#include "tools/mutation/cpp_ast.h"
#include "tools/mutation/cpp_operators.h"
#include "tools/mutation/mutant.h"

namespace dcfs {
namespace {

// Adds a rule of scope.txt: `all`, `names NAME...` or `calls REGEX`.
absl::Status AddRule(const std::vector<std::string> &words,
                     CppFunctionRules &rules) {
  if (words[0] == "all" && words.size() == 1) {
    rules.all = true;
  } else if (words[0] == "names" && words.size() > 1) {
    rules.names.insert(words.begin() + 1, words.end());
  } else if (words[0] == "calls" && words.size() == 2) {
    auto regex = std::make_unique<RE2>(words[1], RE2::Quiet);
    if (!regex->ok()) return InvalidArgumentErrorBuilder() << regex->error();
    rules.calls.push_back(std::move(regex));
  } else {
    return InvalidArgumentErrorBuilder()
           << "want `file FILE TARGET`, `all`, `names NAME...` or `calls "
              "REGEX`";
  }
  return absl::OkStatus();
}

bool IsSelected(AstRef function, const CppFunctionRules &rules) {
  if (rules.all || rules.names.contains(function->name)) return true;
  if (rules.calls.empty()) return false;
  return absl::c_any_of(function.Subtree(), [&](AstRef node) {
    if (!IsCall(node->kind)) return false;
    std::string_view name = CalleeName(node);
    return !name.empty() && absl::c_any_of(rules.calls, [&](const auto &regex) {
      return RE2::PartialMatch(name, *regex);
    });
  });
}

class FileMutants {
 public:
  FileMutants(const CppMutationInput &input, SkippedCounts &skipped)
      : input_(input), masked_(MaskCpp(input.source)), skipped_(skipped) {}

  void Add(AstRef function) {
    std::string_view arid = input_.arid.FunctionReason(function->name);
    if (!arid.empty()) {
      SkippedCounts uncounted;
      size_t count =
          CppMutantsIn(function, input_.source, input_.operators, uncounted)
              .size();
      Skip("arid function: ", arid, count);
      return;
    }
    bool wanted = IsWanted(function);
    std::vector<AridSpan> arid_spans = input_.arid.SpansIn(function, masked_);
    for (Mutant &mutant :
         CppMutantsIn(function, input_.source, input_.operators, skipped_)) {
      // One that is not in its function has an offset of a header.
      if (function->span.has_value() && (mutant.start < function->span->start ||
                                         mutant.end > function->span->end)) {
        continue;
      }
      // One that is more than the arid span is code around it, like the return
      // of an error with its message.
      auto span = absl::c_find_if(arid_spans, [&](const AridSpan &candidate) {
        return candidate.start <= mutant.start && mutant.end <= candidate.end;
      });
      if (span != arid_spans.end()) {
        Skip("arid span: ", span->reason, 1);
        continue;
      }
      if (!seen_.emplace(mutant.start, mutant.end, mutant.replacement).second) {
        continue;
      }
      Name(function, mutant);
      if (wanted) mutants_.push_back(std::move(mutant));
    }
  }

  std::vector<Mutant> Finish() && { return std::move(mutants_); }

 private:
  void Skip(std::string_view what, std::string_view reason, size_t count) {
    skipped_[absl::StrCat(what, reason)] += static_cast<int>(count);
  }

  int LineOf(size_t offset) const {
    return static_cast<int>(
               absl::c_count(input_.source.substr(0, offset), '\n')) +
           1;
  }

  bool IsWanted(AstRef function) const {
    if (!input_.changed.has_value()) return true;
    if (!function->span.has_value()) return false;
    int first = LineOf(function->span->start);
    int last = LineOf(function->span->end);
    return absl::c_any_of(*input_.changed, [&](const LineRange &range) {
      return range.first <= last && range.last >= first;
    });
  }

  // Overloads share a name, so the mutants of a key are counted over the file.
  // Those of the functions that are not wanted count too, so that a mutant has
  // one name however it is asked for.
  void Name(AstRef function, Mutant &mutant) {
    mutant.file = input_.file;
    mutant.function = function->name;
    mutant.line = LineOf(mutant.start);
    mutant.key = MutantKey(mutant);
    mutant.nth = ++with_key_[mutant.key];
  }

  const CppMutationInput &input_;
  std::string masked_;
  SkippedCounts &skipped_;
  absl::btree_set<std::tuple<size_t, size_t, std::string>> seen_;
  absl::btree_map<std::string, int> with_key_;
  std::vector<Mutant> mutants_;
};

}  // namespace

absl::StatusOr<std::vector<CppScopeFile>> ParseCppScope(std::string_view text) {
  constexpr size_t kFileWords = 3;
  std::vector<CppScopeFile> files;
  int number = 0;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    ++number;
    std::string_view code = line.substr(0, line.find('#'));
    std::vector<std::string> words =
        absl::StrSplit(code, absl::ByAnyChar(" \t"), absl::SkipEmpty());
    if (words.empty()) continue;
    if (words[0] == "file" && words.size() == kFileWords) {
      files.push_back({.file = words[1], .target = words[2]});
      continue;
    }
    if (files.empty()) {
      return InvalidArgumentErrorBuilder()
             << "scope.txt:" << number << ": a rule before the first file";
    }
    RETURN_IF_ERROR(AddRule(words, files.back().rules)).SetPrepend()
        << "scope.txt:" << number << ": ";
  }
  return files;
}

std::vector<Mutant> CppMutants(const AstDump &dump,
                               const CppMutationInput &input,
                               SkippedCounts &skipped) {
  FileMutants mutants(input, skipped);
  for (AstRef function : dump.functions()) {
    if (IsSelected(function, input.rules)) mutants.Add(function);
  }
  return std::move(mutants).Finish();
}

}  // namespace dcfs
