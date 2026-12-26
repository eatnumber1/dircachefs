// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The check of the project's rules as a whole: each rule file's text is
// sentences of the rule language (rule_language.h), no two files say the same,
// and none contradicts another.
//
// The text of a rule file is what stands between its front matter and its
// `<!-- background -->` line. A file on the list of files not yet converted is
// not read; nor is one with a `source:`, which only points at a section of
// another guide.
#ifndef DCFS_TOOLS_RULE_CHECK_H_
#define DCFS_TOOLS_RULE_CHECK_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/types/span.h"
#include "tools/refusal.h"
#include "tools/rule_file.h"
#include "tools/rule_language.h"

namespace dcfs {

struct RuleSource {
  std::string path;
  std::string contents;
};

// The sentences of `text`: each ends with a full stop before a space, a line
// end or the end of `text`, and outside backticks. Line ends and repeated
// spaces become one space, and the mark of a list item (`- `) does too. Words
// after the last full stop are a sentence too, for the parser to refuse.
std::vector<std::string> SplitSentences(std::string_view text);

// The sentences of a rule file: those above its background.
std::vector<std::string> RuleSentences(const RuleFile &file);

// The paths of `list`, one to a line; a line that starts with `#` is a comment.
absl::btree_set<std::string> PathList(std::string_view list);

// Every refusal for `files`. `unconverted` holds the paths of the files not
// yet converted, and may name only such files.
//
// Two sentences of one file are not compared: a rule states its exceptions
// beside it. Between two files an exception is declared, by `exception_to` in
// the front matter of either.
std::vector<Refusal> CheckRules(
    absl::Span<const RuleSource> files, const WordList &words,
    const absl::btree_set<std::string> &unconverted);

}  // namespace dcfs

#endif  // DCFS_TOOLS_RULE_CHECK_H_
