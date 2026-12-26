// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/fuse_extract/read_functions.h"

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/escaping.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/SHA256.h"
#include "tools/fuse_extract/inputs.h"

namespace dcfs {
namespace {

// Whether `line` names the function `name` before a `(`.
bool Names(std::string_view line, std::string_view name) {
  std::string call = absl::StrCat(name, "(");
  size_t at = line.find(call);
  return at != std::string_view::npos &&
         (at == 0 ||
          (!absl::ascii_isalnum(static_cast<unsigned char>(line[at - 1])) &&
           line[at - 1] != '_'));
}

// Whether `line` may be the first of a definition: it has code at its start.
bool StartsCode(std::string_view line) {
  return !line.empty() &&
         (absl::ascii_isalpha(static_cast<unsigned char>(line[0])) ||
          line[0] == '_');
}

// Whether `line` is the first of the macro `name`'s definition.
bool DefinesMacro(std::string_view line, std::string_view name) {
  if (!absl::ConsumePrefix(&line, "#define ") ||
      !absl::ConsumePrefix(&line, name)) {
    return false;
  }
  return line.empty() ||
         (line[0] != '_' &&
          !absl::ascii_isalnum(static_cast<unsigned char>(line[0])));
}

// The macro whose definition starts `lines`: that and what continues it.
std::string MacroAt(std::span<const std::string_view> lines) {
  size_t size = 1;
  while (size < lines.size() && absl::EndsWith(lines[size - 1], "\\")) {
    ++size;
  }
  return absl::StrJoin(lines.first(size), "\n");
}

// The function whose definition starts `lines`; empty when it is a declaration,
// which has a `;` before any body, or has no end.
std::string FunctionAt(std::span<const std::string_view> lines) {
  bool body = false;
  for (size_t i = 0; i < lines.size(); ++i) {
    if (!body && absl::StrContains(lines[i], ';')) {
      return "";
    }
    body = body || absl::StartsWith(lines[i], "{");
    if (body && absl::StartsWith(lines[i], "}")) {
      return absl::StrJoin(lines.first(i + 1), "\n");
    }
  }
  return "";
}

std::string Digest(std::string_view text) {
  llvm::SHA256 hash;
  hash.update(llvm::StringRef(text));
  auto digest = hash.final();
  return absl::BytesToHexString(std::string(digest.begin(), digest.end()));
}

absl::StatusOr<ReadFunction> ParseDoes(std::string_view line,
                                       std::string_view does) {
  std::vector<std::string_view> words = absl::StrSplit(does, ' ');
  absl::btree_map<std::string_view, ReadFunction::Does> kinds = {
      {"out", ReadFunction::Does::kOut},
      {"in", ReadFunction::Does::kIn},
      {"pages", ReadFunction::Does::kPages},
      {"nothing", ReadFunction::Does::kNothing},
      {"copier", ReadFunction::Does::kCopier},
      {"inside", ReadFunction::Does::kInside},
      {"amount", ReadFunction::Does::kAmount},
      {"rule", ReadFunction::Does::kRule}};
  ReadFunction read;
  auto kind = kinds.find(words[0]);
  bool counted = words[0] == "out" || words[0] == "copier";
  unsigned bytes = 0;
  if (kind == kinds.end() || words.size() != (counted ? 2U : 1U) ||
      (counted && !absl::SimpleAtoi(words[1], &bytes))) {
    return InvalidArgumentErrorBuilder() << "what does it do: " << line;
  }
  read.does = kind->second;
  read.bytes = counted ? std::optional(bytes) : std::nullopt;
  return read;
}

// What the list says: each function a person read, and by its name the digest
// of the text that was, for one kernel.
struct List {
  ReadFunctions functions = {};
  absl::btree_map<std::string, std::string> digests = {};
};

absl::Status AddLine(std::string_view line, std::string_view kernel,
                     List &list) {
  std::string_view rest = line;
  if (absl::ConsumePrefix(&rest, "read ")) {
    std::vector<std::string> fields = absl::StrSplit(rest, " | ");
    constexpr size_t kFields = 4;
    if (fields.size() != kFields) {
      return InvalidArgumentErrorBuilder()
             << "not `read NAME | DOES | FILE:FUNC | WORDS`: " << line;
    }
    ASSIGN_OR_RETURN(ReadFunction read, ParseDoes(line, fields[1]));
    read.sources = absl::StrSplit(fields[2], ' ');
    read.words = fields.back();
    list.functions[fields[0]] = std::move(read);
    return absl::OkStatus();
  }
  std::vector<std::string> words = absl::StrSplit(line, ' ');
  constexpr size_t kWords = 3;
  if (words.size() != kWords) {
    return InvalidArgumentErrorBuilder()
           << "not `KERNEL NAME DIGEST`: " << line;
  }
  if (words[0] == kernel) {
    list.digests[words[1]] = words[2];
  }
  return absl::OkStatus();
}

using FileReader =
    absl::FunctionRef<absl::StatusOr<std::string>(const std::string &)>;

// The digest of the text of `sources`; `absent` when the kernel has none.
absl::StatusOr<std::string> DigestOf(const std::vector<std::string> &sources,
                                     FileReader file) {
  std::string text;
  for (std::string_view source : sources) {
    bool optional = absl::ConsumeSuffix(&source, "?");
    std::pair<std::string, std::string> where = absl::StrSplit(source, ':');
    absl::StatusOr<std::string> code = file(where.first);
    std::string definition =
        code.ok() ? DefinitionsOf(*code, where.second) : "";
    if (definition.empty() && !optional) {
      return NotFoundErrorBuilder() << "the kernel has no " << source;
    }
    absl::StrAppend(&text, definition, "\n");
  }
  return absl::StripAsciiWhitespace(text).empty() ? "absent" : Digest(text);
}

}  // namespace

std::string DefinitionsOf(std::string_view source, std::string_view name) {
  std::vector<std::string_view> lines = absl::StrSplit(source, '\n');
  std::string text;
  for (size_t i = 0; i < lines.size(); ++i) {
    std::span<const std::string_view> rest = std::span(lines).subspan(i);
    if (DefinesMacro(lines[i], name)) {
      absl::StrAppend(&text, MacroAt(rest), "\n");
    } else if (StartsCode(lines[i]) && Names(lines[i], name)) {
      absl::StrAppend(&text, FunctionAt(rest), "\n");
    }
  }
  return absl::StrJoin(
      absl::StrSplit(text, absl::ByAnyChar(" \t\n"), absl::SkipEmpty()), " ");
}

absl::StatusOr<ReadFunctions> ReadIn(
    std::string_view list, std::string_view kernel,
    absl::FunctionRef<absl::StatusOr<std::string>(const std::string &)> file) {
  List read;
  for (const std::string &line : ListLines(list)) {
    RETURN_IF_ERROR(AddLine(line, kernel, read));
  }
  for (const auto &[name, digest] : read.digests) {
    if (!read.functions.contains(name)) {
      return InvalidArgumentErrorBuilder()
             << "no `read` line of `" << kernel << " " << name << "`";
    }
  }
  std::vector<std::string> unread;
  for (const auto &[name, function] : read.functions) {
    ASSIGN_OR_RETURN(std::string digest, DigestOf(function.sources, file));
    if (read.digests[name] != digest) {
      unread.push_back(absl::StrCat(kernel, " ", name, " ", digest));
    }
  }
  if (!unread.empty()) {
    return FailedPreconditionErrorBuilder()
           << "functions that nobody has read as they are; read each as its "
           << "`read` line says (user_memory_read.txt, reply_rules_read.txt), "
           << "mend that line if it does something else, then write\n"
           << absl::StrJoin(unread, "\n");
  }
  // One that the kernel has no such function of is given by no caller.
  absl::erase_if(read.functions, [&](const auto &function) {
    return read.digests[function.first] == "absent";
  });
  return std::move(read.functions);
}

}  // namespace dcfs
