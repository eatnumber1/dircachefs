// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the kernel sends over /dev/fuse, as shapes: the audit of the table of
// what each FUSE request carries that is derived from the kernel's source,
// by what the pinned kernels send. A shape key is a pure function of one raw
// message's bytes, and of the kernel's behaviour, not of the test's data: the
// opcode's name, then the structure its bytes show (grammar in ShapeKey's
// comment). The guest test (guest/kernel_facts_fuse_requests_test.cc) keeps
// the set of keys each kernel sent in guest/observed_shapes.txt, byte for
// byte; this library is pure, so its tests run on the host.
#ifndef TEST_QEMU_GUEST_OBSERVED_H_
#define TEST_QEMU_GUEST_OBSERVED_H_

#include <array>
#include <cstdint>
#include <ctime>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/statusor.h"

namespace dcfs {

// The kernels the repository pins (third_party/linux/BUILD.bazel), as the
// guest's uname gives them, in the order of the table's blocks.
inline constexpr std::array<std::string_view, 3> kPinnedReleases = {
    "6.12.122", "6.18.68", "7.3.9"};

// The lines that frame a block in the guest's output, for the regeneration:
// `BEGIN release verdict`, the keys, `END`.
inline constexpr std::string_view kBlockBegin = "OBSERVED-SHAPES-BEGIN";
inline constexpr std::string_view kBlockEnd = "OBSERVED-SHAPES-END";

// The command that regenerates the table: the three guest targets (which
// fail while the table is stale, hence the `;`), then the tool that reads
// their logs.
inline constexpr std::string_view kRegenerateCommand =
    "bazel test --config=remote --cache_test_results=no "
    "//test/qemu:kernel_facts_fuse_requests_test "
    "//test/qemu:kernel_facts_fuse_requests_test_6_12 "
    "//test/qemu:kernel_facts_fuse_requests_test_latest ; "
    "bazel run --config=remote //test/qemu:observed_shapes_regen";

// The shape key of one message read from /dev/fuse (header and body); the
// grammar is in the header of guest/observed_shapes.txt. What fits no
// structure is `unclassified`, never a guess.
std::string ShapeKey(std::string_view message);

using ShapeSet = absl::btree_set<std::string>;
// Release (uname) to the set of keys that kernel sent.
using ShapeTable = absl::btree_map<std::string, ShapeSet>;

// The table's text: `#` lines and blank lines are ignored; `kernel RELEASE`
// starts a block, whose lines are keys. Refuses a key or a block that is not
// in sorted order, a duplicate, and a key before the first block.
absl::StatusOr<ShapeTable> ParseShapeTable(std::string_view text);

// The pinned releases that `table` has no block for, "" if none.
std::string MissingReleases(const ShapeTable &table);

// The releases of `table` that are not pinned (a kernel left behind), "" if
// none: the table's releases are exactly kPinnedReleases.
std::string UnpinnedReleases(const ShapeTable &table);

// The verdict a block's BEGIN line carries after the release: whether every
// other test of the run passed. A block of a run that failed is a smaller
// table than the kernel sends, which must never be written down.
inline constexpr std::string_view kVerdictPassed = "passed";
inline constexpr std::string_view kVerdictFailed = "failed";
inline constexpr std::string_view kVerdictPartial = "partial";

// The lowest INIT minor of a server that has sent no INIT reply.
inline constexpr uint32_t kNoInitReply = UINT32_MAX;

// The blocks `log` holds between kBlockBegin and kBlockEnd lines (a console
// may prefix each line). Refuses a block whose verdict is not `passed`, one
// with no END, and two blocks of one release that differ (a log of several
// runs may repeat a block, byte for byte).
absl::StatusOr<ShapeTable> ExtractBlocks(std::string_view log);

// The verdict of a run, for its block's BEGIN line: `failed` if a test
// failed or the INIT replies were not valid for the keys, else `partial` if
// not every test of the binary ran (a filter, a disabled or skipped test:
// the block may be smaller than what the kernel sends), else `passed`.
std::string_view Verdict(bool a_test_failed, int tests_run, int tests_total,
                         std::string_view init_problem);

// The new table's text from the logs of the guest runs and the old table's
// text (whose `#` header it keeps): what the regenerator writes. Refuses a
// log that has no block or a block of a run that did not pass (ExtractBlocks),
// a block of a kernel that is not pinned, and a pinned kernel with no block.
// The refusals are a convenience: what guards the table is the guest check,
// which compares each pinned kernel's live requests with its block exactly in
// every gate run, so a table made from a stale, filtered or failed log fails
// the gate.
absl::StatusOr<std::string> RegeneratedTable(
    const std::vector<std::string> &logs, std::string_view old_table);

// The first protocol minor from which the kernel sends the structs of the
// header the keys' `fixed=` come from: below 12 CREATE sends fuse_open_in
// and MKNOD 8 bytes (fs/fuse/dev.c:fuse_adjust_compat), below 9 WRITE sends
// FUSE_COMPAT_WRITE_IN_SIZE (fs/fuse/file.c:fuse_write_args_fill), Linux
// v7.3-rc7.
inline constexpr uint32_t kFirstFullStructsMinor = 12;

// What is wrong with the INIT reply the server sent, if anything, for the
// keys to mean what they say: a minor below kFirstFullStructsMinor, or a
// grant of FUSE_SETXATTR_EXT, FUSE_SECURITY_CTX or FUSE_CREATE_SUPP_GROUP
// (a request extension: the NUL count then depends on data, and SETXATTR's
// struct is 16 bytes), or no reply at all (kNoInitReply: nothing was
// recorded, so nothing is known). "" if the keys are valid.
std::string InitReplyProblem(uint32_t minor, uint64_t granted_flags);

// The block of `release` as the table and the guest's output print it.
std::string RenderBlock(std::string_view release, const ShapeSet &keys);

// The table's text: `header` (the table's `#` lines) then each block.
std::string RenderTable(std::string_view header, const ShapeTable &table);

// What differs between what `release` sent and the table's block for it, one
// line each with `-` for a key of the table the kernel did not send and `+`
// for one it sent that the table lacks, then the line that says how to fix it;
// "" if they are equal.
std::string CompareToTable(std::string_view release, const ShapeSet &observed,
                           const ShapeTable &table);

// The keys that the pinned kernels do not all send, one line each, with the
// releases that sent it: a protocol change between versions, or a scenario
// that sent something on one only.
std::string KernelDifferences(const ShapeTable &table);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_OBSERVED_H_
