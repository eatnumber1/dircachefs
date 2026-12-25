// Known-good input of .clang-tidy: no check of the configuration finds
// anything here. The file is wrapped in a header guard that
// tools/approved_macros.txt does not list: guards are exempt in general.
#ifndef DCFS_TIDY_GOOD_GUARD_H_
#define DCFS_TIDY_GOOD_GUARD_H_

#include <charconv>
#include <memory>
#include <string_view>
#include <system_error>
#include <type_traits>

namespace {

[[maybe_unused]] int ReturnsEarly(int x) {
  if (x > 0) {
    return 1;
  }
  return 2;
}

[[maybe_unused]] int Straight(int x) {
  if (x > 0) {
    x = 1;
  }
  x = 2;
  return x;
}

class Explicit {
 public:
  explicit Explicit(int value) : value_(value) {}
  [[nodiscard]] int Value() const { return value_; }

 private:
  int value_;
};

[[maybe_unused]] int UsesExplicit() { return Explicit(1).Value(); }

}  // namespace

namespace {
namespace good_namespace {

class GoodClass {
 public:
  explicit GoodClass(int value) : value_(value) {}
  [[nodiscard]] int Value() const { return value_; }

 private:
  int value_;
};

struct GoodStruct {
  int plain_member = 0;
};

enum class GoodEnum { kFirst, kSecond };

constexpr int kGoodConstant = 1;

[[maybe_unused]] int GoodFunction(int good_parameter) {
  int good_local = good_parameter + kGoodConstant;
  GoodStruct good_struct;
  good_struct.plain_member = static_cast<int>(GoodEnum::kSecond);
  return good_local + GoodClass(good_struct.plain_member).Value();
}

constexpr int kGlobal = 1;
const int kGlobalConst = 2;

// Automatic constants are lower_case or kName (a plain const local is
// const_local_value's to report).
[[maybe_unused]] int Automatics() {
  constexpr int local_constexpr = 1;
  constexpr int kLocalConstexpr = 3;
  static const int kStaticLocal = 4;
  return local_constexpr + kLocalConstexpr + kStaticLocal;
}

// NOLINTNEXTLINE(modernize-use-using): a typedef exercises TypedefCase
typedef int GoodTypedef;
using GoodAlias = GoodTypedef;

union GoodUnion {
  int member;
};

template <typename ElementType>
struct GoodTemplate {
  ElementType member;
};

class ClassMembers {
 public:
  static constexpr int kClassConstant = 3;
  [[nodiscard]] int Value() const { return protected_ + pool_; }

 protected:
  int protected_ = 0;

 private:
  static int pool_;
};

int ClassMembers::pool_ = 0;

// Approved macros that macro-usage allows (a name that mirrors a
// Google-internal one, a helper that pastes) and the file's own header guard,
// which is exempt without a list entry.
#define CONCAT(left, right) ((left) + (right))
#define RET_CHECK_EQ(left, right) ((left) == (right))

template <typename T>
concept GoodConcept = std::is_object_v<T>;

// A value parameter is named as a variable (size) or as a constant (kSize).
template <int size, int kLimit>
struct GoodValueParameters {
  int member = size + kLimit;
};

template <template <typename> class Wrapper>
struct GoodTemplateTemplateParameter {
  Wrapper<int> member;
};

[[maybe_unused]] int UsesAll() {
  return kGlobal + kGlobalConst + RET_CHECK_EQ(1, 1) + CONCAT(1, 1) +
         GoodTemplate<GoodAlias>{1}.member + GoodUnion{2}.member +
         ClassMembers::kClassConstant + ClassMembers().Value();
}

// The same code as tidy_bad.cc's magic numbers, with named constants (a const
// initializer is where a number is named); 0, 1 and 2 are written bare.
constexpr int kBlockSize = 4096;
constexpr double kScale = 0.75;
constexpr unsigned kFlagBits = 3;

[[maybe_unused]] int NamedLiteral(int x) { return x + kBlockSize + 0 + 1 + 2; }

[[maybe_unused]] double NamedFloat(double x) { return x * kScale; }

struct NamedWidth {
  unsigned flags : kFlagBits;
};

[[maybe_unused]] bool FromCharsDecided(std::string_view text, int &value) {
  std::from_chars_result parsed = std::from_chars(
      std::to_address(text.begin()), std::to_address(text.end()), value);
  return parsed.ec == std::errc();
}

[[maybe_unused]] bool ConditionDecided(const std::error_condition &condition) {
  return static_cast<bool>(condition);
}

}  // namespace good_namespace
}  // namespace

#endif  // DCFS_TIDY_GOOD_GUARD_H_
