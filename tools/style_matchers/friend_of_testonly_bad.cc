// Known-bad input of friend_of_testonly.query.
#include "tools/style_matchers/testonly/friend_target.h"

namespace dcfs {

class ProductionClass {
  friend class TestPeer;  // HIT
  friend ::dcfs::TestHelper;  // HIT
  friend void TestPeer::Check(int);  // HIT
  friend class TestRecorder<int>;  // HIT
};

}  // namespace dcfs
