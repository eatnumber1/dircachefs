// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// Each rule the kernel holds a reply of dcfs's to (the `reply` and `rule` rows
// of fusewire's kernel/extract/table.txt) has one answer in reply_answers.txt,
// and each answer a rule. The key is all that an answer leans on, a condition
// with what both its ends return or a rule's words, so a rule that changes asks
// again, and one that fusewire only words otherwise does not (StaysOf). One
// that is only about requests dcfs does not serve and notifications it does not
// send, by the row's `for=`, has no answer until dcfs does. What an answer
// cites is there; whether its words are true, a person reads.
#include <linux/fuse.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/files.h"
#include "dcfs/fuse_init_policy.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/init_choice.h"
#include "fusewire/served.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "re2/re2.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

using ::testing::AnyOf;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::Not;

using Names = absl::btree_set<std::string>;

// The INIT flags dcfs grants a kernel that offers every one.
uint64_t FlagsDcfsGrants() {
  constexpr uint32_t kPageSize = 4096;
  absl::StatusOr<InitChoice> choice = ChooseInit(
      {.major = kFuseProtocolMajor,
       .minor = kFuseProtocolMinor,
       .flags = ~uint64_t{0}},
      /*max_backing_stack_depth=*/0, kPageSize, SymlinkRereads::kKernel,
      PosixAcls::kKernel, CloseOrder::kMayBePassed);
  EXPECT_THAT(choice, absl_testing::IsOk());
  return choice.ok() ? choice->grants.flags() : 0;
}

// Whether dcfs answers `opcode` with more than ENOSYS. fuse_wire decodes some
// that it does not serve (dcfs/fuse_dispatch.cc;
// TransactionCountTest.EveryRequestDcfsServesHasACase holds which).
bool DcfsServes(uint32_t opcode) {
  constexpr std::array kDecodedOnly = {FUSE_STATX, FUSE_SYNCFS, FUSE_GETLK,
                                       FUSE_SETLK, FUSE_SETLKW, FUSE_POLL};
  return Serves(opcode) && !absl::c_linear_search(kDecodedOnly, opcode);
}

std::string ReadPath(const std::string &path) {
  absl::StatusOr<std::string> text = ReadFileToString(path);
  EXPECT_THAT(text, absl_testing::IsOk()) << path;
  return text.ok() ? *text : "";
}

std::string Read(std::string_view variable) {
  return ReadPath(RequiredVariable(variable));
}

std::vector<std::string> LinesOf(std::string_view variable) {
  std::vector<std::string> lines =
      absl::StrSplit(Read(variable), '\n', absl::SkipEmpty());
  std::erase_if(lines, [](const std::string &line) {
    return absl::StartsWith(line, "#");
  });
  return lines;
}

// The rules of the table, over its kernels.
struct Rules {
  // Whose replies each condition is about: `FILE:FUNC `CONDITION` ENDS`.
  absl::btree_map<std::string, Names> conditions;
  Names read;                                  // `rule NAME: WORDS`
  absl::btree_map<std::string, uint32_t> ops;  // by name
};

// What stays of the ends of a condition when fusewire reads the same kernel
// better: what each returns, and what it refuses for certain. That something
// "may" be refused further on is left out, for that is a row of its own, of the
// function that refuses; so is whose inode it is that is bad. What else an end
// says is of a kind this does not know, and fails: it is either to be left out
// here too, or every answer under it is to be read again.
// Not caught yet: that a function which may refuse further on has no such row.
// The table does not name them all (F4196).
std::string StaysOf(std::string ends) {
  static constexpr LazyRE2 kFurtherOn = {
      .pattern_ = R"(, and (?:what [^,;]* calls may refuse too|)"
                  R"([^,;]* may (?:be bad|be aborted|have an error)))"};
  static constexpr LazyRE2 kWhoseInode = {
      .pattern_ = R"(, and (?:`[^`]*`|an inode of [^,;]*'s) is bad)"};
  static constexpr LazyRE2 kMore = {.pattern_ = R"(, and ([^,;]*))"};
  static constexpr LazyRE2 kKnown = {
      .pattern_ =
          R"(an inode is bad|the connection (?:is aborted|has an error)|)"
          R"(\w+ is given -E\w+)"};
  RE2::GlobalReplace(&ends, *kFurtherOn, "");
  RE2::GlobalReplace(&ends, *kWhoseInode, ", and an inode is bad");
  std::string_view rest = ends;
  std::string more;
  while (RE2::FindAndConsume(&rest, *kMore, &more)) {
    EXPECT_TRUE(RE2::FullMatch(more, *kKnown))
        << "a new kind of end: " << more << " in" << ends;
  }
  return ends;
}

// A `reply` row, `KERNEL FILE:FUNC reply#N if `CONDITION` | then END | else
// END | for=NAMES`, or `holds if` and no ends, with what the macros stand for
// after the condition, or a `switch`, `if `VALUE` | `CASE`, ...: END | else:
// END | for=NAMES`: its key and whose replies it is about.
void AddCondition(std::string_view line, Rules &rules) {
  std::vector<std::string_view> quoted = absl::StrSplit(line, '`');
  std::vector<std::string_view> whose = absl::StrSplit(line, " | for=");
  constexpr size_t kFewestQuoted = 3;
  ASSERT_GE(quoted.size(), kFewestQuoted) << line;
  ASSERT_EQ(whose.size(), 2u) << line;
  std::vector<std::string_view> words = absl::StrSplit(quoted[0], ' ');
  std::string ends = " is what it says";
  if (!absl::StrContains(quoted[0], " holds if ")) {
    size_t then = whose[0].rfind(" | then ");
    size_t cases = whose[0].find("` | ");
    if (then != std::string_view::npos) {
      ends = absl::StrReplaceAll(
          whose[0].substr(then),
          {{" | then ", " then "}, {" | else ", ", else "}});
    } else {
      ASSERT_NE(cases, std::string_view::npos) << line;
      constexpr size_t kBetween = 4;
      ends = absl::StrCat(" switch ",
                          absl::StrReplaceAll(whose[0].substr(cases + kBetween),
                                              {{" | ", "; "}}));
    }
    ends = StaysOf(std::move(ends));
  }
  Names &names =
      rules.conditions[absl::StrCat(words[1], " `", quoted[1], "`", ends)];
  for (std::string_view name : absl::StrSplit(whose[1], ", ")) {
    names.emplace(name);
  }
}

// A `rule` row, `KERNEL rule NAME | FUNCTIONS | WORDS`.
void AddRead(std::string_view line, std::string_view name, Rules &rules) {
  std::vector<std::string_view> fields =
      absl::StrSplit(line, absl::MaxSplits(" | ", 2));
  constexpr size_t kFields = 3;
  ASSERT_EQ(fields.size(), kFields) << line;
  rules.read.insert(absl::StrCat("rule ", name, ": ", fields[2]));
}

Rules ReadRules() {
  Rules rules;
  for (const std::string &line : LinesOf("TABLE")) {
    std::vector<std::string_view> words =
        absl::StrSplit(line, ' ', absl::SkipEmpty());
    constexpr size_t kOpName = 3;  // KERNEL op VALUE NAME
    uint32_t value = 0;
    if (words.size() <= kOpName) continue;
    if (words[1] == "rule") {
      AddRead(line, words[2], rules);
    } else if (absl::StartsWith(words[2], "reply#")) {
      AddCondition(line, rules);
    } else if (words[1] == "op" && absl::SimpleAtoi(words[2], &value)) {
      rules.ops.emplace(words[kOpName], value);
    }
  }
  return rules;
}

struct Answer {
  std::string rule;              // its key, or a file
  std::vector<std::string> how;  // its words
  std::string why;
};

std::vector<Answer> ReadAnswers() {
  constexpr std::string_view kBetween = " | ";
  constexpr size_t kNone = std::string_view::npos;
  std::vector<Answer> answers;
  for (std::string_view line : LinesOf("ANSWERS")) {
    // A condition may have a ` | ` between its backticks.
    size_t from = 0;
    if (!absl::StartsWith(line, "rule ")) {
      size_t open = line.find('`');
      from = open == kNone ? 0 : line.find('`', open + 1);
    }
    size_t end = line.find(kBetween, from);
    EXPECT_NE(end, kNone) << "no answer: " << line;
    if (end == kNone) continue;
    std::vector<std::string_view> parts = absl::StrSplit(
        line.substr(end + kBetween.size()), absl::MaxSplits(kBetween, 1));
    answers.push_back({.rule = std::string(line.substr(0, end)),
                       .how = absl::StrSplit(parts[0], ' '),
                       .why = parts.size() > 1 ? std::string(parts[1]) : ""});
  }
  return answers;
}

// The code of the C++ file `path`: its lines without their `//` comments.
std::string CodeOf(const std::string &path) {
  std::vector<std::string> lines = absl::StrSplit(ReadPath(path), '\n');
  for (std::string &line : lines) line = line.substr(0, line.find("//"));
  return absl::StrJoin(lines, "\n");
}

// The names in `code` that are `name`, or start with it.
Names NamesOf(std::string_view code, std::string_view name) {
  Names names;
  auto in_name = [](char c) {
    return absl::ascii_isalnum(static_cast<unsigned char>(c)) || c == '_';
  };
  for (size_t at = code.find(name); at != std::string_view::npos;
       at = code.find(name, at + 1)) {
    if (at > 0 && in_name(code[at - 1])) continue;
    size_t end = at;
    while (end < code.size() && in_name(code[end])) ++end;
    names.emplace(code.substr(at, end - at));
  }
  return names;
}

// The names that start with `prefix` in the sources of our own that the daemon
// is built from.
Names NamedByTheDaemon(std::string_view prefix) {
  Names named;
  for (const std::string &path : LinesOf("SHIPPED_SOURCES")) {
    if (absl::StartsWith(path, "dcfs/") ||
        absl::StartsWith(path, "../bedrock+/bedrock/") ||
        absl::StartsWith(path, "../fusewire+/fusewire/")) {
      named.merge(NamesOf(CodeOf(path), prefix));
    }
  }
  return named;
}

// The notifications dcfs may send.
Names Sent() { return NamedByTheDaemon("FUSE_NOTIFY_"); }

// The heading `text` as its link has it: lower case, hyphens for spaces, and
// no other sign.
std::string LinkOf(std::string_view text) {
  std::string link;
  for (char c : text) {
    auto byte = static_cast<unsigned char>(c);
    if (absl::ascii_isalnum(byte) || c == '-' || c == '_') {
      link.push_back(absl::ascii_tolower(byte));
    } else if (c == ' ') {
      link.push_back('-');
    }
  }
  return link;
}

// Whether dcfs may send a reply that a rule of `whose` is about. An entry of
// the kernel's that is no request (`fuse_dev_operations.write_iter`), or a
// request the table does not name (`?`), may be any of dcfs's.
bool IsOfDcfs(const Names &whose, const Rules &rules, const Names &sent) {
  return absl::c_any_of(whose, [&](const std::string &name) {
    if (absl::StartsWith(name, "FUSE_NOTIFY_")) return sent.contains(name);
    auto op = rules.ops.find(name);
    return op == rules.ops.end() || DcfsServes(op->second);
  });
}

std::string_view FileOf(std::string_view condition) {
  return condition.substr(0, condition.find(':'));
}

TEST(ReplyAnswersTest, EveryRuleOfAReplyOfDcfsHasOneAnswerAndNothingElseHas) {
  Rules rules = ReadRules();
  Names sent = Sent();
  EXPECT_THAT(sent, Contains("FUSE_NOTIFY_INVAL_INODE"));
  Names asked;
  Names files;
  for (const auto &[condition, whose] : rules.conditions) {
    files.emplace(FileOf(condition));
    if (IsOfDcfs(whose, rules, sent)) asked.insert(condition);
  }
  asked.insert(rules.read.begin(), rules.read.end());
  ASSERT_THAT(rules.read, Not(IsEmpty()));
  Names answered;
  Names whole;
  for (const Answer &answer : ReadAnswers()) {
    EXPECT_TRUE(answered.insert(answer.rule).second)
        << "two answers of " << answer.rule;
    if (files.contains(answer.rule)) {
      EXPECT_EQ(answer.how[0], "not-granted") << answer.rule;
      whole.insert(answer.rule);
      continue;
    }
    EXPECT_TRUE(asked.contains(answer.rule))
        << "an answer of no rule of a reply dcfs sends: " << answer.rule;
  }
  for (const std::string &rule : asked) {
    EXPECT_NE(answered.contains(rule),
              whole.contains(std::string(FileOf(rule))))
        << "no answer, or one of the rule and one of its file: " << rule;
  }
}

// What of dcfs or of the proofs `how` cites is there.
class Citations {
 public:
  Citations()
      : rules_(ReadRules()), sent_(Sent()), granted_(FlagsDcfsGrants()) {
    // Of this package.
    proofs_ = {"call_copy_file_range", "change_copy", "change_copy_two_files",
               "change_write",         "reply_init",  "request_lookup",
               "request_opendir",      "write_back",  "write_buffered",
               "write_direct",         "xattr_list",  "xattr_list_local",
               "xattr_list_of_server"};
    for (const std::string &name : LinesOf("PROOFS")) proofs_.insert(name);
    for (const auto &[condition, whose] : rules_.conditions) {
      std::string_view function = condition;
      function = function.substr(function.find(':') + 1);
      functions_.emplace(function.substr(0, function.find(' ')));
    }
  }

  void Check(const Answer &answer) const {
    SCOPED_TRACE(answer.rule);
    const std::string &kind = answer.how[0];
    size_t cited = answer.how.size() - 1;
    if (kind == "of") {
      EXPECT_GT(cited, 0u);
      for (size_t i = 1; i <= cited; ++i) {
        EXPECT_TRUE(functions_.contains(answer.how[i])) << answer.how[i];
      }
      return;
    }
    EXPECT_EQ(answer.why.empty(), absl::StartsWith(kind, "not-"))
        << "why, or what needs no why";
    if (kind == "meaning" && cited == 0) return;
    if (kind == "proof") {
      EXPECT_GT(cited, 0u);
      for (size_t i = 1; i <= cited; ++i) CheckName(kind, answer.how[i]);
      return;
    }
    ASSERT_EQ(cited, kind == "test" ? 2u : 1u);
    if (kind == "test") {
      CheckTest(answer.how[1], answer.how[2]);
    } else {
      CheckName(kind, answer.how[1]);
    }
  }

 private:
  static void CheckTest(const std::string &file, const std::string &name) {
    std::vector<std::string_view> parts = absl::StrSplit(name, '.');
    ASSERT_EQ(parts.size(), 2u);
    std::string text = ReadPath(file);
    std::erase_if(text, absl::ascii_isspace);
    EXPECT_TRUE(absl::StrContains(
        text, absl::StrCat("(", parts[0], ",", parts[1], "){")))
        << file << " has no test " << name;
  }

  void CheckName(const std::string &kind, const std::string &name) const {
    if (kind == "proof") {
      EXPECT_TRUE(proofs_.contains(name)) << name;
    } else if (kind == "not-sent") {
      EXPECT_TRUE(absl::StartsWith(name, "FUSE_NOTIFY_")) << name;
      EXPECT_FALSE(sent_.contains(name)) << name << ": its rules need answers";
    } else if (kind == "not-served") {
      auto op = rules_.ops.find(name);
      ASSERT_TRUE(op != rules_.ops.end()) << name;
      EXPECT_FALSE(DcfsServes(op->second))
          << name << ": its rules need answers";
    } else if (kind == "not-granted") {
      absl::btree_map<std::string, uint64_t> flags = {
          {"FUSE_ALLOW_IDMAP", FUSE_ALLOW_IDMAP},
          {"FUSE_ASYNC_DIO", FUSE_ASYNC_DIO},
          {"FUSE_ATOMIC_O_TRUNC", FUSE_ATOMIC_O_TRUNC},
          {"FUSE_CREATE_SUPP_GROUP", FUSE_CREATE_SUPP_GROUP},
          {"FUSE_MAP_ALIGNMENT", FUSE_MAP_ALIGNMENT},
          {"FUSE_OVER_IO_URING", FUSE_OVER_IO_URING},
          {"FUSE_SECURITY_CTX", FUSE_SECURITY_CTX},
          {"FUSE_WRITEBACK_CACHE", FUSE_WRITEBACK_CACHE}};
      auto flag = flags.find(name);
      ASSERT_TRUE(flag != flags.end()) << name;
      EXPECT_EQ(granted_ & flag->second, 0u)
          << name << " is granted: its rules need answers";
    } else {
      EXPECT_THAT(kind, AnyOf("from", "meaning", "declared"));
      CheckPlace(name);
    }
  }

  // `FILE:NAME`, which the file's code has, or `FILE#HEADING`.
  static void CheckPlace(const std::string &place) {
    std::vector<std::string> named =
        absl::StrSplit(place, absl::MaxSplits(':', 1));
    if (named.size() == 2) {
      EXPECT_THAT(NamesOf(CodeOf(named[0]), named[1]), Contains(named[1]))
          << place;
      return;
    }
    std::vector<std::string> section =
        absl::StrSplit(place, absl::MaxSplits('#', 1));
    ASSERT_EQ(section.size(), 2u) << place;
    Names headings;
    for (std::string_view line : absl::StrSplit(ReadPath(section[0]), '\n')) {
      if (!absl::StartsWith(line, "#")) continue;
      headings.insert(LinkOf(line.substr(line.find(' ') + 1)));
    }
    EXPECT_THAT(headings, Contains(section[1])) << place;
  }

  Rules rules_;
  Names sent_;  // the notifications dcfs sends
  uint64_t granted_;
  Names proofs_;     // the names of the proofs of a reply
  Names functions_;  // those with a condition in the table
};

TEST(ReplyAnswersTest, WhatAnAnswerCitesIsThere) {
  Citations citations;
  std::vector<Answer> answers = ReadAnswers();
  ASSERT_THAT(answers, Not(IsEmpty()));
  for (const Answer &answer : answers) citations.Check(answer);
}

// What several answers take for granted: dcfs's kernel keeps no writes of a
// write(2) for later, so that each count dcfs answers goes to the program.
TEST(ReplyAnswersTest, NoWritebackCacheIsGranted) {
  EXPECT_EQ(FlagsDcfsGrants() & FUSE_WRITEBACK_CACHE, 0u);
}

// What the answers of the device's other ioctls rest on, and those of the
// extent maps that one of them makes. Our ioctls are typed by their name
// (bedrock/backing_syscalls.h), so none is made that no source names. No proof:
// tried a harness as reply_init's, but it runs one function, and this is of all
// that the daemon is built from.
TEST(ReplyAnswersTest, TheDeviceGetsTwoIoctlsAlone) {
  EXPECT_THAT(
      NamedByTheDaemon("FUSE_DEV_IOC_"),
      ElementsAre("FUSE_DEV_IOC_BACKING_CLOSE", "FUSE_DEV_IOC_BACKING_OPEN"));
}

}  // namespace
}  // namespace dcfs
