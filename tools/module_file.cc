// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/module_file.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/escaping.h"
#include "bedrock/status.h"
#include "re2/re2.h"

namespace dcfs {
namespace {

enum class TokenKind : uint8_t { kName, kString, kMark, kEnd };

struct Token {
  TokenKind kind = TokenKind::kEnd;
  std::string text;

  bool Is(std::string_view mark) const {
    return kind == TokenKind::kMark && text == mark;
  }
};

// Takes the next token off `text`.
absl::StatusOr<Token> NextToken(std::string_view &text) {
  static const absl::NoDestructor<RE2> kSpace(R"((?:\s|\\\n|#[^\n]*)*)");
  static const absl::NoDestructor<RE2> kLong(
      R"re((?s)r?(?:"""(.*?)"""|'''(.*?)'''))re");
  static const absl::NoDestructor<RE2> kShort(
      R"re((r?)(?:"((?:[^"\\\n]|\\.)*)"|'((?:[^'\\\n]|\\.)*)'))re");
  static const absl::NoDestructor<RE2> kName(R"([A-Za-z0-9_][\w.]*)");
  RE2::Consume(&text, *kSpace);
  if (text.empty()) return Token{};
  std::string_view one;
  std::string_view other;
  if (RE2::Consume(&text, *kLong, &one, &other)) {
    return Token{.kind = TokenKind::kString,
                 .text = std::string(one.empty() ? other : one)};
  }
  std::string_view raw;
  if (RE2::Consume(&text, *kShort, &raw, &one, &other)) {
    std::string_view written = one.empty() ? other : one;
    Token token{.kind = TokenKind::kString, .text = std::string(written)};
    if (std::string error;
        raw.empty() && !absl::CUnescape(written, &token.text, &error)) {
      return InvalidArgumentErrorBuilder()
             << "a string that cannot be read: " << written << ": " << error;
    }
    return token;
  }
  std::string_view before = text;
  if (RE2::Consume(&text, *kName)) {
    return Token{
        .kind = TokenKind::kName,
        .text = std::string(before.substr(0, before.size() - text.size()))};
  }
  if (text.front() == '"' || text.front() == '\'') {
    return InvalidArgumentErrorBuilder()
           << "a string that does not end: " << text.substr(0, text.find('\n'));
  }
  Token mark{.kind = TokenKind::kMark, .text = std::string(text.substr(0, 1))};
  text.remove_prefix(1);
  return mark;
}

// The strings a value holds, gathered from its tokens.
class ValueReader {
 public:
  // `depth` counts the brackets of the value that are open at `token`.
  void Read(const Token &token, size_t depth) {
    if (depth == 0) {
      ReadOutermost(token);
      return;
    }
    // `"a" + B` in a list computes the item, and so the value.
    if (Computes(token)) computed_ = true;
    if (depth > 1) return;
    if (token.Is(",")) wanted_ = true;
    if (token.Is(":")) wanted_ = false;  // the value of a dictionary's key
    if (token.kind == TokenKind::kString && wanted_) Add(token);
    joins_ = token.kind == TokenKind::kString;
  }

  std::vector<std::string> Take() {
    if (computed_) strings_.clear();
    return std::exchange(strings_, {});
  }

 private:
  static bool Computes(const Token &token) {
    static constexpr std::array<std::string_view, 5> kMarks = {",", ":", "[",
                                                               "{", "("};
    static constexpr std::array<std::string_view, 3> kConstants = {
        "True", "False", "None"};
    if (token.kind == TokenKind::kMark) {
      return !absl::c_linear_search(kMarks, token.text);
    }
    return token.kind == TokenKind::kName &&
           !absl::ascii_isdigit(
               static_cast<unsigned char>(token.text.front())) &&
           !absl::c_linear_search(kConstants, token.text);
  }

  void ReadOutermost(const Token &token) {
    if (token.kind == TokenKind::kString && !bracket_) {
      Add(token);
      joins_ = true;
      return;
    }
    // One list or dictionary is a value; anything after it computes one.
    bool opens = token.Is("[") || token.Is("{");
    if (!opens || bracket_ || !strings_.empty()) computed_ = true;
    bracket_ = true;
    joins_ = false;
  }

  // Two strings side by side are one.
  void Add(const Token &token) {
    if (joins_) {
      strings_.back() += token.text;
    } else {
      strings_.push_back(token.text);
    }
  }

  std::vector<std::string> strings_;
  bool wanted_ = true;    // the next string is an item or a key
  bool joins_ = false;    // the last token was a string that was added
  bool bracket_ = false;  // the value began with a bracket, or is computed
  bool computed_ = false;
};

bool Opens(const Token &token) {
  return token.Is("(") || token.Is("[") || token.Is("{");
}

bool Closes(const Token &token) {
  return token.Is(")") || token.Is("]") || token.Is("}");
}

// Gathers the arguments of a call from its tokens.
class ArgumentsReader {
 public:
  explicit ArgumentsReader(ModuleCall &call) : call_(call) {}

  // Reads `token`, and returns whether it ends the call.
  bool Read(const Token &token) {
    if (depth_ == 0 && (token.Is(",") || token.Is(")"))) {
      EndArgument();
      return token.Is(")");
    }
    if (depth_ == 0 && token.Is("=") && name_.empty() &&
        last_.kind == TokenKind::kName) {
      name_ = last_.text;
      value_ = ValueReader();
    } else {
      ReadValue(token);
    }
    last_ = token;
    return false;
  }

 private:
  void EndArgument() {
    std::vector<std::string> strings = value_.Take();
    if (!name_.empty()) call_.arguments[name_] = std::move(strings);
    name_.clear();
    value_ = ValueReader();
    last_ = Token{};
  }

  void ReadValue(const Token &token) {
    if (Closes(token)) {
      --depth_;
      return;
    }
    value_.Read(token, depth_);
    if (Opens(token)) ++depth_;
  }

  ModuleCall &call_;
  std::string name_;  // of the argument, once its `=` is read
  ValueReader value_;
  Token last_;
  size_t depth_ = 0;
};

// Reads the arguments of a call into `call`, from behind its opening
// parenthesis to its closing one.
absl::Status ReadArguments(std::string_view &text, ModuleCall &call) {
  ArgumentsReader reader(call);
  while (true) {
    ASSIGN_OR_RETURN(Token token, NextToken(text));
    if (token.kind == TokenKind::kEnd) {
      return InvalidArgumentErrorBuilder()
             << "the call of " << call.function << " does not end";
    }
    if (reader.Read(token)) return absl::OkStatus();
  }
}

}  // namespace

std::string ModuleCall::Text(std::string_view name) const {
  auto found = arguments.find(name);
  if (found == arguments.end() || found->second.size() != 1) return "";
  return found->second.front();
}

absl::StatusOr<std::vector<ModuleCall>> ParseModuleFile(std::string_view text) {
  std::vector<ModuleCall> calls;
  Token before;
  Token last;
  while (true) {
    ASSIGN_OR_RETURN(Token token, NextToken(text));
    if (token.kind == TokenKind::kEnd) return calls;
    if (token.Is("(") && last.kind == TokenKind::kName) {
      ModuleCall call{.function = last.text, .arguments = {}};
      RETURN_IF_ERROR(ReadArguments(text, call));
      if (!before.Is("=")) calls.push_back(std::move(call));
      token = Token{.kind = TokenKind::kMark, .text = ")"};
    }
    before = std::exchange(last, std::move(token));
  }
}

}  // namespace dcfs
