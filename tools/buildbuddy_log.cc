// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/buildbuddy_log.h"

// WIFEXITED and WEXITSTATUS: misc-include-cleaner attributes the POSIX macros
// to this C header (docs/style.md, "A POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <stdlib.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/time/civil_time.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"

namespace dcfs {
namespace {

// The words of a bazelrc line: split at white space, the quotes removed (a
// header has no white space inside quotes), those from a word that starts a
// comment dropped.
std::vector<std::string> Words(std::string_view line) {
  std::vector<std::string> words;
  for (std::string_view word :
       absl::StrSplit(line, absl::ByAnyChar(" \t\r"), absl::SkipEmpty())) {
    if (word.starts_with('#')) break;
    words.push_back(absl::StrReplaceAll(word, {{"\"", ""}, {"'", ""}}));
  }
  return words;
}

// The key that a header value (`name=value`) sets, if it is the key header.
std::optional<std::string> KeyOf(std::string_view header) {
  constexpr std::string_view kKeyHeader = "x-buildbuddy-api-key=";
  if (!absl::StartsWithIgnoreCase(header, kKeyHeader)) return std::nullopt;
  return std::string(header.substr(kKeyHeader.size()));
}

// The key that the word at `index` sets, as `--option=header` or as `--option`
// with the header the next word.
std::optional<std::string> KeyAt(const std::vector<std::string> &words,
                                 size_t index) {
  for (std::string_view option : {"--remote_header", "--bes_header"}) {
    std::string_view word = words[index];
    if (word == option && index + 1 < words.size()) {
      return KeyOf(words[index + 1]);
    }
    if (absl::StartsWith(word, absl::StrCat(option, "="))) {
      return KeyOf(word.substr(option.size() + 1));
    }
  }
  return std::nullopt;
}

}  // namespace

absl::StatusOr<std::string> ParseApiKey(std::string_view bazelrc) {
  std::optional<std::string> key;
  for (std::string_view line : absl::StrSplit(bazelrc, '\n')) {
    std::vector<std::string> words = Words(line);
    for (size_t i = 0; i < words.size(); ++i) {
      std::optional<std::string> found = KeyAt(words, i);
      if (found.has_value() && !found->empty()) key = std::move(found);
    }
  }
  if (!key.has_value()) {
    return NotFoundErrorBuilder()
           << "no --remote_header or --bes_header option of the bazelrc sets "
              "the x-buildbuddy-api-key header";
  }
  return *std::move(key);
}

namespace {

// `text` as a double-quoted value of curl's configuration (curl(1), "-K,
// --config": inside quotes a backslash escapes \, ", t, n, r and v).
std::string Quoted(std::string_view text) {
  std::string out = "\"";
  for (char c : text) {
    if (c == '\\' || c == '"') out.push_back('\\');
    if (c == '\n') {
      out += "\\n";
    } else if (c == '\r') {
      out += "\\r";
    } else if (c == '\t') {
      out += "\\t";
    } else {
      out.push_back(c);
    }
  }
  out.push_back('"');
  return out;
}

bool IsKeyCharacter(char c) {
  return absl::ascii_isalnum(static_cast<unsigned char>(c)) || c == '-' ||
         c == '_' || c == '.' || c == '~' || c == '+' || c == '/' || c == '=';
}

}  // namespace

absl::StatusOr<std::string> CurlConfig(std::string_view url,
                                       std::string_view key,
                                       std::optional<std::string_view> body) {
  for (char c : key) {
    if (!IsKeyCharacter(c)) {
      return InvalidArgumentErrorBuilder()
             << "the API key has a character a header cannot carry";
    }
  }
  std::string request =
      body.has_value()
          ? absl::StrCat("header = \"Content-Type: application/json\"\n",
                         "data-raw = ", Quoted(*body), "\n")
          : "";
  return absl::StrCat(
      "silent\n", "fail\n", "proto = \"=https\"\n",
      "write-out = \"\\n%{http_code}\"\n", "url = ", Quoted(url), "\n",
      "header = ", Quoted(absl::StrCat("x-buildbuddy-api-key: ", key)), "\n",
      request);
}

namespace {

// One request to `url`, a POST of `body` or without one a GET: the response
// body. An error calls it `call`.
absl::StatusOr<std::string> Request(const BuildBuddy &service,
                                    std::string_view call, std::string_view url,
                                    std::optional<std::string_view> body) {
  ASSIGN_OR_RETURN(std::string config, CurlConfig(url, service.key, body));
  std::vector<std::string> argv = {"curl", "-q", "--config", "-"};
  // Only the standard output: curl's own messages are off (`silent`), and its
  // standard error stays the caller's.
  // curl's environment is the service's, less SSLKEYLOGFILE: with it set curl
  // writes the TLS secrets of the session, the key's among them, to that file.
  std::vector<std::pair<std::string, std::string>> environment;
  for (const auto &[name, value] : service.environment) {
    if (name != "SSLKEYLOGFILE") environment.emplace_back(name, value);
  }
  absl::StatusOr<ProgramRun> started =
      RunProgram(service.curl, argv, Capture::kStdout,
                 {.environment = environment,
                  .replace_environment = true,
                  .input = config});
  if (!started.ok()) {
    return absl::StatusBuilder(started.status())
           << call << ": curl could not be run";
  }
  ProgramRun &run = *started;
  // The status code is the last line of the output (CurlConfig's write-out).
  std::string &output = run.output;
  size_t newline = output.rfind('\n');
  std::string status =
      newline == std::string::npos ? "none" : output.substr(newline + 1);
  if (!WIFEXITED(run.wait_status) || WEXITSTATUS(run.wait_status) != 0) {
    return InternalErrorBuilder()
           << call << " failed: curl "
           << (WIFEXITED(run.wait_status)
                   ? absl::StrCat("exited ", WEXITSTATUS(run.wait_status))
                   : "was killed")
           << ", HTTP status " << status;
  }
  return output.substr(0, newline);
}

}  // namespace

absl::StatusOr<std::string> CallApi(const BuildBuddy &service,
                                    std::string_view call,
                                    std::string_view request) {
  return Request(service, call, absl::StrCat(service.api, call), request);
}

namespace {

// One token of a JSON text.
struct Token {
  enum class Kind { kBeginObject, kEndObject, kBeginArray, kEndArray, kText };
  Kind kind = Kind::kText;
  // The text of a string, with its escapes read, or of a number or literal.
  std::string text;
  // Whether it is a string followed by a colon, a member's name.
  bool is_name = false;
};

// The tokens of a JSON text, one at a time: a lexer with no recursion, which
// leaves the structure to its reader (a parse tree of the response would take
// a recursive parser).
class JsonLexer {
 public:
  explicit JsonLexer(std::string_view text) : text_(text) {}

  // The next token, or nullopt at the end of the text.
  absl::StatusOr<std::optional<Token>> Next() {
    while (pos_ < text_.size() &&
           (absl::ascii_isspace(static_cast<unsigned char>(text_[pos_])) ||
            text_[pos_] == ',')) {
      ++pos_;
    }
    if (pos_ >= text_.size()) return std::nullopt;
    char c = text_[pos_];
    Token token;
    if (std::optional<Token::Kind> bracket = Bracket(c)) {
      ++pos_;
      token.kind = *bracket;
      return token;
    }
    if (c == '"') {
      ASSIGN_OR_RETURN(token.text, String());
      token.is_name = Colon();
      return token;
    }
    ASSIGN_OR_RETURN(token.text, Bare());
    return token;
  }

  absl::Status Error(std::string_view what) const {
    return InvalidArgumentErrorBuilder()
           << "the response is not JSON: " << what << " at byte " << pos_;
  }

 private:
  static std::optional<Token::Kind> Bracket(char c) {
    switch (c) {
      case '{':
        return Token::Kind::kBeginObject;
      case '}':
        return Token::Kind::kEndObject;
      case '[':
        return Token::Kind::kBeginArray;
      case ']':
        return Token::Kind::kEndArray;
      default:
        return std::nullopt;
    }
  }

  // Whether a colon follows (after white space); takes it.
  bool Colon() {
    while (pos_ < text_.size() &&
           absl::ascii_isspace(static_cast<unsigned char>(text_[pos_]))) {
      ++pos_;
    }
    if (pos_ < text_.size() && text_[pos_] == ':') {
      ++pos_;
      return true;
    }
    return false;
  }

  // A number or true, false or null: the text up to a delimiter.
  absl::StatusOr<std::string> Bare() {
    size_t start = pos_;
    while (pos_ < text_.size() && text_[pos_] != ',' && text_[pos_] != '}' &&
           text_[pos_] != ']' &&
           !absl::ascii_isspace(static_cast<unsigned char>(text_[pos_]))) {
      ++pos_;
    }
    std::string word(text_.substr(start, pos_ - start));
    double number = 0;
    if (word != "true" && word != "false" && word != "null" &&
        !absl::SimpleAtod(word, &number)) {
      return Error("a word that is no value");
    }
    return word;
  }

  // The character after a backslash.
  absl::StatusOr<char> Escape() {
    if (pos_ >= text_.size()) return Error("a string is not closed");
    char c = text_[pos_++];
    switch (c) {
      case 'n':
        return '\n';
      case 't':
        return '\t';
      case 'r':
        return '\r';
      case 'b':
        return '\b';
      case 'f':
        return '\f';
      case 'u':
        return UnicodeEscape();
      default:
        return c;  // \\ \" \/ stand for themselves
    }
  }

  // \uXXXX: the ASCII range is kept; the URIs and names that this tool reads
  // have nothing else.
  absl::StatusOr<char> UnicodeEscape() {
    constexpr size_t kHexDigits = 4;
    constexpr uint32_t kAsciiLimit = 0x80;
    uint32_t code = 0;
    if (pos_ + kHexDigits > text_.size() ||
        !absl::SimpleHexAtoi(text_.substr(pos_, kHexDigits), &code)) {
      return Error("a bad \\u escape");
    }
    pos_ += kHexDigits;
    return code < kAsciiLimit ? static_cast<char>(code) : '?';
  }

  absl::StatusOr<std::string> String() {
    ++pos_;  // the opening quote
    std::string out;
    while (pos_ < text_.size() && text_[pos_] != '"') {
      char c = text_[pos_++];
      if (c == '\\') {
        ASSIGN_OR_RETURN(c, Escape());
      }
      out.push_back(c);
    }
    if (pos_ >= text_.size()) return Error("a string is not closed");
    ++pos_;  // the closing quote
    return out;
  }

  std::string_view text_;
  size_t pos_ = 0;
};

// The actions of a GetAction response: its `action` array, each with its
// `shard`, `run` and `attempt` and the `name` and `uri` of its `file` entries,
// and its `nextPageToken`. The path of a token is the member names of the
// containers around it, one component each (an array's elements have the
// array's name).
class ActionReader {
 public:
  absl::Status Read(std::string_view response) {
    JsonLexer lexer(response);
    while (true) {
      ASSIGN_OR_RETURN(std::optional<Token> token, lexer.Next());
      if (!token.has_value()) break;
      RETURN_IF_ERROR(Take(*token, lexer));
    }
    if (!path_.empty()) return lexer.Error("the text ends early");
    return absl::OkStatus();
  }

  ActionPage Page() { return std::move(page_); }

 private:
  bool PathIs(std::initializer_list<std::string_view> names) const {
    return std::ranges::equal(path_, names);
  }

  absl::Status Take(const Token &token, const JsonLexer &lexer) {
    if (token.kind == Token::Kind::kBeginObject ||
        token.kind == Token::Kind::kBeginArray) {
      path_.push_back(name_);
      if (PathIs({"", "action", "action"})) page_.actions.emplace_back();
    } else if (token.kind == Token::Kind::kText) {
      if (token.is_name) {
        name_ = token.text;
      } else {
        Value(token.text);
      }
    } else {
      if (path_.empty()) return lexer.Error("a closing bracket alone");
      if (PathIs({"", "action", "action", "file", "file"})) EndFile();
      // The name that opened it is the one its siblings are in.
      name_ = path_.back();
      path_.pop_back();
    }
    return absl::OkStatus();
  }

  void EndFile() {
    // A file at this path is inside an action that began (Take).
    page_.actions.back().files.push_back(std::move(file_));
    file_ = FileEntry();
  }

  void Value(const std::string &text) {
    if (PathIs({""})) {
      if (name_ == "nextPageToken") page_.next_page_token = text;
    } else if (PathIs({"", "action", "action"})) {
      ActionValue(text);
    } else if (PathIs({"", "action", "action", "file", "file"})) {
      if (name_ == "name") file_.name = text;
      if (name_ == "uri") file_.uri = text;
    }
  }

  // A number of the action just begun: its shard, run or attempt.
  void ActionValue(const std::string &text) {
    int64_t number = 0;
    if (!absl::SimpleAtoi(text, &number)) return;
    ActionEntry &action = page_.actions.back();
    if (name_ == "shard") action.shard = number;
    if (name_ == "run") action.run = number;
    if (name_ == "attempt") action.attempt = number;
  }

  std::vector<std::string> path_;
  std::string name_;
  FileEntry file_;
  ActionPage page_;
};

std::string JsonString(std::string_view text) {
  std::string out = "\"";
  for (char c : text) {
    if (c == '"' || c == '\\') out.push_back('\\');
    out.push_back(c);
  }
  out.push_back('"');
  return out;
}

// The uri of the file `name` of the latest run and attempt of each shard that
// has it, by shard.
absl::btree_map<int64_t, std::string> UrisByShard(
    const std::vector<ActionEntry> &actions, std::string_view name,
    std::optional<int64_t> shard) {
  absl::btree_map<int64_t, std::string> uris;
  absl::btree_map<int64_t, std::pair<int64_t, int64_t>> latest;
  for (const ActionEntry &action : actions) {
    if (shard.has_value() && action.shard != *shard) continue;
    for (const FileEntry &file : action.files) {
      if (file.name != name) continue;
      std::pair attempt(action.run, action.attempt);
      auto [found, added] = latest.emplace(action.shard, attempt);
      // The later one on a tie.
      if (!added && attempt < found->second) continue;
      found->second = attempt;
      uris[action.shard] = file.uri;
    }
  }
  return uris;
}

// NotFound, naming the files there are.
absl::Status NoFile(const std::vector<ActionEntry> &actions,
                    std::string_view name, std::optional<int64_t> shard) {
  std::string names;
  for (const ActionEntry &action : actions) {
    for (const FileEntry &file : action.files) {
      absl::StrAppend(&names, names.empty() ? "" : ", ", file.name);
    }
  }
  return NotFoundErrorBuilder()
         << "no action has a file " << name
         << (shard.has_value() ? absl::StrCat(" in shard ", *shard) : "")
         << "; the files are: " << (names.empty() ? "none" : names);
}

}  // namespace

absl::StatusOr<ActionPage> ParseActionPage(std::string_view response) {
  ActionReader reader;
  RETURN_IF_ERROR(reader.Read(response));
  return reader.Page();
}

absl::StatusOr<std::string> FindFileUri(const std::vector<ActionEntry> &actions,
                                        std::string_view name,
                                        std::optional<int64_t> shard) {
  absl::btree_map<int64_t, std::string> uris =
      UrisByShard(actions, name, shard);
  if (uris.size() > 1) {
    std::string shards =
        absl::StrJoin(uris, ", ", [](std::string *out, const auto &uri) {
          absl::StrAppend(out, uri.first);
        });
    return FailedPreconditionErrorBuilder()
           << name << " is in " << uris.size() << " shards (" << shards
           << "): name one";
  }
  if (uris.empty()) return NoFile(actions, name, shard);
  return uris.begin()->second;
}

absl::StatusOr<std::string> FetchTestFile(const BuildBuddy &service,
                                          std::string_view invocation,
                                          std::string_view label,
                                          std::string_view file,
                                          std::optional<int64_t> shard) {
  // chosen: 100 pages of actions, far more than a target has; a bound on the
  // loop, which ends at the last page of the response otherwise.
  constexpr int kMaxPages = 100;
  std::vector<ActionEntry> actions;
  std::string token;
  for (int page = 0;; ++page) {
    if (page == kMaxPages) {
      return ResourceExhaustedErrorBuilder()
             << "GetAction has more than " << kMaxPages << " pages";
    }
    // GetActionRequest's page_token and GetActionResponse's next_page_token
    // (proto/api/v1/action.proto).
    std::string request = absl::StrCat(
        R"({"selector":{"invocation_id":)", JsonString(invocation),
        ",\"target_label\":", JsonString(label), "}",
        token.empty() ? ""
                      : absl::StrCat(",\"page_token\":", JsonString(token)),
        "}");
    ASSIGN_OR_RETURN(std::string response,
                     CallApi(service, "GetAction", request));
    ASSIGN_OR_RETURN(ActionPage parsed, ParseActionPage(response));
    for (ActionEntry &action : parsed.actions) {
      actions.push_back(std::move(action));
    }
    // Read to the last page: a later page may hold another shard's file, or
    // a newer attempt of this one.
    if (parsed.next_page_token.empty()) break;
    if (parsed.next_page_token == token) {
      return InternalErrorBuilder() << "GetAction repeats its page token";
    }
    token = std::move(parsed.next_page_token);
  }
  ASSIGN_OR_RETURN(std::string uri, FindFileUri(actions, file, shard));
  return CallApi(service, "GetFile",
                 absl::StrCat("{\"uri\":", JsonString(uri), "}"));
}

absl::StatusOr<std::string> FetchUsage(const BuildBuddy &service,
                                       std::string_view start,
                                       std::string_view end) {
  absl::CivilDay first;
  absl::CivilDay last;
  if (!absl::ParseCivilTime(start, &first) ||
      !absl::ParseCivilTime(end, &last) || last < first) {
    return InvalidArgumentErrorBuilder()
           << "the usage is from a day YYYY-MM-DD to the same or a later one, "
              "not from "
           << start << " to " << end;
  }
  return Request(
      service, "the usage download",
      absl::StrCat(service.usage, "?start=", absl::FormatCivilTime(first),
                   "&end=", absl::FormatCivilTime(last)),
      std::nullopt);
}

}  // namespace dcfs
