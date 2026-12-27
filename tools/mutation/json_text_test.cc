// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/json_text.h"

#include "gtest/gtest.h"

namespace dcfs {
namespace {

TEST(JsonStringTest, EscapesWhatAStringCannotHave) {
  EXPECT_EQ(JsonString("a\"\\\n\t"), R"("a\"\\\n\u0009")");
}

TEST(JsonObjectTest, HasItsMembersInOrder) {
  JsonObject object;
  object.AddFlag("yes", true);
  object.AddFlag("no", false);
  object.AddNumber("one", 1);
  EXPECT_EQ(object.ToString(), R"({"yes": true, "no": false, "one": 1})");
}

}  // namespace
}  // namespace dcfs
