// Known-bad input of .clang-tidy: each marked line is a finding of the check
// it names. (The matchers' fixtures are *_bad.cc; this one is for the tool
// that is not a matcher.)

#include <charconv>
#include <filesystem>
#include <system_error>
#include <type_traits>

int ElseAfterReturn(int x) {
  if (x > 0) {
    return 1;
  } else {  // HIT readability-else-after-return
    return 2;
  }
}

int ElseAfterBreak(int x) {
  int total = 0;
  for (int i = 0; i < x; ++i) {
    if (i == 3) {
      break;
    } else {  // HIT readability-else-after-return
      total += i;
    }
  }
  return total;
}

int ElseAfterContinue(int x) {
  int total = 0;
  for (int i = 0; i < x; ++i) {
    if (i == 3) {
      continue;
    } else {  // HIT readability-else-after-return
      total += i;
    }
  }
  return total;
}

int MisleadingIndentation(int x) {
  if (x > 0)
    x = 1;
    x = 2;  // HIT readability-misleading-indentation
  return x;
}

int Complicated(int a, int b, int c) {  // HIT readability-function-cognitive-complexity
  int total = 0;
  for (int i = 0; i < a; ++i) {
    if (i % 2 == 0) {
      for (int j = 0; j < b; ++j) {
        if (j > c) {
          total += j;
        } else if (j == c) {
          total -= 1;
        } else {
          while (total > 100) {
            total /= 2;
          }
        }
      }
    }
  }
  return total;
}

struct Converting {
  Converting(int value);  // HIT google-explicit-constructor
  int value;
};

// docs/style.md 1.2 (Google's naming): types and enumerators and constants
// are CamelCase and kName, variables and parameters lower_case, data members
// of a class name_, namespaces lower_case.
class bad_class {};  // HIT readability-identifier-naming

struct bad_struct {};  // HIT readability-identifier-naming

enum class BadEnum {
  bad_enumerator,  // HIT readability-identifier-naming
};

enum class bad_enum { kOnly };  // HIT readability-identifier-naming

[[maybe_unused]] constexpr int BadConstant = 1;  // HIT readability-identifier-naming

namespace BadNamespace {}  // HIT readability-identifier-naming

class BadMember {
 public:
  [[nodiscard]] int Value() const { return value; }

 private:
  int value = 0;  // HIT readability-identifier-naming
};

int BadVariable(int BadParameter) {  // HIT readability-identifier-naming
  int BadLocal = BadParameter;  // HIT readability-identifier-naming
  return BadLocal;
}

typedef int bad_typedef;  // HIT readability-identifier-naming

using bad_alias = int;  // HIT readability-identifier-naming

union bad_union {  // HIT readability-identifier-naming
  int member;
};

template <typename t>  // HIT readability-identifier-naming
struct TemplateParameter {
  t member;
};

enum Unscoped { kUnscopedOne, kUnscopedTwo };  // HIT cppcoreguidelines-use-enum-class

template <typename T>
concept bad_concept = std::is_object_v<T>;  // HIT readability-identifier-naming

template <int BadValue>  // HIT readability-identifier-naming
struct ValueParameter {
  int member = BadValue;
};

template <template <typename> class bad_template>  // HIT readability-identifier-naming
struct TemplateTemplateParameter {
  bad_template<int> member;
};

class ProtectedMember {
 public:
  [[nodiscard]] int Value() const { return prot; }

 protected:
  int prot = 0;  // HIT readability-identifier-naming
};

[[maybe_unused]] const int bad_global = 1;  // HIT readability-identifier-naming

[[maybe_unused]] static const int bad_static = 2;  // HIT readability-identifier-naming

class ClassMembers {
 public:
  static constexpr int bad_class_constant = 3;  // HIT readability-identifier-naming
  static int pool;  // HIT readability-identifier-naming
};

int BadLocalConstant() {
  const int BadLocal = 4;  // HIT readability-identifier-naming
  return BadLocal;
}

#define bad_macro 5  // HIT readability-identifier-naming

#define BAD_TRAILING_ 6  // HIT readability-identifier-naming

struct PublicMember {
  int BadPublic;  // HIT readability-identifier-naming
};

// No new macros (docs/style.md 1.2): one that is not granted is reported, and
// so is a granted kind of macro that lacks the DCFS_ prefix.
#define DCFS_UNGRANTED 7  // HIT cppcoreguidelines-macro-usage
#define BAD_MACRO 1  // HIT readability-identifier-naming

// A macro on the approved list is not allowed by macro-usage because of it:
// a constant is reported unless it has its own allowance.
#define DCFS_BACKSTOP 8  // HIT cppcoreguidelines-macro-usage

// Magic numbers (docs/style.md 1.1, every number cites its source): only 0, 1
// and 2 may be written bare. A power of two, a float and a bit-field width
// are reported too.
int BareLiteral(int x) {
  return x + 4096;  // HIT cppcoreguidelines-avoid-magic-numbers
}

double BareFloat(double x) {
  return x * 0.75;  // HIT cppcoreguidelines-avoid-magic-numbers
}

struct BareWidth {
  unsigned flags : 3;  // HIT cppcoreguidelines-avoid-magic-numbers
};

// A failure that can happen is handled (docs/rules/style/failure-handled.md):
// the configuration of bugprone-unused-return-value and of
// bugprone-unused-local-non-trivial-variable, held here so that a clang that
// reads the options otherwise turns this file red. The Status is the fake of a
// fixture, which does not include abseil; its destructor is user-provided, as
// the real one's is, because the unused-local check skips a trivial type.
namespace absl {
class Status {
 public:
  ~Status() {}
  [[nodiscard]] bool ok() const { return true; }
};
}  // namespace absl

absl::Status Fetch();

void CastToVoid() {
  (void)Fetch();  // HIT bugprone-unused-return-value
}

void StatusNeverUsed() {
  absl::Status unused = Fetch();  // HIT bugprone-unused-local-non-trivial-variable
}

void FromCharsDropped(const char *begin, const char *end, int &value) {
  std::from_chars(begin, end, value);  // HIT bugprone-unused-return-value
}

// The two options replace clang-tidy's lists, so one entry of each default
// that is kept beside ours is held here too.
std::error_condition Condition();

void ConditionDropped() {
  Condition();  // HIT bugprone-unused-return-value
}

void PathNeverUsed() {
  std::filesystem::path unused;  // HIT bugprone-unused-local-non-trivial-variable
}
