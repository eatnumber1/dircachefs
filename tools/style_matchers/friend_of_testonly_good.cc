// Known-good input of friend_of_testonly.query: friends of production
// classes, including a name a testonly header also declares (`State`), which
// here is the class's own.
#include "tools/style_matchers/testonly/friend_target.h"

namespace dcfs {

class Helper;

class Owner {
  struct State {};
  friend struct State;
  friend class Helper;
  friend bool operator==(const Owner &, const Owner &) = default;
};

class Helper {};

}  // namespace dcfs
