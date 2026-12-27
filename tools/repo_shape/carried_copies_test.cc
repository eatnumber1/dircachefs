// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/carried_copies.h"

#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

TEST(TableRows, HasTheFieldsOfEachLineThatIsNoComment) {
  SourceTree tree({{"t.txt", "# PATH | WHY\n\na.c |  why \n  b.c\n"}});
  EXPECT_THAT(TableRows(tree, "t.txt"),
              ElementsAre(ElementsAre("a.c", "why"), ElementsAre("b.c")));
  EXPECT_THAT(TableRows(tree, "gone.txt"), IsEmpty());
}

TEST(UnmodifiedCopies, LeavesOutWhatIsOursOrChanged) {
  SourceTree tree({{"tools/carried_copies.txt",
                    "a.c | unmodified | u | p | 0\nb.c | modified | u | p | 0\n"
                    "c.c | ours | - | - | -\nd.c\n"}});
  EXPECT_THAT(UnmodifiedCopies(tree), ElementsAre("a.c"));
}

}  // namespace
}  // namespace dcfs
