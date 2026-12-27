// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/tla_module.h"

#include <string>
#include <string_view>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::UnorderedElementsAre;

TEST(TlaModuleTest, CommentsAndStringsAreMasked) {
  EXPECT_EQ(MaskTla("a (* x < y (* n *) z *) b \\* c < d\n\"s<t\" e\n"),
            "a                       b         \n\"___\" e\n");
  EXPECT_EQ(MaskTla("a (* b\nc"), "a     \n ");
  // A string does not go past its line, and an escaped quote does not end it.
  EXPECT_EQ(MaskTla("\"a\\\"b\" < \"c\n<"), "\"____\" < \"_\n<");
  EXPECT_EQ(MaskTla("a \"b"), "a \"_");
}

TEST(TlaModuleTest, DefinitionsHaveTheirNamesAndBodies) {
  TlaModule module(
      "EXTENDS Naturals\nVARIABLE x\nA == 1\nB(p, q) == (p)\nLOCAL C == 2\n"
      "F[i \\in S] == i\nNotOne\n  D == 3\n");
  std::vector<std::string_view> names;
  std::vector<std::string_view> bodies;
  for (const TlaDefinition &definition : module.definitions()) {
    names.push_back(definition.name);
    bodies.push_back(module.tokens()[definition.body].text);
  }
  EXPECT_THAT(names, ElementsAre("A", "B", "C", "F"));
  EXPECT_THAT(bodies, ElementsAre("1", "(", "2", "i"));
  EXPECT_EQ(module.LineOf(module.tokens().back().start), 8);
}

TEST(TlaModuleTest, WhatIsCutOffIsNoDefinition) {
  TlaModule module("Alone\nLOCAL\nOpen(p == 1\n_u == 2\nEmpty ==\nLast == 3\n");
  std::vector<std::string_view> names;
  for (const TlaDefinition &definition : module.definitions()) {
    names.push_back(definition.name);
  }
  EXPECT_THAT(names, ElementsAre("_u", "Empty", "Last"));
  EXPECT_THAT(EffectfulDefinitions(module, {}), IsEmpty());
}

TEST(TlaModuleTest, AnEffectIsFoundThroughOtherDefinitions) {
  TlaModule module(
      "Set == x' = 1\nKeep == UNCHANGED y\nVia == Twice\nTwice == Set\n"
      "Guard == x = 1\nFromOther == Far\n");
  EXPECT_THAT(EffectfulDefinitions(module, {}),
              UnorderedElementsAre("Set", "Keep", "Via", "Twice"));
  std::vector<std::string> extended = {"Far == z' = 2\n"};
  EXPECT_THAT(
      EffectfulDefinitions(module, extended),
      UnorderedElementsAre("Set", "Keep", "Via", "Twice", "FromOther", "Far"));
}

TEST(TlaModuleTest, TheExtendedModulesAreRead) {
  EXPECT_THAT(ExtendedModules("EXTENDS dcfs, Naturals\n\nCONSTANT A\n"),
              ElementsAre("dcfs", "Naturals"));
  EXPECT_THAT(ExtendedModules("EXTENDS a,\n  b\nCONSTANT A\n"),
              ElementsAre("a", "b"));
  EXPECT_THAT(ExtendedModules("\\* EXTENDS a\n\nA == 1\n"), IsEmpty());
}

TEST(TlaModuleTest, TheViewsOfAConfigurationAreRead) {
  EXPECT_THAT(ViewNames("SPECIFICATION Spec\nVIEW View\n\\* VIEW Not\n"
                        "INVARIANTS A\n"),
              ElementsAre("View"));
}

}  // namespace
}  // namespace dcfs
