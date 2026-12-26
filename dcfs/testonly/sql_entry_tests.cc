// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/sql_entry_tests.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/log/log.h"
#include "dcfs/testonly/sql_exhaustive.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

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
    for (const std::string &pair : report.never_together) {
      LOG(INFO) << "SQLEXH " << entry.name << " never vary together: " << pair;
    }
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

}  // namespace

bool RegisterEntryTests(std::string_view name, SqlPart part) {
  std::optional<SqlGroup> group = SqlGroupNamed(name);
  size_t registered = 0;
  for (size_t i = 0; group.has_value() && i < SqlEntries().size(); ++i) {
    if (SqlEntries()[i].group != *group) {
      continue;
    }
    ++registered;
    testing::RegisterTest("SqlExhaustive",
                          std::string(SqlEntries()[i].name).c_str(), nullptr,
                          nullptr, __FILE__, __LINE__,
                          [i, part]() -> testing::Test *absl_nonnull {
                            return new EntryTest(i, part);
                          });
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
