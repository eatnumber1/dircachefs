// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/function_bodies.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

// The bodies of `code`, each as its name and its text.
std::vector<std::string> BodiesIn(std::string_view code) {
  std::vector<std::string> bodies;
  for (const FunctionBody &body : FunctionBodies(code)) {
    bodies.push_back(absl::StrCat(
        body.name, " ", code.substr(body.begin, body.end + 1 - body.begin)));
  }
  return bodies;
}

TEST(FunctionBodies, HaveTheNamesOfTheirFunctions) {
  EXPECT_THAT(BodiesIn("namespace a {\nint F(int x) { if (x) { g(); } }\n"
                       "int G();\nextern C {\nint H() {}\n}\n"
                       "absl::StatusOr<struct stat> Foo::Bar() const {}\n}\n"),
              ElementsAre("F { if (x) { g(); } }", "H {}", "Foo::Bar {}"));
}

TEST(FunctionBodies, HaveTheClassesAroundThem) {
  EXPECT_THAT(BodiesIn("class Baz final : public Q {\n void Qux() { x(); }\n"
                       " struct In {\n  ~In() {}\n };\n};\n"
                       "enum E { kA };\nvoid F() {}\n"),
              ElementsAre("Baz::Qux { x(); }", "Baz::In::~In {}", "F {}"));
}

TEST(FunctionBodies, OfAConstructorAreEachOfItsBraces) {
  EXPECT_THAT(BodiesIn("Foo::Foo(int x) : a_{x}, b_{x} { f(); }\n"
                       "Foo::Foo(int y) : c_(y) {}\n"),
              ElementsAre("Foo::Foo {x}", "Foo::Foo {x}", "Foo::Foo { f(); }",
                          "Foo::Foo {}"));
}

TEST(FunctionBodies, PassOverWhatIsNoFunction) {
  EXPECT_THAT(BodiesIn("#if VERSION(3, 12)\nnamespace a {\n}\n"), IsEmpty());
  EXPECT_THAT(BodiesIn("int x[] = {1, 2};\n}\nint F() {\n"), IsEmpty());
  EXPECT_THAT(
      BodiesIn("template <class T>\n  requires (A<T>)\nvoid F(T t) {}\n"),
      ElementsAre("F {}"));
}

}  // namespace
}  // namespace dcfs
