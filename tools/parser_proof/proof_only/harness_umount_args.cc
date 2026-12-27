// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The arguments of umount's helper: ParseUmountArgs (dcfs/mount_dcfs.cc, as it
// is), for crux-llvm, over the words of kCases, most of whose bytes may be any.
// One run is of one PART of PARTS of them.
//
// Proved:
// - no word is dropped: each is the one mount point, or it is forwarded, whole
//   and in its order, an option's argument with it; only with -V are the
//   operands, any number of them, passed over;
// - which words are options, which take an argument, and which bits of the
//   answer each sets, are the reference's, which reads one word after another;
// - a refusal is only for an argument that is missing after a short option, or
//   for another number of mount points than one where -V is not given; it is
//   InvalidArgument, marked as a usage error (exit status 1).
//
// Not covered: more or longer words than those of kCases (from one word to the
// next the answer so far is all that is kept); the words of a refusal; that no
// byte is read before it is written (any_heap_stub.cc and ANY_STACK_REWRITE
// give such a byte any value).

#include <cstddef>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/mount_dcfs.h"
#include "tools/parser_proof/text_harness.h"
#include "tools/parser_proof/usage_ghost.h"
#include "tools/parser_proof/words_harness.h"

namespace dcfs {
namespace {

// What the words so far come to.
struct Expected {
  std::vector<std::string> operands;
  UmountArgs parsed;
  // The word before is an option whose argument is the next one, and whether
  // it may be missing (a long option's: umount itself then refuses it).
  bool awaited = false;
  bool may_be_missing = false;
};

void TakeLong(Expected &expected, std::string_view word) {
  size_t equals = 0;
  while (equals < word.size() && word[equals] != '=') ++equals;
  std::string_view name = word.substr(0, equals);
  if (SameText(name, "--lazy")) expected.parsed.lazy = true;
  if (SameText(name, "--verbose")) expected.parsed.verbose = true;
  bool with_argument =
      SameText(name, "--types") || SameText(name, "--test-opts");
  if (SameText(name, "--namespace")) {
    expected.parsed.other_namespace = true;
    with_argument = true;
  }
  expected.awaited = with_argument && equals == word.size();
  expected.may_be_missing = true;
}

void TakeShort(Expected &expected, std::string_view word) {
  for (size_t i = 1; i < word.size(); ++i) {
    char flag = word[i];
    if (flag == 'l') expected.parsed.lazy = true;
    if (flag == 'v') expected.parsed.verbose = true;
    if (flag == 'V') expected.parsed.version = true;
    if (flag == 'N') expected.parsed.other_namespace = true;
    if (flag == 'N' || flag == 't' || flag == 'O') {
      expected.awaited = i + 1 == word.size();
      expected.may_be_missing = false;
      return;
    }
  }
}

void Take(Expected &expected, const std::string &word) {
  if (expected.awaited) {
    expected.awaited = false;
  } else if (word.size() < 2 || word[0] != '-') {
    expected.operands.push_back(word);
    return;
  } else if (word[1] == '-') {
    TakeLong(expected, word);
  } else {
    TakeShort(expected, word);
  }
  expected.parsed.forwarded.push_back(word);
}

void Prove(const std::vector<std::string> &words) {
  Expected expected;
  for (const std::string &word : words) Take(expected, word);
  const UmountArgs &parsed = expected.parsed;
  bool refused = (expected.awaited && !expected.may_be_missing) ||
                 (!parsed.version && expected.operands.size() != 1);

  int marked = g_usage.marked;
  absl::StatusOr<UmountArgs> told = ParseUmountArgs(words);

  CheckText(told.ok() != refused, "verdict");
  if (!told.ok()) {
    CheckText(told.status().code() == absl::StatusCode::kInvalidArgument,
              "code");
  }
  CheckText(g_usage.marked - marked == (told.ok() ? 0 : 1), "usage-error");
#ifdef VACUITY_REFUSE
  if (!told.ok()) CheckText(false, "vacuity-refuse");
#endif
  if (!told.ok() || refused) return;
  CheckText(told->version == parsed.version, "version");
  CheckText(told->lazy == parsed.lazy, "lazy");
  CheckText(told->verbose == parsed.verbose, "verbose");
  CheckText(told->other_namespace == parsed.other_namespace, "namespace");
  CheckTexts(told->forwarded, parsed.forwarded, "forwarded");
  if (!parsed.version) {
    CheckText(SameText(told->target, expected.operands[0]), "target");
  }
#ifdef VACUITY_ACCEPT
  CheckText(false, "vacuity-accept");
#endif
}

constexpr std::initializer_list<std::initializer_list<Word>> kCases = {
    {},
    // Any words.
    {{"", 0}},
    {{"", 1}},
    {{"", 2}},
    {{"", 3}},
    {{"", 4}},
    {{"", 2}, {"", 1}},
    {{"", 2}, {"", 2}},
    {{"", 3}, {"", 1}},
    {{"", 1}, {"", 3}},
    {{"", 2}, {"", 2}, {"", 1}},
    {{"", 1}, {"", 2}, {"", 2}},
    // The long options that say something, or take an argument.
    {{"--lazy"}, {"", 1}},
    {{"--lazy", 1}, {"m"}},
    {{"--verbose"}, {"", 1}},
    {{"--verbose", 1}, {"m"}},
    {{"--force"}, {"", 2}},
    {{"m"}, {"--namespace"}},
    {{"--namespace"}, {"", 2}, {"m"}},
    {{"--namespace", 1}, {"", 2}},
    {{"--namespace=", 1}, {"m"}},
    {{"--types"}, {"", 2}, {"", 1}},
    {{"--types", 1}, {"", 2}},
    {{"--test-opts"}, {"", 2}, {"", 1}},
    {{"--test-opts", 1}, {"", 2}},
};

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::ForEachWords(
      dcfs::kCases, PART, PARTS,
      [](const std::vector<std::string> &words) { dcfs::Prove(words); });
  return 0;
}
