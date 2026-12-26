// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/sql_entry_tests.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/container/flat_hash_map.h"
#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "dcfs/testonly/sql_exhaustive.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/base/environment.h"

namespace dcfs {
namespace {

class EntryTest : public testing::Test {
 public:
  EntryTest(size_t index, SqlPart part) : index_(index), part_(part) {}

 private:
  void TestBody() override {
    const SqlEntry &entry = SqlEntries()[index_];
    SqlEntryReport report = SqlCheckEntry(entry, part_);
    LOG(INFO) << "SQLEXH " << entry.name << " part=" << part_.index << "/"
              << part_.count << " databases=" << report.databases
              << " mutants=" << report.mutants << "/" << report.mutants_total
              << " found=" << report.found;
    // Every problem, whole: the matcher below prints the first few only.
    for (const std::string &problem : report.problems) {
      LOG(INFO) << "SQLEXH problem: " << problem;
    }
    EXPECT_THAT(report.problems, testing::IsEmpty());
  }

  size_t index_;
  SqlPart part_;
};

// What a target registers when it runs no entry.
class NothingToRun : public testing::Test {
 public:
  explicit NothingToRun(std::string_view group) : group_(group) {}

 private:
  void TestBody() override {
    ADD_FAILURE() << "the group '" << group_
                  << "' is no group of SqlGroup with an entry in it";
  }

  std::string group_;
};

// The shards of the run (gtest's own: it runs the tests whose place in the
// registration, divided by this, leaves the shard's index), 1 when unsharded.
size_t ShardCount() {
  absl::StatusOr<absl::flat_hash_map<std::string, std::string>> environment =
      ReadEnvironment();
  CHECK_OK(environment);
  size_t count = 1;
  if (auto total = environment->find("GTEST_TOTAL_SHARDS");
      total != environment->end()) {
    CHECK(absl::SimpleAtoi(total->second, &count) && count > 0)
        << total->second;
  }
  return count;
}

}  // namespace

bool RegisterEntryTests(std::string_view name) {
  std::optional<SqlGroup> group = SqlGroupNamed(name);
  size_t registered = 0;
  size_t shards = ShardCount();
  for (size_t i = 0; group.has_value() && i < SqlEntries().size(); ++i) {
    if (SqlEntries()[i].group != *group) {
      continue;
    }
    ++registered;
    // As many tests for the entry as there are shards, so that each shard
    // runs one part of each entry and the parts run every mutant.
    for (size_t part = 0; part < shards; ++part) {
      std::string test = std::string(SqlEntries()[i].name);
      if (shards > 1) {
        absl::StrAppend(&test, "Part", part);
      }
      testing::RegisterTest(
          "SqlExhaustive", test.c_str(), nullptr, nullptr, __FILE__, __LINE__,
          [i, part, shards]() -> testing::Test *absl_nonnull {
            return new EntryTest(i, SqlPart{.index = part, .count = shards});
          });
    }
  }
  if (registered == 0) {
    testing::RegisterTest(
        "SqlExhaustive", "NothingToRun", nullptr, nullptr, __FILE__, __LINE__,
        [missing = std::string(name)]() -> testing::Test *absl_nonnull {
          return new NothingToRun(missing);
        });
  }
  return true;
}

}  // namespace dcfs
