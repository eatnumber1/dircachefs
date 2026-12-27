// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/weakens_skips.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "weakens/weakens.h"

namespace dcfs {
namespace {

// The attributes that hold a skip list, a dict from the name of a check to
// the reason it may skip. The by-filesystem and by-kernel ones map a
// filesystem or a kernel to such a dict.
constexpr std::string_view kSkips = "expected_skips";
constexpr std::string_view kSkipsByFstype = "expected_skips_by_fstype";
constexpr std::string_view kSkipsByKernel = "expected_skips_by_kernel";
constexpr std::string_view kSkipsAsan = "expected_skips_asan";

// A reason that starts so marks a check that may skip or pass
// (test/qemu/refusals.bzl, MAY_PASS): the kernel's cache decides which.
constexpr std::string_view kMayPass = "may pass: ";

// The rule: per target (the call's `name`), attribute and check, an ADDED
// check is a finding (a new target's every check is added), and so is a
// reason that becomes a "may pass: " one. A removed check, a changed reason
// and a may-pass entry made strict are free. A list that is not a dict of
// string literals (comprehension, variable, call) is a finding when it is
// new or its text changed: the check fails closed.
constexpr std::string_view kAddedRule =
    "an added skip: a check of the test is now allowed to skip, and nothing "
    "shows it running";
constexpr std::string_view kMayPassRule =
    "a skip made may pass: a check that had to skip may now pass, so a skip "
    "that is not met is not noticed";
constexpr std::string_view kUnreadableRule =
    "a skip list the check cannot read statically (write it as a dict of "
    "string literals): what it allows to skip is not known";

struct Token {
  enum class Kind { kString, kWord, kPunct };
  Kind kind;
  std::string text = {};  // a string's value; the word or the punctuation
  int line;
};

bool IsWordChar(char c) {
  return absl::ascii_isalnum(static_cast<unsigned char>(c)) || c == '_';
}

constexpr size_t kTriple = 3;  // the quotes that open a long string

// The escape at `text[i]` (a backslash), decoded into `out` unless raw, and
// the index after it.
size_t LexEscape(std::string_view text, size_t i, bool raw, std::string &out,
                 int &line) {
  char next = text[i + 1];
  if (next == '\n') ++line;
  if (raw) {
    out += '\\';
  } else if (next == 'n') {
    next = '\n';
  } else if (next == 't') {
    next = '\t';
  }
  out += next;
  return i + 2;
}

// The text of a quoted string whose opening quote is `text[i]` (a triple
// quote opens a string that may span lines), decoded, and the index after it.
size_t LexString(std::string_view text, size_t i, bool raw, std::string &out,
                 int &line) {
  std::string closer(1, text[i]);
  if (text.substr(i).starts_with(std::string(kTriple, text[i]))) {
    closer = std::string(kTriple, text[i]);
  }
  i += closer.size();
  while (i < text.size() && !text.substr(i).starts_with(closer)) {
    if (text[i] == '\\' && i + 1 < text.size()) {
      i = LexEscape(text, i, raw, out, line);
      continue;
    }
    if (text[i] == '\n') ++line;
    out += text[i++];
  }
  return i < text.size() ? i + closer.size() : text.size();
}

// The word, or the string a prefix (r, b, rb) quotes, that starts at
// `text[i]`; the index after it.
size_t LexWord(std::string_view text, size_t i, std::vector<Token> &tokens,
               int &line) {
  size_t start = i;
  while (i < text.size() && IsWordChar(text[i])) ++i;
  std::string_view word = text.substr(start, i - start);
  bool quoted = i < text.size() && (text[i] == '"' || text[i] == '\'') &&
                word.find_first_not_of("rRbB") == std::string_view::npos;
  if (!quoted) {
    tokens.push_back(
        {.kind = Token::Kind::kWord, .text = std::string(word), .line = line});
    return i;
  }
  Token token{.kind = Token::Kind::kString, .text = "", .line = line};
  bool raw = word.find_first_of("rR") != std::string_view::npos;
  i = LexString(text, i, raw, token.text, line);
  tokens.push_back(std::move(token));
  return i;
}

// The punctuation at `text[i]`: a comparison or `**` is one token.
size_t LexPunct(std::string_view text, size_t i, std::vector<Token> &tokens,
                int line) {
  std::string_view two = text.substr(i, 2);
  size_t size =
      (two == "==" || two == "!=" || two == "<=" || two == ">=" || two == "**")
          ? 2
          : 1;
  tokens.push_back({.kind = Token::Kind::kPunct,
                    .text = std::string(text.substr(i, size)),
                    .line = line});
  return i + size;
}

// The tokens of a BUILD or .bzl file: its strings, words and punctuation,
// comments and layout dropped.
std::vector<Token> Lex(std::string_view text) {
  std::vector<Token> tokens;
  int line = 1;
  size_t i = 0;
  while (i < text.size()) {
    char c = text[i];
    if (c == '\n') ++line;
    if (c == '#') {
      i = text.find('\n', i);
      if (i == std::string_view::npos) i = text.size();
    } else if (c == '"' || c == '\'') {
      Token token{.kind = Token::Kind::kString, .text = "", .line = line};
      i = LexString(text, i, false, token.text, line);
      tokens.push_back(std::move(token));
    } else if (IsWordChar(c)) {
      i = LexWord(text, i, tokens, line);
    } else if (absl::ascii_isspace(static_cast<unsigned char>(c))) {
      ++i;
    } else {
      i = LexPunct(text, i, tokens, line);
    }
  }
  return tokens;
}

// A file's tokens, and for each bracket the index of its partner (npos when
// the file is not balanced there).
class Tokens {
 public:
  explicit Tokens(std::string_view contents) : tokens_(Lex(contents)) {
    partner_.assign(tokens_.size(), kNone);
    std::vector<size_t> open;
    for (size_t i = 0; i < tokens_.size(); ++i) {
      if (IsOpener(i)) {
        open.push_back(i);
      } else if (IsCloser(i) && !open.empty()) {
        partner_[open.back()] = i;
        partner_[i] = open.back();
        open.pop_back();
      }
    }
  }

  static constexpr size_t kNone = static_cast<size_t>(-1);

  size_t size() const { return tokens_.size(); }
  const Token &operator[](size_t i) const { return tokens_[i]; }
  size_t Partner(size_t i) const { return partner_[i]; }

  bool IsPunct(size_t i, std::string_view text) const {
    return i < size() && tokens_[i].kind == Token::Kind::kPunct &&
           tokens_[i].text == text;
  }
  bool IsWord(size_t i, std::string_view text) const {
    return i < size() && tokens_[i].kind == Token::Kind::kWord &&
           tokens_[i].text == text;
  }
  bool IsString(size_t i) const {
    return i < size() && tokens_[i].kind == Token::Kind::kString;
  }

  // The end of the item that starts at `i` in the range ending at `end`: the
  // next comma outside every bracket, or `end`.
  size_t ItemEnd(size_t i, size_t end) const {
    while (i < end && !IsPunct(i, ",")) {
      i = IsOpener(i) && partner_[i] != kNone && partner_[i] < end
              ? partner_[i] + 1
              : i + 1;
    }
    return i;
  }

  // The first `word` outside every bracket in [i, end), or kNone.
  size_t FindWord(size_t i, size_t end, std::string_view word) const {
    while (i < end && !IsWord(i, word)) {
      i = IsOpener(i) && partner_[i] != kNone && partner_[i] < end
              ? partner_[i] + 1
              : i + 1;
    }
    return i < end ? i : kNone;
  }

  // The text of [begin, end), for the identity of what it holds.
  std::string Text(size_t begin, size_t end) const {
    std::string text;
    for (size_t i = begin; i < end; ++i) {
      if (!text.empty()) text += ' ';
      absl::StrAppend(&text, IsString(i)
                                 ? absl::StrCat("\"", tokens_[i].text, "\"")
                                 : tokens_[i].text);
    }
    return text;
  }

 private:
  bool IsOpener(size_t i) const {
    return IsPunct(i, "(") || IsPunct(i, "[") || IsPunct(i, "{");
  }
  bool IsCloser(size_t i) const {
    return IsPunct(i, ")") || IsPunct(i, "]") || IsPunct(i, "}");
  }

  std::vector<Token> tokens_;
  std::vector<size_t> partner_;
};

// What a skip list says of one check.
struct Skip {
  std::string reason = {};
  bool may_pass = false;
  int line = 0;
};

// A skip list of a target, read: the checks (for the by-filesystem attribute
// `FSTYPE/CHECK`) or why it cannot be read, in `text`.
struct Site {
  std::string target;
  std::string attribute;
  bool readable = true;
  std::string text;  // the value's tokens, as the identity of an unread list
  int line = 0;
  absl::btree_map<std::string, Skip> skips = {};
};

// The reason that is [begin, end): string literals, joined by `+` or by
// layout, in parentheses or not.
std::optional<std::string> ReadReason(const Tokens &tokens, size_t begin,
                                      size_t end) {
  while (begin < end && tokens.IsPunct(begin, "(") &&
         tokens.Partner(begin) == end - 1) {
    ++begin;
    --end;
  }
  std::string reason = {};
  bool any = false;
  for (size_t i = begin; i < end; ++i) {
    if (tokens.IsString(i)) {
      reason += tokens[i].text;
      any = true;
    } else if (!tokens.IsPunct(i, "+")) {
      return std::nullopt;
    }
  }
  if (!any) return std::nullopt;
  return reason;
}

// The checks of the dict of [begin, end), each with a string-literal reason,
// added to `out` under `prefix`. False when it is not such a dict.
bool ReadFlat(const Tokens &tokens, size_t begin, size_t end,
              std::string_view prefix,
              absl::btree_map<std::string, Skip> &out) {
  if (!tokens.IsPunct(begin, "{") || tokens.Partner(begin) != end - 1) {
    return false;
  }
  size_t at = begin + 1;
  while (at < end - 1) {
    size_t value_end = tokens.ItemEnd(at + 2, end - 1);
    if (!tokens.IsString(at) || !tokens.IsPunct(at + 1, ":") ||
        value_end <= at + 2) {
      return false;
    }
    std::optional<std::string> reason = ReadReason(tokens, at + 2, value_end);
    if (!reason) return false;
    out[absl::StrCat(prefix, tokens[at].text)] =
        Skip{.reason = *reason,
             .may_pass = reason->starts_with(kMayPass),
             .line = tokens[at].line};
    at = value_end + 1;
  }
  return true;
}

// The same for the by-filesystem form: a dict of dicts, whose checks are
// named `FSTYPE/CHECK`.
bool ReadNested(const Tokens &tokens, size_t begin, size_t end,
                absl::btree_map<std::string, Skip> &out) {
  if (!tokens.IsPunct(begin, "{") || tokens.Partner(begin) != end - 1) {
    return false;
  }
  size_t at = begin + 1;
  while (at < end - 1) {
    size_t value_end = tokens.ItemEnd(at + 2, end - 1);
    if (!tokens.IsString(at) || !tokens.IsPunct(at + 1, ":") ||
        value_end <= at + 2 ||
        !ReadFlat(tokens, at + 2, value_end, absl::StrCat(tokens[at].text, "/"),
                  out)) {
      return false;
    }
    at = value_end + 1;
  }
  return true;
}

// The skip list that is [begin, end): a dict, or `DICT if CONDITION else
// DICT` (a list for some of a comprehension's targets), whose checks are
// together the ones the target may skip.
bool ReadValue(const Tokens &tokens, size_t begin, size_t end, bool nested,
               absl::btree_map<std::string, Skip> &out) {
  auto read = [&](size_t from, size_t to) {
    return nested ? ReadNested(tokens, from, to, out)
                  : ReadFlat(tokens, from, to, "", out);
  };
  if (!tokens.IsPunct(begin, "{") || tokens.Partner(begin) == Tokens::kNone ||
      tokens.Partner(begin) >= end) {
    return false;
  }
  size_t first_end = tokens.Partner(begin) + 1;
  if (!read(begin, first_end)) return false;
  if (first_end == end) return true;
  if (!tokens.IsWord(first_end, "if")) return false;
  size_t other = tokens.FindWord(first_end + 1, end, "else");
  return other != Tokens::kNone && read(other + 1, end);
}

bool IsKeyword(std::string_view word) {
  return word == "if" || word == "else" || word == "elif" || word == "in" ||
         word == "not" || word == "and" || word == "or" || word == "for" ||
         word == "return" || word == "lambda";
}

constexpr size_t kNameTokens = 3;  // `name = "literal"`
constexpr size_t kTwoBefore = 2;   // the token before the one before

// The name of a target that has none: the key or variable its call is stored
// under, else a name of the call alone.
std::string UnnamedTarget(const Tokens &tokens, size_t func) {
  if (func >= kTwoBefore) {
    if (tokens.IsPunct(func - 1, ":") && tokens.IsString(func - 2)) {
      return absl::StrCat(tokens[func].text, " ", tokens[func - 2].text);
    }
    if (tokens.IsPunct(func - 1, "=") &&
        tokens[func - 2].kind == Token::Kind::kWord) {
      return tokens[func - 2].text;
    }
  }
  return absl::StrCat(tokens[func].text, " call without a name");
}

// What the target of the call whose function is `tokens[func]` is called: its
// `name`, or when it has none the key or variable the call is stored under.
std::string TargetOf(const Tokens &tokens, size_t func, size_t open,
                     size_t close) {
  for (size_t at = open + 1; at < close;) {
    size_t end = tokens.ItemEnd(at, close);
    if (tokens.IsWord(at, "name") && tokens.IsPunct(at + 1, "=")) {
      if (end == at + kNameTokens && tokens.IsString(at + 2)) {
        return tokens[at + 2].text;
      }
      return tokens.Text(at + 2, end);
    }
    at = end + 1;
  }
  return UnnamedTarget(tokens, func);
}

bool IsSkipAttribute(std::string_view word) {
  return word == kSkips || word == kSkipsByFstype || word == kSkipsByKernel ||
         word == kSkipsAsan;
}

using Sites = absl::btree_map<std::string, Site>;

// A site of a target, added to `sites`; one of the same target and attribute
// is merged into the one there.
void AddSite(Site site, Sites &sites) {
  Site &known = sites[absl::StrCat(site.target, "\n", site.attribute)];
  if (known.target.empty()) {
    known = std::move(site);
    return;
  }
  known.readable = known.readable && site.readable;
  known.text = absl::StrCat(known.text, " ; ", site.text);
  known.skips.merge(site.skips);
}

// The skip lists among the keywords of the call that opens at `tokens[open]`.
void ReadCall(const Tokens &tokens, size_t open, Sites &sites) {
  size_t close = tokens.Partner(open);
  size_t func = open - 1;
  for (size_t at = open + 1; at < close;) {
    size_t end = tokens.ItemEnd(at, close);
    bool skips = tokens[at].kind == Token::Kind::kWord &&
                 IsSkipAttribute(tokens[at].text) &&
                 tokens.IsPunct(at + 1, "=");
    if (skips) {
      Site site{.target = TargetOf(tokens, func, open, close),
                .attribute = tokens[at].text,
                .text = tokens.Text(at + 2, end),
                .line = tokens[at].line};
      bool nested =
          site.attribute == kSkipsByFstype || site.attribute == kSkipsByKernel;
      site.readable = ReadValue(tokens, at + 2, end, nested, site.skips);
      AddSite(std::move(site), sites);
    }
    at = end + 1;
  }
}

// Whether `tokens[open]` opens the arguments of a call (not a `def`'s
// parameters, nor a parenthesis after a keyword).
bool IsCall(const Tokens &tokens, size_t open) {
  size_t func = open - 1;
  bool is_def = func >= 1 && tokens.IsWord(func - 1, "def");
  return tokens.IsPunct(open, "(") && tokens.Partner(open) != Tokens::kNone &&
         tokens[func].kind == Token::Kind::kWord &&
         !IsKeyword(tokens[func].text) && !is_def;
}

// The skip lists of a file, by target and attribute.
Sites ReadSites(std::string_view contents) {
  Sites sites;
  if (!absl::StrContains(contents, kSkips)) return sites;
  Tokens tokens(contents);
  for (size_t open = 1; open < tokens.size(); ++open) {
    if (IsCall(tokens, open)) ReadCall(tokens, open, sites);
  }
  return sites;
}

WeakensFinding Loosening(const FileDiff &file, const Site &site,
                         std::string_view check, const Skip *was,
                         const Skip *is, std::string_view rule) {
  return WeakensFinding{
      .kind = WeakensFindingKind::kLoosened,
      .name = absl::StrCat(site.target, " ", site.attribute, "[", check, "]"),
      .file = file.path,
      .line = is == nullptr ? site.line : is->line,
      .old_text = was == nullptr ? "" : was->reason,
      .new_text = is == nullptr ? "" : is->reason,
      .rule = std::string(rule)};
}

// The finding of a skip list that cannot be read, when it is new or changed.
void CompareUnreadable(const FileDiff &file, const Site &is, const Site *before,
                       std::vector<WeakensFinding> &findings) {
  if (before != nullptr && !before->readable && before->text == is.text) return;
  findings.push_back(
      WeakensFinding{.kind = WeakensFindingKind::kLoosened,
                     .name = absl::StrCat("cannot read the skip list of ",
                                          is.target, " (", is.attribute, ")"),
                     .file = file.path,
                     .line = is.line,
                     .old_text = before == nullptr ? "" : before->text,
                     .new_text = is.text,
                     .rule = std::string(kUnreadableRule)});
}

// The loosenings of a site of the new file, set against the site of the same
// target and attribute in the old file (none when it is new).
void CompareSite(const FileDiff &file, const Site &is, const Site *before,
                 std::vector<WeakensFinding> &findings) {
  if (!is.readable) {
    CompareUnreadable(file, is, before, findings);
    return;
  }
  bool comparable = before != nullptr && before->readable;
  for (const auto &[check, skip] : is.skips) {
    auto found = comparable ? before->skips.find(check) : is.skips.end();
    const Skip *old =
        comparable && found != before->skips.end() ? &found->second : nullptr;
    if (old == nullptr) {
      findings.push_back(
          Loosening(file, is, check, nullptr, &skip, kAddedRule));
    } else if (!old->may_pass && skip.may_pass) {
      findings.push_back(Loosening(file, is, check, old, &skip, kMayPassRule));
    }
  }
}

}  // namespace

bool IsSkipFile(std::string_view path) {
  std::string_view base = path.substr(path.rfind('/') + 1);
  return base == "BUILD.bazel" || base.ends_with(".bzl");
}

std::vector<WeakensFinding> SkipFindings(const FileDiff &file) {
  std::vector<WeakensFinding> findings;
  Sites was = ReadSites(file.old_contents);
  for (const auto &[key, is] : ReadSites(file.new_contents)) {
    auto at = was.find(key);
    CompareSite(file, is, at == was.end() ? nullptr : &at->second, findings);
  }
  return findings;
}

int UnreadableSkipLists(std::string_view contents) {
  int count = 0;
  for (const auto &[key, site] : ReadSites(contents)) {
    if (!site.readable) ++count;
  }
  return count;
}

bool SkipJudge::Reads(std::string_view path) const { return IsSkipFile(path); }

std::vector<WeakensFinding> SkipJudge::Findings(
    const FileDiff &file,
    const absl::flat_hash_set<std::string> & /*added_targets*/) const {
  return SkipFindings(file);
}

}  // namespace dcfs
