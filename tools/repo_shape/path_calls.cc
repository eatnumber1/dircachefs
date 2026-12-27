// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/path_calls.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/strings/str_cat.h"
#include "re2/re2.h"
#include "tools/repo_shape/code_search.h"
#include "tools/repo_shape/function_bodies.h"
#include "tools/repo_shape/source_tree.h"
#include "tools/style/cxx_text.h"

namespace dcfs {
namespace {

// What stands between the parenthesis before `begin` and the one that closes
// it, or up to the end if none does.
std::string_view Arguments(std::string_view code, std::string_view text,
                           size_t begin) {
  std::optional<size_t> end = ClosingOffset(code, begin - 1, '(', ')');
  return text.substr(begin, end.value_or(text.size()) - begin);
}

bool LeavesTheDirectory(std::string_view arguments) {
  static const absl::NoDestructor<RE2> kFromCwdOrRoot(
      R"(\bDirFd::(?:kCwd\b|Cwd\s*\(\s*\))|"/|\bProcFd(?:Info)?Path\s*\()");
  return RE2::PartialMatch(arguments, *kFromCwdOrRoot);
}

bool ReadsPlainNames(const SourceFile &source, std::string_view text) {
  static const absl::NoDestructor<RE2> kInclude(
      R"((?m)^[ \t]*#[ \t]*include[ \t]+"bedrock/backing_syscalls\.h")");
  return source.path.ends_with(".h") || RE2::PartialMatch(text, *kInclude);
}

// Whether a call of `name` with `arguments` resolves a path from the current
// directory or from `/`.
bool ResolvesPath(const PathWrappers &wrappers, const std::string &name,
                  std::string_view arguments) {
  return wrappers.path_only.contains(name) ||
         (wrappers.at.contains(name) && LeavesTheDirectory(arguments));
}

// The calls of a name with its namespaces, without those of an object's member.
std::vector<CodeMatch> CallsOfFunctions(std::string_view code) {
  static const absl::NoDestructor<RE2> kCall(
      R"(((?:::)?\b(?:\w+::)*\w+)\s*\()");
  std::vector<CodeMatch> calls = MatchesOf(code, *kCall);
  std::erase_if(calls, [code](const CodeMatch &call) {
    std::string_view before = code.substr(0, call.begin);
    return before.ends_with('.') || before.ends_with("->");
  });
  return calls;
}

// The name of the function that `offset` is in, or empty.
std::string FunctionAround(const std::vector<FunctionBody> &bodies,
                           size_t offset) {
  for (const FunctionBody &body : bodies) {
    if (body.begin < offset && offset < body.end) return body.name;
  }
  return "";
}

}  // namespace

PathWrappers PathWrappersOf(std::string_view header) {
  static const absl::NoDestructor<RE2> kFunction(R"(\b([A-Za-z_]\w*)\s*\()");
  static const absl::NoDestructor<RE2> kPath(
      R"((?:std::string_view|std::string\s*&|const\s+char\s*\*)\s*)"
      R"((?:path|pathname|from|to|target|linkpath|oldpath|newpath|pattern)\b)");
  static const absl::NoDestructor<RE2> kDirectory(R"(\bDirFd\b)");
  std::string code = CodeText(header);
  PathWrappers wrappers;
  for (const CodeMatch &function : MatchesOf(code, *kFunction)) {
    std::string_view parameters = Arguments(code, code, function.end);
    if (!RE2::PartialMatch(parameters, *kPath)) continue;
    bool is_at = RE2::PartialMatch(parameters, *kDirectory);
    (is_at ? wrappers.at : wrappers.path_only).emplace(function.name);
  }
  return wrappers;
}

std::vector<PathCall> PathCallsOf(const SourceFile &source,
                                  const PathWrappers &syscalls,
                                  const PathWrappers &backing) {
  static const absl::NoDestructor<RE2> kName(
      R"((?:::)?(?:(?:dcfs|bedrock)::)?(syscalls::)?(\w+))");
  std::string text = WithoutComments(source.text);
  std::string code = CodeText(source.text);
  bool reads_plain_names = ReadsPlainNames(source, text);
  std::vector<FunctionBody> bodies = FunctionBodies(code);
  std::vector<PathCall> calls;
  for (const CodeMatch &match : CallsOfFunctions(code)) {
    std::string space;
    std::string name;
    if (!RE2::FullMatch(match.name, *kName, &space, &name)) continue;
    std::string function = FunctionAround(bodies, match.begin);
    bool is_syscall = !space.empty();
    // Outside of a function, a plain name is a declaration's.
    if (!is_syscall && (!reads_plain_names || function.empty())) continue;
    if (!ResolvesPath(is_syscall ? syscalls : backing, name,
                      Arguments(code, text, match.end))) {
      continue;
    }
    calls.push_back({.line = LineOf(code, match.begin),
                     .function = function.empty() ? "(file scope)" : function,
                     .call = absl::StrCat(space, name)});
  }
  return calls;
}

}  // namespace dcfs
