// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Self-check of crash_states' log-range-image and log-range-diff, which
// guest/sqlite_durability_test.cc uses to compare what log-apply and replay-log
// leave on a disk: over a synthetic dm-log-writes log and files for disks.
// Environment, from BUILD.bazel: BUSYBOX, CRASH_STATES.
#include <sys/wait.h>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/busybox_shell.h"
#include "test/qemu/test_environment_value.h"

namespace dcfs {
namespace {

using ::dcfs::TestEnvironmentValue;
using ::testing::Eq;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

constexpr size_t kSector = 512;
constexpr uint64_t kMagic = 0x6a736677736872ULL;
constexpr uint64_t kFlush = 1;
constexpr uint64_t kFua = 2;

// The widths of the log's fields, in bytes, and of a byte in bits.
constexpr int kBitsPerByte = 8;
constexpr uint64_t kByteMask = 0xff;
constexpr int kFieldBytes = 8;       // a little-endian 64-bit field
constexpr int kSectorSizeBytes = 4;  // the super's 32-bit sector size

// The sectors the tests' entries write, and how much.
constexpr uint64_t kTarget = 10;  // the sector most entries write
constexpr uint64_t kNext = kTarget + 1;
constexpr uint64_t kAfterNext = kTarget + 2;
constexpr uint64_t kPairSector = 20;  // a second place, for a second pair
constexpr uint64_t kPairNext = kPairSector + 1;
constexpr uint64_t kThirdSector = 30;  // a third, for two ordinary writes
constexpr uint64_t kThirdNext = kThirdSector + 1;
constexpr size_t kRun = 3;  // sectors of a write that others overlap

// The disks: 64 sectors, and 300 (two whole 64 KiB hash blocks and part of a
// third), where block 1 is sectors [128, 256).
constexpr size_t kDiskSectors = 64;
constexpr size_t kBigDiskSectors = 300;
constexpr size_t kBlockSectors = 128;
constexpr uint64_t kSectorOutsideEntries = 200;  // in block 1

// The byte of a little-endian word that holds its bit 63, the width of a
// word, and that bit within its byte.
constexpr size_t kTopByteOfWord = 7;
constexpr size_t kWordBytes = 8;
constexpr char kTopBit = static_cast<char>(0x80);

// The exit status of a replay-log that fails.
constexpr int kFailedStatus = 3;

// How many ordinary writes of one sector the list of overlapping pairs is
// longer than 64 for.
constexpr size_t kManyWrites = 20;

void AppendLe(std::string &out, uint64_t value, int bytes) {
  for (int i = 0; i < bytes; ++i) {
    out.push_back(static_cast<char>((value >> (kBitsPerByte * i)) & kByteMask));
  }
}

struct Write {
  uint64_t sector;
  uint64_t flags;
  char fill;
  size_t sectors;
};

// A write of `sectors` sectors at `sector`.
Write Put(uint64_t sector, uint64_t flags, char fill, size_t sectors) {
  return Write{
      .sector = sector, .flags = flags, .fill = fill, .sectors = sectors};
}

// A dm-log-writes log of 512-byte sectors holding `writes`: the super sector,
// then each entry's header sector and its data sectors (each filled with the
// write's `fill`).
std::string MakeLog(const std::vector<Write> &writes) {
  std::string log;
  AppendLe(log, kMagic, kFieldBytes);
  AppendLe(log, 1, kFieldBytes);
  AppendLe(log, writes.size(), kFieldBytes);
  AppendLe(log, kSector, kSectorSizeBytes);
  log.resize(kSector, '\0');
  for (const Write &write : writes) {
    std::string header;
    AppendLe(header, write.sector, kFieldBytes);
    AppendLe(header, write.sectors, kFieldBytes);
    AppendLe(header, write.flags, kFieldBytes);
    AppendLe(header, 0, kFieldBytes);
    header.resize(kSector, '\0');
    log += header;
    log.append(write.sectors * kSector, write.fill);
  }
  return log;
}

class CrashStatesTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        BusyboxShell shell,
        BusyboxShell::Create({"sh", "cp", "rm", "seq", "ln", "ls", "grep"}));
    shell_.emplace(std::move(shell));
  }

  // crash_states with `args`: what it printed (both streams) and whether it
  // exited with status 0.
  struct Result {
    std::string output;
    int exit_status = -1;
  };
  Result Run(const std::vector<std::string> &args) {
    absl::StatusOr<ShellRun> run =
        Shell().Sh("\"$CRASH_STATES\" \"$@\"\n", args, ShellCapture::kOutput,
                   {{"CRASH_STATES", TestEnvironmentValue("CRASH_STATES")},
                    // The tool is a one-shot command that leaves its
                    // allocations to the exit; the guest's init sets this
                    // too (README, "ASAN_OPTIONS"), and a leak report would
                    // turn exit status 0 into 1.
                    {"ASAN_OPTIONS", "detect_leaks=0"}});
    EXPECT_THAT(run, absl_testing::IsOk());
    Result result;
    if (!run.ok()) {
      result.output = run.status().ToString();
      return result;
    }
    result.output = run->output;
    if (WIFEXITED(run->wait_status)) {
      result.exit_status = WEXITSTATUS(run->wait_status);
    }
    return result;
  }

  // A 64-sector disk of zeros named `name`; its path.
  std::string Disk(const std::string &name) {
    EXPECT_THAT(
        Shell().WriteFile(name, std::string(kDiskSectors * kSector, '\0')),
        absl_testing::IsOk());
    return Shell().Path(name);
  }

  // log-range-image of `device` for the entries [from, to): the image's path.
  std::string Image(const std::string &log, const std::string &device,
                    const std::string &from, const std::string &to) {
    std::string image = Shell().Path("image");
    EXPECT_THAT(
        Run({"log-range-image", log, device, from, to, image}).exit_status,
        Eq(0));
    return image;
  }

  std::string Log(const std::vector<Write> &writes) {
    EXPECT_THAT(Shell().WriteFile("log", MakeLog(writes)),
                absl_testing::IsOk());
    return Shell().Path("log");
  }

  BusyboxShell &Shell() {
    if (!shell_.has_value()) std::terminate();
    return *shell_;
  }

  std::optional<BusyboxShell> shell_;
};

// Entries 0 and 1 write sector 10, entry 1 later in the log: log-apply leaves
// entry 1's data. A disk that holds entry 0's (the older write on top: what a
// replay that put the writes in another order would leave) differs, and the
// diff names the sector and each entry covering it, saying whose data is whose.
TEST_F(CrashStatesTest, DiffNamesTheEntriesOfASectorThatDiffers) {
  std::string log =
      Log({Put(kTarget, kFlush | kFua, 'A', 1), Put(kTarget, 0, 'B', 1)});
  std::string ours = Disk("ours");
  std::string theirs = Disk("theirs");
  ASSERT_THAT(Run({"log-apply", log, ours, "0", "1"}).exit_status, Eq(0));
  ASSERT_THAT(Run({"log-apply", log, theirs, "0"}).exit_status, Eq(0));
  std::string image = Image(log, ours, "0", "2");

  Result diff = Run({"log-range-diff", log, "0", "2", image, theirs});

  EXPECT_THAT(diff.exit_status, Eq(1));
  EXPECT_THAT(diff.output, HasSubstr("differs: sectors [10, 11) (1)"));
  EXPECT_THAT(diff.output, HasSubstr("entry 0: sector 10, 1 sectors, "
                                     "FLUSH|FUA: its data here is the "
                                     "device's"));
  EXPECT_THAT(diff.output, HasSubstr("entry 1: sector 10, 1 sectors, NONE: "
                                     "its data here is the image's"));
  EXPECT_THAT(diff.output, HasSubstr("differs: block 0 (sectors [0, 128))"));
  EXPECT_THAT(diff.output, HasSubstr("covering it: 0 1\n"));
}

TEST_F(CrashStatesTest, EqualDisksPrintNothing) {
  std::string log =
      Log({Put(kTarget, kFlush | kFua, 'A', 1), Put(kTarget, 0, 'B', 1)});
  std::string ours = Disk("ours");
  std::string theirs = Disk("theirs");
  ASSERT_THAT(Run({"log-apply", log, ours, "0", "1"}).exit_status, Eq(0));
  ASSERT_THAT(Run({"log-apply", log, theirs, "0", "1"}).exit_status, Eq(0));
  std::string image = Image(log, ours, "0", "2");

  Result diff = Run({"log-range-diff", log, "0", "2", image, theirs});

  EXPECT_THAT(diff.exit_status, Eq(0));
  EXPECT_THAT(diff.output, IsEmpty());
}

// A sector no entry of the epoch writes is not listed as a differing sector,
// but its block's hash differs: both replayers start from the same disk, so a
// difference elsewhere is a write one of them made that the log does not hold.
// The report says no entry covers the block.
TEST_F(CrashStatesTest, ADifferenceOutsideTheEntriesIsAHashOfABlock) {
  std::string log = Log({Put(kTarget, 0, 'A', 2)});
  std::string ours = Disk("ours");
  std::string other(kBigDiskSectors * kSector, '\0');
  other.replace(kTarget * kSector, 2 * kSector, std::string(2 * kSector, 'A'));
  other[kSectorOutsideEntries * kSector] = 'z';
  ASSERT_THAT(Shell().WriteFile("theirs", other), absl_testing::IsOk());
  ASSERT_THAT(
      Shell().WriteFile("ours", std::string(kBigDiskSectors * kSector, '\0')),
      absl_testing::IsOk());
  ASSERT_THAT(Run({"log-apply", log, ours, "0"}).exit_status, Eq(0));
  std::string image = Image(log, ours, "0", "1");

  Result diff =
      Run({"log-range-diff", log, "0", "1", image, Shell().Path("theirs")});

  EXPECT_THAT(diff.exit_status, Eq(1));
  EXPECT_THAT(diff.output,
              HasSubstr("differs: block 1 (sectors [128, 256)): image"));
  EXPECT_THAT(diff.output, HasSubstr("covering it: none\n"));
  EXPECT_THAT(diff.output, HasSubstr("differs: 1 of 3 blocks of 64 KiB"));
  EXPECT_THAT(diff.output, Not(HasSubstr("differs: sectors")));
}

// Overlapping entries are compared once over their union, and neighbouring
// sectors that differ are one run.
TEST_F(CrashStatesTest, OverlappingEntriesAreOneRunOfDifferingSectors) {
  std::string log =
      Log({Put(kTarget, 0, 'A', kRun), Put(kAfterNext, 0, 'B', kRun)});
  std::string ours = Disk("ours");
  std::string theirs = Disk("theirs");
  ASSERT_THAT(Run({"log-apply", log, ours, "0", "1"}).exit_status, Eq(0));
  ASSERT_THAT(Run({"log-apply", log, theirs, "1"}).exit_status, Eq(0));
  std::string image = Image(log, ours, "0", "2");

  Result diff = Run({"log-range-diff", log, "0", "2", image, theirs});

  EXPECT_THAT(diff.exit_status, Eq(1));
  EXPECT_THAT(diff.output, HasSubstr("differs: sectors [10, 12) (2)"));
  EXPECT_THAT(diff.output, Not(HasSubstr("differs: sectors [12")));
}

// dm-log-writes logs a FUA write (with a FLUSH or without) when it completes
// but an ordinary one at the next FLUSH: such a pair on a common sector is in
// an order the log does not know the completion order of, and the diff says
// so. Two ordinary writes (or two FUA ones) are not marked.
TEST_F(CrashStatesTest, DiffNamesAFuaAndAnOrdinaryWriteOfACommonSector) {
  std::string log =
      Log({Put(kTarget, kFlush | kFua, 'A', 2), Put(kNext, 0, 'B', 2),
           Put(kPairSector, kFua, 'C', 2), Put(kPairNext, 0, 'D', 2),
           Put(kThirdSector, 0, 'E', 2), Put(kThirdNext, 0, 'F', 2)});
  std::string ours = Disk("ours");
  std::string theirs = Disk("theirs");
  ASSERT_THAT(
      Run({"log-apply", log, ours, "0", "1", "2", "3", "4", "5"}).exit_status,
      Eq(0));
  std::string image = Image(log, ours, "0", "6");

  Result diff = Run({"log-range-diff", log, "0", "6", image, theirs});

  EXPECT_THAT(diff.exit_status, Eq(1));
  EXPECT_THAT(
      diff.output,
      HasSubstr("overlap: entry 0 (FLUSH|FUA) and entry 1 (NONE) both write "
                "sectors [11, 12): a FUA write and an ordinary one"));
  EXPECT_THAT(diff.output,
              HasSubstr("overlap: entry 2 (FUA) and entry 3 (NONE) both write "
                        "sectors [21, 22): a FUA write and an ordinary one"));
  EXPECT_THAT(diff.output,
              HasSubstr("overlap: entry 4 (NONE) and entry 5 (NONE) both "
                        "write sectors [31, 32)\n"));
}

// The hash of a block must see two flips of the top bit of two words: a hash
// whose difference stays in bit 63 (FNV-1a over words) cancels them.
TEST_F(CrashStatesTest, TwoTopBitFlipsInABlockNoEntryCoversAreSeen) {
  std::string log = Log({Put(kTarget, 0, 'A', 2)});
  std::string base(kBigDiskSectors * kSector, '\0');
  size_t block = kBlockSectors * kSector;
  base.replace(block, block, std::string(block, 'q'));
  std::string flipped = base;
  flipped[block + kTopByteOfWord] ^= kTopBit;
  flipped[block + kTopByteOfWord + kWordBytes] ^= kTopBit;
  ASSERT_THAT(Shell().WriteFile("base", base), absl_testing::IsOk());
  ASSERT_THAT(Shell().WriteFile("flipped", flipped), absl_testing::IsOk());
  std::string image = Image(log, Shell().Path("base"), "0", "1");

  Result diff =
      Run({"log-range-diff", log, "0", "1", image, Shell().Path("flipped")});

  EXPECT_THAT(diff.exit_status, Eq(1));
  EXPECT_THAT(diff.output, HasSubstr("differs: block 1 (sectors [128, 256))"));
}

// log-apply puts the writes in log order whatever the order its arguments
// name them in: the later entry's data is the one left on the sector.
TEST_F(CrashStatesTest, LogApplyWritesInLogOrderWhateverTheArgumentOrder) {
  std::string log = Log({Put(kTarget, 0, 'A', 1), Put(kTarget, 0, 'B', 1),
                         Put(kNext, 0, 'C', 1)});
  std::string disk = Disk("disk");

  ASSERT_THAT(Run({"log-apply", log, disk, "2", "1", "0"}).exit_status, Eq(0));

  absl::StatusOr<std::string> after = ReadFileToString(disk);
  ASSERT_THAT(after, absl_testing::IsOk());
  EXPECT_THAT(after->substr(10 * kSector, 1), Eq("B"));
  EXPECT_THAT(after->substr(11 * kSector, 1), Eq("C"));
}

// An ordinary write, a FLUSH, then a FUA write to the same sector: the
// ordinary one was logged before the FLUSH and so completed before the FUA
// write logged after it. The pair is listed, not marked.
TEST_F(CrashStatesTest, AFlushBetweenAnOrdinaryAndAFuaWriteOrdersThem) {
  std::string log = Log({Put(kTarget, 0, 'A', 1), Put(0, kFlush, 'x', 0),
                         Put(kTarget, kFua, 'B', 1)});
  std::string ours = Disk("ours");
  std::string theirs = Disk("theirs");
  ASSERT_THAT(Run({"log-apply", log, ours, "0", "2"}).exit_status, Eq(0));
  std::string image = Image(log, ours, "0", "3");

  Result diff = Run({"log-range-diff", log, "0", "3", image, theirs});

  EXPECT_THAT(diff.exit_status, Eq(1));
  EXPECT_THAT(diff.output,
              HasSubstr("overlap: entry 0 (NONE) and entry 2 (FUA) both write "
                        "sectors [10, 11)\n"));
}

// The same for the diff's list: every pair of a FUA write and an ordinary one
// is printed, the others up to 64 and then counted.
TEST_F(CrashStatesTest, MarkedPairsArePrintedWhateverTheUnmarkedOnesCome) {
  std::vector<Write> writes(kManyWrites, Put(kTarget, 0, 'A', 1));
  writes.push_back(Put(kTarget, kFua, 'B', 1));
  std::string log = Log(writes);
  std::string disk = Disk("disk");
  std::string image = Image(log, disk, "0", "21");

  ASSERT_THAT(Run({"log-apply", log, disk, "20"}).exit_status, Eq(0));

  Result diff = Run({"log-range-diff", log, "0", "21", image, disk});

  EXPECT_THAT(diff.exit_status, Eq(1));
  EXPECT_THAT(diff.output, HasSubstr("126 more overlapping pairs, none of "
                                     "them a FUA write and an ordinary one, "
                                     "not shown\n"));
  EXPECT_THAT(diff.output,
              HasSubstr("overlap: entry 19 (NONE) and entry 20 (FUA) both "
                        "write sectors [10, 11): a FUA write"));
}

// What log-cross-check runs: a fake dmsetup (the snapshot is a file in the
// mapper directory), a fake replay-log (log-apply of the entries it is
// asked for, or less) and the real functions between them.
class CrossCheckTest : public CrashStatesTest {
 protected:
  void SetUp() override {
    CrashStatesTest::SetUp();
    mapper_ = Shell().work();
    sh_ = Shell().Path("bin/sh");
  }

  // A script `name` of `body`, run by the shell the test declared.
  std::string Script(const std::string &name, const std::string &body) {
    EXPECT_THAT(Shell().WriteFile(name, absl::StrCat("#!", sh_, "\n", body)),
                absl_testing::IsOk());
    EXPECT_THAT(Shell()
                    .Sh("chmod 755 \"$1\"\n", {Shell().Path(name)},
                        ShellCapture::kOutput)
                    .status(),
                absl_testing::IsOk());
    return Shell().Path(name);
  }

  // A dmsetup whose create makes the snapshot (as `make`, a shell command
  // with $n the name and $r the replay disk) and whose remove takes it away
  // (exits `remove_status`).
  std::string Dmsetup(const std::string &name, const std::string &make,
                      int remove_status, const std::string &held = "") {
    // The real remove of a snapshot a process holds open fails (EBUSY): this
    // one fails, exit 16, while crash_states (its parent) has the snapshot
    // open, which `rm` of a file would not notice.
    std::string open_link =
        held.empty() ? absl::StrCat("-> ", mapper_, R"(/$3\$)") : held;
    return Script(name,
                  absl::StrCat(R"(case "$1" in
create) n=$3; set -- $5; r=$4; )",
                               make, R"( ;;
remove) if ls -l /proc/$PPID/fd 2>/dev/null | grep -q -e ")",
                               open_link,
                               R"("; then exit 16; fi
rm -f ")",
                               mapper_, R"(/$3"; exit )", remove_status, R"( ;;
esac
)"));
  }

  std::string GoodDmsetup() {
    return Dmsetup("dm_good", absl::StrCat(R"(cp "$r" ")", mapper_, R"(/$n")"),
                   0);
  }

  // A replay-log that log-applies `entries` (shell words, using $s for the
  // --start-entry and $n for the --limit).
  std::string ReplayLog(const std::string &name, const std::string &entries,
                        int status) {
    return Script(name, absl::StrCat("s=$7; n=$9\n\"",
                                     TestEnvironmentValue("CRASH_STATES"),
                                     R"(" log-apply "$2" "$4" )", entries,
                                     "\nexit ", status, "\n"));
  }

  std::string GoodReplayLog() {
    return ReplayLog("rl_good", R"($(seq "$s" $((s + n - 1))))", 0);
  }

  Result CrossCheck(const std::string &log, const std::string &replay,
                    const std::string &from, const std::string &to,
                    const std::string &dmsetup, const std::string &replay_log) {
    return Run({"log-cross-check", log, replay, Shell().Path("cow"), from, to,
                dmsetup, replay_log, mapper_, "snap"});
  }

  static std::string ReadSector(const std::string &disk, size_t sector) {
    absl::StatusOr<std::string> content = ReadFileToString(disk);
    EXPECT_THAT(content, absl_testing::IsOk());
    return content.ok() ? content->substr(sector * kSector, 1) : "";
  }

  std::string mapper_;
  std::string sh_;
};

TEST_F(CrossCheckTest, ReplayersThatAgreePrintNothingAndReplayTheDisk) {
  std::string log = Log({Put(kTarget, 0, 'A', 1), Put(kTarget, 0, 'B', 1),
                         Put(kNext, kFua, 'C', 1)});
  std::string replay = Disk("replay");

  Result result =
      CrossCheck(log, replay, "0", "3", GoodDmsetup(), GoodReplayLog());

  EXPECT_THAT(result.exit_status, Eq(0)) << result.output;
  EXPECT_THAT(result.output, IsEmpty());
  EXPECT_THAT(ReadSector(replay, kTarget), Eq("B"));
  EXPECT_THAT(ReadSector(replay, kNext), Eq("C"));
}

TEST_F(CrossCheckTest, AReplayerThatLeavesAnotherDiskIsReported) {
  std::string log = Log({Put(kTarget, 0, 'A', 1), Put(kTarget, 0, 'B', 1)});
  std::string replay = Disk("replay");
  // A replay-log that applies the epoch's first entry only.
  std::string first_only = ReplayLog("rl_first", "\"$s\"", 0);

  Result result = CrossCheck(log, replay, "0", "2", GoodDmsetup(), first_only);

  EXPECT_THAT(result.exit_status, Eq(1));
  EXPECT_THAT(result.output, HasSubstr("differs: sectors [10, 11) (1)"));
  EXPECT_THAT(result.output, HasSubstr("entry 1: sector 10, 1 sectors, NONE: "
                                       "its data here is the image's"));
}

// A step that fails before replay-log must not leave the replay disk behind:
// the next epoch would be judged on a stale disk. Each failure is said.
TEST_F(CrossCheckTest, EveryStepBeforeReplayLogFailsAndReplayLogRunsAnyway) {
  std::string log = Log({Put(kTarget, 0, 'A', 1), Put(kNext, 0, 'B', 1)});
  struct Case {
    std::string name;
    std::string dmsetup;
    std::string message;
    // Said by no step: the snapshot was let go of before it was removed.
    std::string absent = "no such text";
  };
  std::string copy_snapshot = absl::StrCat(R"(cp "$r" ")", mapper_, R"(/$n")");
  std::vector<Case> cases = {
      {.name = "create fails",
       .dmsetup = Script("dm_create_fails", "exit 1\n"),
       .message = "dmsetup create of the snapshot failed"},
      {.name = "no dmsetup",
       .dmsetup = Shell().Path("no-such-dmsetup"),
       .message = "dmsetup create of the snapshot failed"},
      {.name = "snapshot is not there",
       .dmsetup = Dmsetup("dm_nothing", ":", 0),
       .message = "crash_states: open"},
      {.name = "the snapshot cannot be written",
       .dmsetup = Dmsetup(
           "dm_full", absl::StrCat(R"(ln -s /dev/full ")", mapper_, R"(/$n")"),
           0, R"(-> /dev/full\$)"),
       .message = "crash_states: write",
       .absent = "dmsetup remove of the snapshot failed"},
      {.name = "remove fails",
       .dmsetup = Dmsetup("dm_stuck", copy_snapshot, 1),
       .message = "dmsetup remove of the snapshot failed"},
  };
  for (const Case &c : cases) {
    std::string replay = Disk("replay");

    Result result =
        CrossCheck(log, replay, "0", "2", c.dmsetup, GoodReplayLog());

    EXPECT_THAT(result.exit_status, Eq(1)) << c.name;
    EXPECT_THAT(result.output, HasSubstr(c.message)) << c.name;
    EXPECT_THAT(result.output, Not(HasSubstr(c.absent))) << c.name;
    EXPECT_THAT(ReadSector(replay, kTarget), Eq("A")) << c.name;
    EXPECT_THAT(ReadSector(replay, kNext), Eq("B")) << c.name;
  }
}

TEST_F(CrossCheckTest, AReplayLogThatFailsIsReported) {
  std::string log = Log({Put(kTarget, 0, 'A', 1)});
  std::string replay = Disk("replay");
  std::string fails =
      ReplayLog("rl_fails", R"($(seq "$s" $((s + n - 1))))", kFailedStatus);

  Result result = CrossCheck(log, replay, "0", "1", GoodDmsetup(), fails);
  Result missing = CrossCheck(log, Disk("replay2"), "0", "1", GoodDmsetup(),
                              Shell().Path("no-such-replay-log"));

  EXPECT_THAT(result.exit_status, Eq(1));
  EXPECT_THAT(result.output, HasSubstr("replay-log failed"));
  EXPECT_THAT(missing.exit_status, Eq(1));
  EXPECT_THAT(missing.output, HasSubstr("replay-log failed"));
}

// An epoch with no entries has nothing for replay-log to do, and is run
// without it.
TEST_F(CrossCheckTest, AnEmptyEpochNeedsNoReplayLog) {
  std::string log = Log({Put(kTarget, 0, 'A', 1)});
  std::string replay = Disk("replay");

  Result result = CrossCheck(log, replay, "1", "1", GoodDmsetup(),
                             Shell().Path("no-such-replay-log"));

  EXPECT_THAT(result.exit_status, Eq(0)) << result.output;
  EXPECT_THAT(result.output, IsEmpty());
}

TEST_F(CrashStatesTest, ARangeOutsideTheLogIsRefused) {
  std::string log = Log({Put(kTarget, 0, 'A', 1)});
  std::string disk = Disk("disk");
  std::string image = Image(log, disk, "0", "1");

  for (const std::vector<std::string> &args :
       {std::vector<std::string>{"log-range-image", log, disk, "0", "2", image},
        {"log-range-image", log, disk, "1", "0", image},
        {"log-range-image", log, disk, "x", "1", image},
        {"log-range-diff", log, "0", "2", image, disk},
        {"log-cross-check", log, disk, disk, "0", "2", "dm", "rl", "mapper",
         "snap"},
        {"log-cross-check", log, disk, disk, "a", "1", "dm", "rl", "mapper",
         "snap"}}) {
    Result result = Run(args);
    EXPECT_THAT(result.exit_status, Eq(1)) << args[0];
    EXPECT_THAT(result.output, HasSubstr("crash_states: ")) << args[0];
  }
}

TEST_F(CrashStatesTest, AnImageThatIsNotTheEntriesImageIsRefused) {
  std::string log = Log({Put(kTarget, 0, 'A', 2)});
  std::string disk = Disk("disk");
  std::string image = Image(log, disk, "0", "1");
  ASSERT_THAT(Shell().WriteFile("empty", ""), absl_testing::IsOk());
  ASSERT_THAT(Shell().WriteFile("short", std::string(100, 'x')),
              absl_testing::IsOk());
  ASSERT_THAT(Shell().WriteFile("shorter", std::string(8, '\0')),
              absl_testing::IsOk());

  EXPECT_THAT(
      Run({"log-range-diff", log, "0", "1", Shell().Path("empty"), disk})
          .output,
      HasSubstr("the image has no hashes"));
  EXPECT_THAT(
      Run({"log-range-diff", log, "0", "1", Shell().Path("short"), disk})
          .output,
      HasSubstr("the image is not the size"));
  EXPECT_THAT(
      Run({"log-range-diff", log, "0", "1", Shell().Path("shorter"), disk})
          .output,
      HasSubstr("the image is not the size"));
  // An image of a disk of another size.
  ASSERT_THAT(
      Shell().WriteFile("big", std::string(kBigDiskSectors * kSector, '\0')),
      absl_testing::IsOk());
  Result other =
      Run({"log-range-diff", log, "0", "1", image, Shell().Path("big")});
  EXPECT_THAT(other.exit_status, Eq(1));
  EXPECT_THAT(other.output, HasSubstr("not the same size"));
}

TEST_F(CrashStatesTest, AFileThatCannotBeReadIsRefused) {
  std::string log = Log({Put(kTarget, 0, 'A', 1)});
  std::string disk = Disk("disk");
  std::string image = Image(log, disk, "0", "1");
  std::string nothing = Shell().Path("nothing");

  EXPECT_THAT(Run({"log-range-image", log, nothing, "0", "1", image}).output,
              HasSubstr("open"));
  EXPECT_THAT(Run({"log-range-diff", log, "0", "1", nothing, disk}).output,
              HasSubstr("read"));
  EXPECT_THAT(Run({"log-range-diff", log, "0", "1", image, nothing}).output,
              HasSubstr("open"));
  EXPECT_THAT(Run({"log-cross-check", log, nothing, nothing, "0", "1", "dm",
                   "rl", "mapper", "snap"})
                  .output,
              HasSubstr("open"));
  EXPECT_THAT(Run({"log-cross-check", nothing, disk, disk, "0", "1", "dm", "rl",
                   "mapper", "snap"})
                  .output,
              HasSubstr("open"));
}

// A command with the wrong number of arguments (the old optional "whole" of
// log-range-image, say) is not run: it prints the usage and exits 2.
TEST_F(CrashStatesTest, AWrongArgumentCountIsRefused) {
  std::string log = Log({Put(kTarget, 0, 'A', 1)});
  std::string disk = Disk("disk");

  Result result = Run(
      {"log-range-image", log, disk, "0", "1", Shell().Path("image"), "whole"});

  EXPECT_THAT(result.exit_status, Eq(2));
  EXPECT_THAT(result.output, HasSubstr("usage: crash_states"));
}

}  // namespace
}  // namespace dcfs
