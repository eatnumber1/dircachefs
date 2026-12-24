// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// No opcode the decoder serves goes without a proof, or without a reason.
// Environment: TABLE (tools/fuse_extract/table.txt, for the names of the
// opcodes), PROVED (proved.txt: the FUSE_ names the proof targets of
// BUILD.bazel prove, generated from them) and UNPROVED (unproved.txt:
// `NAME | reason`). A served opcode in neither fails: a decoder that gains an
// opcode, or a row, fails here until someone writes its shape or its reason.
// An opcode in both, in either and not served, or with no reason, fails. The
// unproved list only shrinks: kMaxUnproved is its length, and a longer list
// needs that number raised in a commit that says why.
#include <linux/fuse.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/fuse_wire.h"
#include "dcfs/span_of.h"
#include "dcfs/testonly/files.h"
#include "gtest/gtest.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

// The most opcodes the decoder serves that the proofs leave out. Lower it as
// a shape is written; never raise it without a reason in the commit.
constexpr size_t kMaxUnproved = 0;
constexpr uint32_t kProbedOpcodes = 4096;
constexpr size_t kFewestReasonCharacters = 20;
constexpr size_t kOpRowWords = 4;  // KERNEL op VALUE NAME
constexpr size_t kOpValue = 2;
constexpr size_t kOpName = 3;

// The file the environment variable `variable` names, read.
std::string ReadNamed(std::string_view variable) {
  std::string path = RequiredVariable(variable);
  absl::StatusOr<std::string> text = ReadFileToString(path);
  EXPECT_TRUE(text.ok()) << path << ": " << text.status();
  return text.ok() ? *text : "";
}

// Whether the decoder reads the arguments of `opcode`: any answer but
// UnsupportedRequest, to a header alone and to a header and a NUL.
bool Serves(uint32_t opcode) {
  for (size_t extra : {size_t{0}, size_t{1}}) {
    std::vector<char> message(sizeof(fuse_in_header) + extra, '\0');
    fuse_in_header header = {};
    header.len = static_cast<uint32_t>(message.size());
    header.opcode = opcode;
    Store(std::span<char>(message), header);
    auto decoded = DecodeDeviceMessage(
        message, opcode == FUSE_INIT ? SessionState::kAwaitingInit
                                     : SessionState::kInitialized);
    if (!decoded.ok() ||
        !std::holds_alternative<UnsupportedRequest>(decoded->body)) {
      return true;
    }
  }
  return false;
}

// The `op` rows of the table: `KERNEL op VALUE NAME | ...`.
absl::btree_map<uint32_t, std::string> OpNames(std::string_view table) {
  absl::btree_map<uint32_t, std::string> names;
  for (std::string_view line : absl::StrSplit(table, '\n')) {
    std::vector<std::string_view> words =
        absl::StrSplit(line, ' ', absl::SkipEmpty());
    uint32_t value = 0;
    if (words.size() >= kOpRowWords && words[1] == "op" &&
        absl::SimpleAtoi(words[kOpValue], &value)) {
      names[value] = std::string(words[kOpName]);
    }
  }
  return names;
}

absl::btree_set<std::string> Lines(std::string_view text) {
  absl::btree_set<std::string> lines;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    line = absl::StripAsciiWhitespace(line);
    if (!line.empty()) lines.insert(std::string(line));
  }
  return lines;
}

// `NAME | reason` of each line of unproved.txt that is no comment.
absl::btree_map<std::string, std::string> Unproved(std::string_view text) {
  absl::btree_map<std::string, std::string> unproved;
  for (const std::string &line : Lines(text)) {
    if (line.front() == '#') continue;
    std::vector<std::string_view> parts = absl::StrSplit(line, " | ");
    EXPECT_EQ(parts.size(), 2u) << "not `NAME | reason`: " << line;
    if (parts.size() == 2) {
      unproved[std::string(parts[0])] = std::string(parts[1]);
    }
  }
  return unproved;
}

// The names of the opcodes the decoder serves, as the table names them.
absl::btree_set<std::string> Served(std::string_view table) {
  absl::btree_map<uint32_t, std::string> names = OpNames(table);
  absl::btree_set<std::string> served;
  for (uint32_t opcode = 0; opcode <= kProbedOpcodes; ++opcode) {
    if (!Serves(opcode)) continue;
    auto name = names.find(opcode);
    served.insert(name != names.end() ? name->second
                                      : absl::StrCat("OP", opcode));
  }
  return served;
}

TEST(ShapesTest, EveryServedOpcodeIsProvedOrListedAndNothingElse) {
  absl::btree_set<std::string> served = Served(ReadNamed("TABLE"));
  absl::btree_set<std::string> proved = Lines(ReadNamed("PROVED"));
  absl::btree_map<std::string, std::string> unproved =
      Unproved(ReadNamed("UNPROVED"));
  for (const std::string &name : served) {
    EXPECT_TRUE(proved.contains(name) || unproved.contains(name))
        << name << " is served and has no proof and no line in unproved.txt";
    EXPECT_FALSE(proved.contains(name) && unproved.contains(name))
        << name << " is proved: delete its line of unproved.txt";
  }
  for (const std::string &name : proved) {
    EXPECT_TRUE(served.contains(name)) << name << " is proved but not served";
  }
  for (const auto &[name, reason] : unproved) {
    EXPECT_TRUE(served.contains(name))
        << name << " is in unproved.txt, not served";
    EXPECT_GE(reason.size(), kFewestReasonCharacters)
        << name << ": a reason of " << kFewestReasonCharacters
        << " characters or more";
  }
  EXPECT_LE(unproved.size(), kMaxUnproved)
      << "unproved.txt has more opcodes than kMaxUnproved";
}

}  // namespace
}  // namespace dcfs
