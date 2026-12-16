// What friend_of_testonly_bad.cc and _good.cc befriend: classes declared
// under a testonly/ directory, as dcfs/testonly/ and test/qemu/ declare
// theirs.
#ifndef TOOLS_STYLE_MATCHERS_TESTONLY_FRIEND_TARGET_H_
#define TOOLS_STYLE_MATCHERS_TESTONLY_FRIEND_TARGET_H_

namespace dcfs {

class TestPeer {
 public:
  void Check(int value);
};

struct State;  // a testonly declaration of a name production also uses

struct TestHelper {};

template <typename T>
class TestRecorder {};

}  // namespace dcfs

#endif  // TOOLS_STYLE_MATCHERS_TESTONLY_FRIEND_TARGET_H_
