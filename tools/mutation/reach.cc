// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/reach.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/ret_check.h"
#include "bedrock/status.h"
#include "simdjson.h"
#include "tools/mutation/json_text.h"

namespace dcfs {
namespace {

constexpr std::string_view kTwin = "_uml";

// What one test saw of one line.
struct SeenLine {
  bool branches = false;
  bool saw_true = false;
  bool saw_false = false;
  bool ran = false;
};
using SeenLines = absl::btree_map<std::pair<std::string, int>, SeenLine>;

bool IsOurs(std::string_view file) {
  constexpr std::array<std::string_view, 3> kDirectories = {"bedrock/", "dcfs/",
                                                            "fusewire/"};
  return absl::c_any_of(kDirectories, [&](std::string_view directory) {
    return absl::StartsWith(file, directory);
  });
}

// `-` is a branch whose line did not run.
bool IsTaken(std::string_view count) {
  int64_t times = 0;
  return absl::SimpleAtoi(count, &times) && times > 0;
}

// Reads the `DA:line,count` and `BRDA:line,block,branch,count` records of an
// lcov file. The even branch of a condition is its true side.
class LcovReader {
 public:
  explicit LcovReader(
      absl::FunctionRef<std::optional<int>(std::string_view)> line_count)
      : line_count_(line_count) {}

  // The error is a record that is not of this tree.
  absl::Status Read(std::string_view text) {
    for (std::string_view line : absl::StrSplit(text, '\n')) {
      if (absl::ConsumePrefix(&line, "SF:")) {
        RETURN_IF_ERROR(BeginFile(line));
      } else if (!file_.empty() && absl::ConsumePrefix(&line, "DA:")) {
        RETURN_IF_ERROR(ReadLine(absl::StrSplit(line, ',')));
      } else if (!file_.empty() && absl::ConsumePrefix(&line, "BRDA:")) {
        RETURN_IF_ERROR(ReadBranch(absl::StrSplit(line, ',')));
      }
    }
    return absl::OkStatus();
  }

  const SeenLines &seen() const { return seen_; }

 private:
  absl::Status BeginFile(std::string_view file) {
    file_ = IsOurs(file) ? file : "";
    if (file_.empty()) return absl::OkStatus();
    std::optional<int> count = line_count_(file);
    if (!count.has_value()) {
      return NotFoundErrorBuilder() << file << " is not in the tree";
    }
    count_ = *count;
    return absl::OkStatus();
  }

  absl::StatusOr<SeenLine *> LineNamed(std::string_view text) {
    int line = 0;
    if (!absl::SimpleAtoi(text, &line) || line > count_) {
      return OutOfRangeErrorBuilder()
             << file_ << ":" << text << " is past the end of the file";
    }
    return &seen_[std::pair(file_, line)];
  }

  absl::Status ReadLine(const std::vector<std::string_view> &fields) {
    RET_CHECK_GE(fields.size(), size_t{2});
    ASSIGN_OR_RETURN(SeenLine * line, LineNamed(fields[0]));
    line->ran = line->ran || IsTaken(fields[1]);
    return absl::OkStatus();
  }

  absl::Status ReadBranch(const std::vector<std::string_view> &fields) {
    int branch = 0;
    constexpr size_t kFields = 4;
    constexpr size_t kCount = 3;
    RET_CHECK_EQ(fields.size(), kFields);
    RET_CHECK(absl::SimpleAtoi(fields[2], &branch)) << fields[2];
    ASSIGN_OR_RETURN(SeenLine * line, LineNamed(fields[0]));
    line->branches = true;
    bool &side = branch % 2 == 0 ? line->saw_true : line->saw_false;
    side = side || IsTaken(fields[kCount]);
    return absl::OkStatus();
  }

  absl::FunctionRef<std::optional<int>(std::string_view)> line_count_;
  std::string file_;
  int count_ = 0;
  SeenLines seen_;
};

// Adds the test to a side of a condition if it `saw` that side.
void AddTo(std::optional<std::vector<size_t>> &side, bool saw, size_t index) {
  std::vector<size_t> tests = std::move(side).value_or(std::vector<size_t>());
  if (saw) tests.push_back(index);
  side = std::move(tests);
}

void AddTest(size_t index, const SeenLines &seen, ReachTable &table) {
  for (const auto &[where, line] : seen) {
    ReachedLine &reached =
        table.lines[absl::StrCat(where.first, ":", where.second)];
    if (line.branches) {
      AddTo(reached.true_side, line.saw_true, index);
      AddTo(reached.false_side, line.saw_false, index);
    }
    if (line.ran) reached.ran.push_back(index);
  }
}

std::string IndicesJson(const std::vector<size_t> &indices) {
  return absl::StrCat("[", absl::StrJoin(indices, ", "), "]");
}

std::optional<std::vector<size_t>> IndicesFrom(simdjson::dom::element line,
                                               std::string_view name,
                                               size_t tests) {
  simdjson::dom::array listed;
  if (line.at_key(name).get(listed) != simdjson::SUCCESS) return std::nullopt;
  std::vector<size_t> indices;
  for (simdjson::dom::element each : listed) {
    uint64_t index = 0;
    if (each.get(index) == simdjson::SUCCESS && index < tests) {
      indices.push_back(index);
    }
  }
  return indices;
}

}  // namespace

std::string ReachJson(const ReachTable &table) {
  JsonObject lines;
  for (const auto &[where, line] : table.lines) {
    JsonObject out;
    if (line.true_side.has_value()) {
      out.AddJson("true", IndicesJson(*line.true_side));
    }
    if (line.false_side.has_value()) {
      out.AddJson("false", IndicesJson(*line.false_side));
    }
    out.AddJson("ran", IndicesJson(line.ran));
    lines.AddJson(where, out.ToString());
  }
  JsonObject out;
  out.AddJson("tests", JsonStringArray(table.tests));
  out.AddJson("unknown", JsonStringArray(table.unknown));
  out.AddJson("lines", lines.ToString());
  return absl::StrCat(out.ToString(), "\n");
}

absl::StatusOr<ReachTable> ParseReach(std::string_view json) {
  simdjson::dom::parser parser;
  simdjson::dom::element root;
  simdjson::dom::array tests;
  simdjson::dom::array unknown;
  simdjson::dom::object lines;
  if (parser.parse(json.data(), json.size()).get(root) != simdjson::SUCCESS ||
      root.at_key("tests").get(tests) != simdjson::SUCCESS ||
      root.at_key("unknown").get(unknown) != simdjson::SUCCESS ||
      root.at_key("lines").get(lines) != simdjson::SUCCESS) {
    return InvalidArgumentErrorBuilder() << "not a table of `reach`";
  }
  ReachTable table;
  for (auto [from, to] :
       {std::pair(tests, &table.tests), std::pair(unknown, &table.unknown)}) {
    for (simdjson::dom::element test : from) {
      std::string_view label;
      RET_CHECK(test.get(label) == simdjson::SUCCESS) << "a test is no string";
      to->emplace_back(label);
    }
  }
  for (auto [where, line] : lines) {
    size_t count = table.tests.size();
    table.lines[std::string(where)] = {
        .true_side = IndicesFrom(line, "true", count),
        .false_side = IndicesFrom(line, "false", count),
        .ran = IndicesFrom(line, "ran", count).value_or(std::vector<size_t>())};
  }
  return table;
}

absl::btree_map<std::string, std::string> TestsOfRun(
    std::string_view build_events) {
  absl::btree_map<std::string, std::string> tests;
  simdjson::dom::parser parser;
  for (std::string_view line : absl::StrSplit(build_events, '\n')) {
    simdjson::dom::element event;
    std::string_view label;
    if (parser.parse(line.data(), line.size()).get(event) !=
            simdjson::SUCCESS ||
        event.at_pointer("/id/testSummary/label").get(label) !=
            simdjson::SUCCESS) {
      continue;
    }
    std::string_view status;
    bool known = event.at_pointer("/testSummary/overallStatus").get(status) ==
                 simdjson::SUCCESS;
    tests[std::string(label)] = known ? std::string(status) : "";
  }
  return tests;
}

namespace {

// What each test saw of the tree, of those that passed and ran lines of it.
absl::btree_map<std::string, SeenLines> SeenByTests(
    const absl::btree_map<std::string, std::string> &tests,
    const CoverageFiles &files, std::vector<std::string> &notes) {
  absl::btree_map<std::string, SeenLines> by_test;
  for (const auto &[label, status] : tests) {
    if (status != "PASSED" && status != "FLAKY") continue;
    std::optional<std::string> text = files.lcov(label);
    if (!text.has_value()) continue;
    LcovReader reader(files.line_count);
    if (absl::Status read = reader.Read(*text); !read.ok()) {
      notes.push_back(absl::StrCat(label,
                                   ": coverage.dat is not of this tree (",
                                   read.ToString(), "): unknown"));
      continue;
    }
    // One in which no line of ours ran is that of a guest that was cut off.
    if (absl::c_any_of(reader.seen(),
                       [](const auto &line) { return line.second.ran; })) {
      by_test[label] = reader.seen();
    }
  }
  return by_test;
}

}  // namespace

ReachTable MakeReachTable(
    const absl::btree_map<std::string, std::string> &tests,
    const CoverageFiles &files, std::vector<std::string> &notes) {
  absl::btree_map<std::string, SeenLines> by_test =
      SeenByTests(tests, files, notes);
  ReachTable table;
  for (const auto &[label, status] : tests) {
    auto own = by_test.find(label);
    if (own == by_test.end() && absl::EndsWith(label, kTwin)) {
      own = by_test.find(absl::StripSuffix(label, kTwin));
    }
    if (own == by_test.end()) {
      table.unknown.push_back(label);
    } else {
      AddTest(table.tests.size(), own->second, table);
      table.tests.push_back(label);
    }
  }
  return table;
}

}  // namespace dcfs
