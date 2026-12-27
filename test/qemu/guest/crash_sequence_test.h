// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_CRASH_SEQUENCE_TEST_H_
#define TEST_QEMU_GUEST_CRASH_SEQUENCE_TEST_H_

// What the tests of short sequences of changes with a power cut after them
// share (the bounded black-box crash tests of Mohan et al., OSDI 2018).

#include <array>
#include <string_view>

#include "absl/status/status.h"
#include "test/qemu/guest/faulty_disks_test.h"

namespace dcfs {

// One change to the small tree of CrashSequenceTest, in its directory /t.
enum class Operation {
  kCreate,       // n
  kMkdir,        // m
  kUnlink,       // a
  kRename,       // a to r
  kReplace,      // a to b, which exists
  kLink,         // a as l
  kMoveIntoDir,  // a to e/a
  kChmod,        // a
  kAppend,       // to a, which it creates if there is none
};

inline constexpr std::array kOperations = {
    Operation::kCreate,      Operation::kMkdir,   Operation::kUnlink,
    Operation::kRename,      Operation::kReplace, Operation::kLink,
    Operation::kMoveIntoDir, Operation::kChmod,   Operation::kAppend};

std::string_view NameOf(Operation operation);

class CrashSequenceTest : public FaultyDisksTest {
 protected:
  explicit CrashSequenceTest(std::string_view fstype)
      : FaultyDisksTest(fstype) {}
  // In the .cc file, which has the class's vtable then.
  void SetUp() override;

  // Both filesystems are healthy and hold the tree and no cache, durably: /t
  // with the files a and b, and the directories e, with the file x, and z. dcfs
  // starts over it and lists it.
  void Begin();

  // Makes the change through dcfs.
  static absl::Status Apply(Operation operation);

  // The power cut: both disks keep what they have, and dcfs runs over that.
  void CutAndRestart();
};

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_CRASH_SEQUENCE_TEST_H_
