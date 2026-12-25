// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/choices.h"

#include <algorithm>
#include <cstddef>
#include <string>

#include "absl/base/nullability.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "gtest/gtest.h"

namespace dcfs {

size_t Choices::Below(size_t count) {
  if (asked_ == choices_.size()) choices_.push_back({.count = count});
  const Choice &choice = choices_[asked_++];
  // Else the run depends on something but its answers.
  EXPECT_EQ(choice.count, count) << "after the answers " << ToString();
  return std::min(choice.answer, count - 1);
}

bool Choices::Next() {
  // Else, as in Below; and the answers it did not ask for would be lost.
  EXPECT_EQ(asked_, choices_.size()) << "after the answers " << ToString();
  asked_ = 0;
  while (!choices_.empty() &&
         choices_.back().answer + 1 == choices_.back().count) {
    choices_.pop_back();
  }
  if (choices_.empty()) return false;
  ++choices_.back().answer;
  return true;
}

std::string Choices::ToString() const {
  return absl::StrJoin(choices_, " ",
                       [](std::string *absl_nonnull out, const Choice &choice) {
                         absl::StrAppend(out, choice.answer);
                       });
}

}  // namespace dcfs
