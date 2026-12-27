// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// PROVED_TEST under gtest: the body runs on a fixed grid of the values where a
// mistake is likely. For every three of its values by name, each triple of
// kValues comes up.
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>

#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/functional/function_ref.h"
#include "absl/strings/str_cat.h"
#include "gtest/gtest.h"
#include "tools/parser_proof/proved_test.h"

namespace dcfs {
namespace {

constexpr uint64_t kAll = std::numeric_limits<uint64_t>::max();

// Ids of root, of users and of nobody, either half of a word, the bits of a
// high capability, and every other bit. How many they are is a prime (Any).
constexpr std::array<uint64_t, 13> kValues = {
    0,        1,    2,        3,          1000,     65534,       0x7fffffff,
    1U << 31, kAll, kAll - 1, 1ULL << 38, kAll / 3, kAll / 3 * 2};

struct Values {
  // Which run this is: three digits to the base of the number of values.
  std::array<size_t, 3> run = {};
  // How many values this run has asked for.
  size_t asked = 0;
  // The values of this run, by name.
  std::string drawn;
  // How often each SOMETIMES was true, in all runs.
  absl::btree_map<std::string, int> reached;
};

Values &TheValues() {
  static absl::NoDestructor<Values> values;
  return *values;
}

std::string_view Text(const void *absl_nonnull literal) {
  return static_cast<const char *>(literal);
}

template <typename T>
T Drawn(const void *absl_nonnull name, T value) {
  absl::StrAppend(&TheValues().drawn, " ", Text(name), "=", value);
  return value;
}

// The value asked for as the i-th is that at a + b*i + c*i*i, for a run (a, b,
// c): of three different i each triple of values comes from one run, as the
// number of values is a prime and above every i.
uint64_t Any(uint64_t most) {
  Values &values = TheValues();
  size_t i = values.asked++;
  if (i >= kValues.size()) ADD_FAILURE() << "more values than the grid is for";
  auto [a, b, c] = values.run;
  uint64_t value = kValues.at((a + (b * i) + (c * i * i)) % kValues.size());
  return most == kAll ? value : value % (most + 1);
}

}  // namespace

bool Either(const void *absl_nonnull name) { return Drawn(name, Any(1) != 0); }
uint32_t Any32(const void *absl_nonnull name) {
  return Any32UpTo(name, std::numeric_limits<uint32_t>::max());
}
uint32_t Any32UpTo(const void *absl_nonnull name, uint32_t most) {
  return Drawn(name, static_cast<uint32_t>(Any(most)));
}
uint64_t Any64(const void *absl_nonnull name) { return Drawn(name, Any(kAll)); }

void Sometimes(bool condition, const void *absl_nonnull what) {
  TheValues().reached[Text(what)] += condition ? 1 : 0;
}

void RunOnManyValues(absl::FunctionRef<void()> body) {
  constexpr size_t kBase = kValues.size();
  TheValues() = Values();
  for (size_t run = 0; run < kBase * kBase * kBase; ++run) {
    TheValues().run = {run % kBase, run / kBase % kBase, run / kBase / kBase};
    TheValues().asked = 0;
    TheValues().drawn.clear();
    body();
    if (testing::Test::HasFailure()) {
      ADD_FAILURE() << "with" << TheValues().drawn;
      return;
    }
  }
  for (const auto &[what, times] : TheValues().reached) {
    EXPECT_GT(times, 0) << "never: " << what;
  }
}

}  // namespace dcfs
