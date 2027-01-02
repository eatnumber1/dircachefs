// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What dcfs does with the hidden names of removed files, on a server that
// forgets a file with its last name (dcfs/backing.cc: HideAt, ReplaceAt,
// SettleTakenName, SettleNameTakenBefore, RemoveHiddenAt and MoveHiddenTo, as
// they are, with what they call there), and what it says of the attributes and
// of a name while there are such names (SettleStat, ServerHasName,
// ServerHasAsBefore and UnlessDone), for crux-llvm, over an NFS server of three
// names (hidden_step_stubs.cc). They are formal/nfs_removal.tla's rules 1, 4
// and 7.
//
// Proved, whatever fails, if the server does a call and the client is told that
// it failed, and if the client answers from its memory until it is asked not
// to:
// - The file keeps a name, its own or a hidden one, but where dcfs says that it
//   goes without: another of its names stays, or the server or the cache's
//   database refused the hidden one.
// - A hidden name that the server has is one that dcfs knows. One that dcfs
//   knows and the server does not have is in doubt, so that no program is told
//   of a link too few.
// - Before the server is asked for a hidden name, its directory is noted, so
//   that a power loss keeps the note if the file has another name, and the
//   directory's modification time is kept. If no hidden name was made that time
//   is dropped again, unless it was kept before.
// - HideAt: true exactly if the file is hidden, and false if it has its name.
//   An error if the server could not be asked.
// - ReplaceAt: OK exactly if the other file has the name, unless the server
//   could not be asked. An error is that of the rename. If a program may have
//   the file open by the name, the name is taken from it first, which is noted
//   until the name is a file's again.
// - SettleTakenName: OK if the name is a file's again, the first one's unless
//   the other has it, and it is noted no more. After an error the note stays.
//   The directory's time is kept before the name is given back. A Mutation of
//   the directory and the file is held at the rename that gives it back, and
//   has ended on return. If it cannot be begun, the note stays and the server
//   is asked to change nothing.
// - SettleNameTakenBefore, at the start: as SettleTakenName, with the guards of
//   the directory alone.
// - RemoveHiddenAt: OK if the hidden name is gone, and dcfs does not know it
//   any more. After an error it knows it still. A name whose directory the
//   server has no more is gone, but only where OpenNode or IsGoneOnServer says
//   that of it: a call may say ESTALE of the file, and of a directory that is
//   there.
// - MoveHiddenTo: OK if the file has the new hidden name and not the old one.
//   After an error it has one of them, the old one unless the server could not
//   be asked. dcfs knows the one that it has.
// - SettleStat, of a file: the links are those that the server counts without
//   the hidden one, whose doubt has ended, also where IsGoneOnServer says
//   that its directory is gone. After an error the doubt stays.
//   Of a directory: it gets the time back that was kept, once, unless a change
//   of dcfs's own is being made; its row is marked dirty and unknown before
//   that, a Mutation of it is held while the time is put, and that has ended on
//   return. If the server refuses it, the time stays as it is.
// - ServerHasName and ServerHasAsBefore: what the server has now. UnlessDone:
//   OK exactly if the change was done, or the name is known to be gone, else
//   the change's own error.
// - The caller's renames are made as the caller, and dcfs's own calls as dcfs.
// - Every descriptor is closed.
//
// Not covered: OpenNode, IsGoneOnServer, RunAsCaller, the wrappers, what a
// Mutation marks and what it has CanFill refuse, and HiddenFiles, whose own
// tests and proofs these are; another writer on the
// server, which dcfs does not allow (docs/nfs-source.md); a rename between two
// names of one file; names of any other text than these; that dcfs's events are
// told; a name that an earlier run took, of whose file no number is known
// (ReturnNameTakenBefore); a call that the server does after the client was
// told that it failed, which a hard mount does not have; that the directory's
// time may be the one that the client remembers (KeepTime); and a directory
// that the server has no more, but in SettleStat and RemoveHiddenAt.
//
// A run is of one STEP.

#include <fcntl.h>
#include <linux/stat.h>

#include <cstdint>
#include <optional>
#include <random>
#include <string>
#include <utility>

#include "absl/random/bit_gen_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/hidden_files.h"
#include "dcfs/hidden_name_notes.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/silly_renames.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/parser_proof/cleared.h"
#include "tools/parser_proof/hidden_step_ghost.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/xattr_context.h"

namespace dcfs {
namespace {

// (Five runs for a replaced file: it gets a link, or it may be open by the name
// and dcfs takes that from it, which ends in one of three ways, the first of
// them with the file's row valid or not.)
enum class Step : uint8_t {
  kHide,
  kReplaceLinked,
  kReplaceTaken,
  kReplaceTakenUnknown,
  kReplaceUntaken,
  kReplaceUnnoted,
  kSettle,
  kSettleAtStart,
  kRemove,
  kMove,
  kStatFile,
  kStatDirectory,
  kStatInAChange,
  kGiveTimeBack,
  kAskName,
  kAskAsBefore,
  kUnlessDone
};
constexpr Step kStep = Step::STEP;

// The file and its directory as dcfs has their rows.
FileLosingName AnyFile() {
  FileLosingName file;
  file.id = kFile;
  file.is_open = Either("is-open");
  file.before.valid = Either("row-valid");
  file.before.backing_ino = kFileIno;
  file.before.st.st_nlink = g_hidden.links;
  file.directory.backing_ino = kDirectoryIno;
  file.directory.valid = Either("directory-valid");
  g_hidden.times_are_none = file.directory.valid && Either("no-times");
  // What is not valid is another time than the server's.
  absl::Time modified = absl::FromUnixSeconds(
      file.directory.valid ? kTimeOfPrograms : kTimeOfPrograms - 1);
  file.directory.times =
      StatxTimeSet{.atime = {}, .mtime = modified, .ctime = {}};
  // (Its bytes are copied too where there is none.)
  if (g_hidden.times_are_none) file.directory.times.reset();
#if defined(VACUITY_ACCEPT) || defined(VACUITY_REFUSE)
  file.is_open = file.before.valid = true;
#endif
  return file;
}

// What every step leaves true, whatever it answers.
void CheckAnyhow() {
  Check(g_hidden.at_hidden != Holds::kTheOther, "another-file-hidden");
  Check(g_hidden.at_hidden != Holds::kTheFile || g_hidden.known,
        "hidden-name-forgotten");
  Check(!g_hidden.known || g_hidden.at_hidden == Holds::kTheFile ||
            g_hidden.doubted,
        "a-link-too-few");
  Check(g_hidden.at_name != Holds::kNothing || !g_hidden.is_replaced ||
            g_hidden.taken,
        "name-left-taken");
  Check(g_hidden.open == 0, "left-open");
}

absl::Status Hide(Context &ctx, HiddenFiles &hidden_files,
                  const Credentials &caller) {
  AssertMayWaitForDisk();
  // Its first call was made: the time of that is not asked for again.
  Request state{.first_backing_call = "first"};
  FileLosingName file = AnyFile();

  // (Here and below only passed on. Which one it is: the proof of the request.)
  Storage<Mutation> mutation;
  absl::StatusOr<bool> hidden = HideAt(ctx, state, mutation.value, hidden_files,
                                       caller, kDirectory, kName, file);

  if (!hidden.ok()) {
    Check(g_hidden.calls == 0 || g_hidden.could_not_ask, "error-in-vain");
    Check(g_hidden.at_name == Holds::kTheFile ||
              g_hidden.at_hidden == Holds::kTheFile,
          "file-lost");
    return hidden.status();
  }
  Check(g_hidden.at_name == (*hidden ? Holds::kNothing : Holds::kTheFile),
        "answer");
  Check(g_hidden.at_hidden == (*hidden ? Holds::kTheFile : Holds::kNothing),
        "answer");
  Check(!g_hidden.doubted, "doubted-in-vain");
  Check(*hidden || g_hidden.time_kept == g_hidden.time_was_kept,
        "time-of-nothing");
  return absl::OkStatus();
}

// Whether a replaced file may have no hidden name. One with another name may
// where no hidden one could be made or none is needed, any other only where the
// last try was refused, or where a count that would stay too high after a power
// loss was not noted.
bool MayGoWithout(bool has_another) {
  if (g_hidden.link_refused) return true;
  if (g_hidden.note_failed && g_hidden.links > 1) return true;
  return has_another && (!g_hidden.opened_by_name || g_hidden.hiding_refused ||
                         g_hidden.taking_failed);
}

absl::Status Replace(Context &ctx, HiddenFiles &hidden_files,
                     const Credentials &caller) {
  AssertMayWaitForDisk();
  // Its first call was made: the time of that is not asked for again.
  Request state{.first_backing_call = "first"};
  FileLosingName file = AnyFile();
  bool is_taken =
      g_hidden.opened_by_name && (file.is_open || g_hidden.links > 1);
  Assume(is_taken == (kStep != Step::kReplaceLinked));
  if (kStep == Step::kReplaceTaken || kStep == Step::kReplaceTakenUnknown) {
    g_hidden.taking = Taking::kDone;
    file.before.valid = kStep == Step::kReplaceTaken;
  }
  if (kStep == Step::kReplaceUntaken) g_hidden.taking = Taking::kNotDone;
  if (kStep == Step::kReplaceUnnoted) g_hidden.taking = Taking::kNotNoted;
  g_hidden.is_replaced = true;
  g_hidden.at_source = Holds::kTheOther;
  bool has_another = file.before.valid && g_hidden.links > 1;

  Storage<Mutation> mutation;
  absl::Status replaced =
      ReplaceAt(ctx, state, mutation.value, hidden_files, caller,
                {.parent = g_hidden.source_directory,
                 .name = kSourceName,
                 .newparent = kDirectory,
                 .newname = kName},
                file);

  Check(g_hidden.at_name == Holds::kTheFile ||
            g_hidden.at_hidden == Holds::kTheFile || MayGoWithout(has_another),
        "file-lost");
  bool is_done = g_hidden.at_name == Holds::kTheOther;
  Check(is_done == (g_hidden.at_source == Holds::kNothing), "other-file-lost");
  Check(!replaced.ok() || is_done, "answer");
  Check(g_hidden.was_hidden || g_hidden.could_not_ask ||
            g_hidden.time_kept == g_hidden.time_was_kept,
        "time-of-nothing");
  if (!replaced.ok() && !g_hidden.could_not_ask &&
      g_hidden.at_name != Holds::kNothing) {
    Check(!is_done, "answer");
    Check(CarriedErrno(replaced) == g_hidden.told || g_hidden.calls == 0,
          "errno");
    Check(g_hidden.at_hidden == Holds::kNothing || g_hidden.waits,
          "hidden-for-ever");
  }
  return replaced;
}

absl::Status Settle(Context &ctx, HiddenFiles &hidden_files) {
  AssertMayWaitForDisk();
  // Its first call was made: the time of that is not asked for again.
  Request state{.first_backing_call = "first"};
  // As an earlier try left it, of which this is proved too.
  g_hidden.is_replaced = true;
  g_hidden.known = true;
  g_hidden.taken = true;
  g_hidden.doubted = Either("doubted-before");
  bool was_taken = Either("name-taken-before");
  bool was_returned = !was_taken && Either("name-returned-before");
  g_hidden.at_source = Holds::kNothing;
  g_hidden.at_name = was_returned ? Holds::kTheFile : Holds::kTheOther;
  if (was_taken) {
    g_hidden.at_name = Holds::kNothing;
    g_hidden.at_source = Holds::kTheOther;
  }
  g_hidden.at_hidden = was_returned ? Holds::kNothing : Holds::kTheFile;
  Assume(!was_returned || g_hidden.doubted);
  g_hidden.may_be_old = true;
  g_hidden.settles = true;
  g_hidden.gives_back_in_a_request = kStep == Step::kSettle;
  hidden_files.Resume(
      {.name = {.directory = kDirectory, .name = std::string(kName)},
       .hidden_name = std::string(kHiddenName),
       .ino = kFileIno});

  absl::Status settled = kStep == Step::kSettle
                             ? SettleTakenName(ctx, state, hidden_files)
                             : SettleNameTakenBefore(ctx, state, hidden_files);

  Check(settled.ok() == !g_hidden.taken, "note");
  Check(g_hidden.at_name == Holds::kTheFile ||
            g_hidden.at_hidden == Holds::kTheFile,
        "file-lost");
  Check(!settled.ok() || g_hidden.at_name != Holds::kNothing, "answer");
  Check(!g_hidden.begin_failed || (g_hidden.taken && g_hidden.calls == 0),
        "changed-after-a-failed-begin");
  Check(!g_hidden.mutation_held, "mutation-left");
  return settled;
}

absl::Status Remove(Context &ctx, HiddenFiles &hidden_files) {
  AssertMayWaitForDisk();
  // Its first call was made: the time of that is not asked for again.
  Request state{.first_backing_call = "first"};
  g_hidden.known = true;
  g_hidden.waits = Either("waits");
  g_hidden.doubted = Either("doubted-before");
  bool is_there = Either("hidden-name-there");
  Assume(is_there || g_hidden.doubted);
  g_hidden.at_hidden = is_there ? Holds::kTheFile : Holds::kNothing;
  g_hidden.directory_gone = !is_there && Either("directory-gone");

  Storage<Mutation> mutation;
  absl::Status removed = RemoveHiddenAt(
      ctx, state, mutation.value, hidden_files, kFileIno,
      {.directory = kDirectory, .name = std::string(kHiddenName)});

  Check(removed.ok() == !g_hidden.known, "answer");
  Check(!removed.ok() || g_hidden.at_hidden == Holds::kNothing, "answer");
  Check(removed.ok() || (!g_hidden.said_gone && !g_hidden.told_gone),
        "gone-not-believed");
  Check(!removed.ok() || g_hidden.change_noted, "change-not-noted");
  return removed;
}

absl::Status Move(Context &ctx, HiddenFiles &hidden_files) {
  AssertMayWaitForDisk();
  // Its first call was made: the time of that is not asked for again.
  Request state{.first_backing_call = "first"};
  g_hidden.moves = true;
  g_hidden.known = true;
  g_hidden.doubted = Either("doubted-before");
  bool is_there = Either("hidden-name-there");
  Assume(is_there || g_hidden.doubted);
  // The names' random numbers are taken to differ.
  g_hidden.at_source = Holds::kNothing;
  g_hidden.at_hidden = is_there ? Holds::kTheFile : Holds::kNothing;
  // What left the name in doubt may have left the client with an old answer.
  g_hidden.may_be_old = g_hidden.doubted;

  Storage<Mutation> mutation;
  absl::Status moved = MoveHiddenTo(
      ctx, state, mutation.value, hidden_files,
      {.ino = kFileIno,
       .name = {.directory = kDirectory, .name = std::string(kHiddenName)}},
      g_hidden.source_directory);

  bool is_moved = g_hidden.at_source == Holds::kTheFile;
  bool stayed = g_hidden.at_hidden == Holds::kTheFile;
  Check(is_there ? is_moved != stayed : !is_moved && !stayed, "file-lost");
  Check(moved.ok() ? is_moved : stayed || !is_there || g_hidden.could_not_ask,
        "answer");
  Check(!is_moved || g_hidden.moved_known, "hidden-name-forgotten");
  Check(!g_hidden.moved_known || is_moved || g_hidden.moved_doubted,
        "a-link-too-few");
  Check(!moved.ok() || !g_hidden.moved_doubted, "doubted-in-vain");
  Check(moved.ok() == !g_hidden.known, "answer");
  Check(!moved.ok() || g_hidden.change_noted, "change-not-noted");
  return moved;
}

// `links` are those that no hidden name is among.
absl::Status StatFile(Context &ctx) {
  AssertMayWaitForDisk();
  // Its first call was made: the time of that is not asked for again.
  Request state{.first_backing_call = "first"};
  g_hidden.known = Either("hidden-before");
  g_hidden.doubted = g_hidden.known && Either("doubted-before");
  bool is_there = g_hidden.known && Either("hidden-name-there");
  Assume(is_there || g_hidden.doubted || !g_hidden.known);
  g_hidden.at_hidden = is_there ? Holds::kTheFile : Holds::kNothing;
  g_hidden.directory_gone = !is_there && Either("directory-gone");
  g_hidden.may_be_old = true;
  Assume(g_hidden.links < UINT32_MAX);
  uint64_t size = Any64("size");
#ifdef PLANTED
  // Each mistake is about a doubt, and one file with one is enough to find it,
  // sooner: crux takes many times as long where a check fails.
  Assume(g_hidden.doubted);
  g_hidden.links = 2;
  size = 0;
  g_hidden.opened_by_name = true;
  g_hidden.time_was_kept = g_hidden.time_kept = false;
  g_hidden.source_directory = kDirectory;
#endif
  struct statx stx = {};
  stx.stx_ino = kFileIno;
  stx.stx_nlink = g_hidden.links + (is_there ? 1 : 0);
  stx.stx_size = size;

  absl::StatusOr<struct statx> settled =
      SettleStat(ctx, state, FileDescriptor(), stx);

  Check(settled.ok() || g_hidden.asking_failed, "error-in-vain");
  Check(settled.ok() || !g_hidden.told_gone, "gone-not-believed");
  Check(g_hidden.calls == 0, "changed");
  if (!settled.ok()) {
    Check(g_hidden.known && g_hidden.doubted, "doubt-lost");
    return settled.status();
  }
  Check(settled->stx_nlink == g_hidden.links, "links");
  Check(settled->stx_size == stx.stx_size, "another-answer");
  Check(!g_hidden.doubted, "doubted-in-vain");
  Check(g_hidden.known == is_there, "hidden-name-forgotten");
  return absl::OkStatus();
}

absl::Status StatDirectory(Context &ctx, HiddenFiles &hidden_files) {
  AssertMayWaitForDisk();
  // Its first call was made: the time of that is not asked for again.
  Request state{.first_backing_call = "first"};
  constexpr int64_t kTimeOfDcfs = kTimeOfPrograms + 1;
  g_hidden.time_is_given_back = true;
  bool gives_back = kStep == Step::kGiveTimeBack;
  bool is_kept = kStep != Step::kStatDirectory;
  bool is_changing =
      kStep == Step::kStatInAChange || (!is_kept && Either("changing"));
  if (is_kept) {
    hidden_files.KeepTime(kDirectoryIno, kDirectory,
                          absl::FromUnixSeconds(kTimeOfPrograms));
  }
  if (is_changing) hidden_files.BeginChange();
  g_hidden.directory_time = kTimeOfDcfs;
  struct statx stx = {};
  stx.stx_ino = kDirectoryIno;
  stx.stx_nlink = g_hidden.links;
  stx.stx_mtime.tv_sec = kTimeOfDcfs;
  absl::StatusOr<FileDescriptor> fd =
      OpenNode(ctx, state, kDirectory, O_RDONLY | O_DIRECTORY);
  if (!fd.ok()) return fd.status();

  absl::StatusOr<struct statx> settled = SettleStat(ctx, state, *fd, stx);

  bool still_kept = hidden_files.KeptTime(kDirectoryIno).has_value();
  Check(!g_hidden.mutation_held, "mutation-left");
  Check(!g_hidden.time_was_put || gives_back, "time-of-nothing");
  if (!settled.ok()) {
    Check(gives_back && g_hidden.asking_failed, "error-in-vain");
    // The next one gives it back.
    Check(still_kept, "time-lost");
    return settled.status();
  }
  Check(still_kept == (is_kept && !gives_back), "time-lost");
  Check(settled->stx_mtime.tv_sec == g_hidden.directory_time, "answer");
  Check(settled->stx_nlink == g_hidden.links, "links");
  return absl::OkStatus();
}

Holds AnyHeld() {
  if (Either("name-is-the-others")) return Holds::kTheOther;
  return Either("name-is-the-files") ? Holds::kTheFile : Holds::kNothing;
}

// What `is_so` answers of the name, whatever its client remembers.
absl::Status CheckAsked(const absl::StatusOr<bool> &answer, bool is_so) {
  Check(g_hidden.calls == 0, "changed");
  Check(answer.ok() || g_hidden.asking_failed, "error-in-vain");
  Check(!answer.ok() || *answer == is_so, "answer");
  return answer.status();
}

absl::Status AskName(Context &ctx) {
  AssertMayWaitForDisk();
  // Its first call was made: the time of that is not asked for again.
  Request state{.first_backing_call = "first"};
  g_hidden.at_name = AnyHeld();
  g_hidden.may_be_old = true;
  return CheckAsked(ServerHasName(ctx, state, kDirectory, kName),
                    g_hidden.at_name != Holds::kNothing);
}

absl::Status AskAsBefore(Context &ctx) {
  AssertMayWaitForDisk();
  // Its first call was made: the time of that is not asked for again.
  Request own{.first_backing_call = "first"};
  using Kind = LookupResult::Kind;
  g_hidden.at_name = AnyHeld();
  g_hidden.may_be_old = true;
  bool was_there = Either("was-there");
  bool is_known = Either("was-known");
  LookupResult before = {.kind = was_there ? Kind::kRefused : Kind::kUnknown};
  if (is_known) before.kind = was_there ? Kind::kFound : Kind::kNegative;
  if (before.kind == Kind::kFound) before.id = kFile;
  return CheckAsked(
      ServerHasAsBefore(ctx, own, kDirectory, kName, before),
      is_known &&
          g_hidden.at_name == (was_there ? Holds::kTheFile : Holds::kNothing));
}

absl::Status AskUnlessDone(Context &ctx) {
  AssertMayWaitForDisk();
  // Its first call was made: the time of that is not asked for again.
  Request state{.first_backing_call = "first"};
  g_hidden.at_name = AnyHeld();
  g_hidden.may_be_old = true;
  bool was_done = Either("told-to-be-done");
  absl::Status answered = was_done ? absl::OkStatus() : AnyErrno();
  int told = CarriedErrno(answered);

  absl::Status answer =
      UnlessDone(ctx, state, kDirectory, kName, std::move(answered));

  Check(g_hidden.calls == 0, "changed");
  if (was_done) {
    Check(answer.ok() && !g_hidden.asked, "asked-in-vain");
    return answer;
  }
  bool is_gone = g_hidden.at_name == Holds::kNothing;
  Check(answer.ok() == (is_gone && !g_hidden.asking_failed), "answer");
  Check(answer.ok() || CarriedErrno(answer) == told, "errno");
  return answer;
}

absl::Status Do(Context &ctx, HiddenFiles &hidden_files,
                const Credentials &caller) {
  switch (kStep) {
    case Step::kHide:
      return Hide(ctx, hidden_files, caller);
    case Step::kReplaceLinked:
    case Step::kReplaceTaken:
    case Step::kReplaceTakenUnknown:
    case Step::kReplaceUntaken:
    case Step::kReplaceUnnoted:
      return Replace(ctx, hidden_files, caller);
    case Step::kSettle:
    case Step::kSettleAtStart:
      return Settle(ctx, hidden_files);
    case Step::kRemove:
      return Remove(ctx, hidden_files);
    case Step::kMove:
      return Move(ctx, hidden_files);
    case Step::kStatFile:
      return StatFile(ctx);
    case Step::kStatDirectory:
    case Step::kStatInAChange:
    case Step::kGiveTimeBack:
      return StatDirectory(ctx, hidden_files);
    case Step::kAskName:
      return AskName(ctx);
    case Step::kAskAsBefore:
      return AskAsBefore(ctx);
    case Step::kUnlessDone:
      return AskUnlessDone(ctx);
  }
  __builtin_unreachable();
}

// Red in the runs that show that there is such an answer.
void CheckVacuity([[maybe_unused]] const absl::Status &answer) {
#ifdef VACUITY_ACCEPT
  Assume(!g_hidden.could_not_ask &&
         g_hidden.calls <= (kStep == Step::kReplaceUntaken ? 3 : 2));
  Check(!answer.ok(), "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  // (The steps after kMove change no name.)
  Assume(g_hidden.calls == (kStep <= Step::kMove ? 1 : 0));
  Check(answer.ok(), "vacuity-refuse");
#endif
}

void Prove() {
  Credentials caller = {};
  g_hidden.caller = &caller;
  g_hidden.links = Any32("links");
  g_hidden.opened_by_name = Either("opened-by-name");
  g_hidden.time_was_kept = Either("time-was-kept");
  g_hidden.time_kept = g_hidden.time_was_kept;
  if (Either("one-directory")) g_hidden.source_directory = kDirectory;
#if defined(VACUITY_ACCEPT) || defined(VACUITY_REFUSE)
  // One such file is enough to show an answer, and is found sooner.
  g_hidden.links = 2;
  g_hidden.opened_by_name = kStep != Step::kReplaceLinked;
  g_hidden.time_was_kept = g_hidden.time_kept = false;
  g_hidden.source_directory = kDirectory;
#endif
  XattrContext ctx;
  // The numbers only go to HiddenFiles::Make, whose stub makes one name,
  // so any seed does.
  // NOLINTNEXTLINE(bugprone-random-generator-seed,cert-msc32-c,cert-msc51-cpp)
  std::minstd_rand numbers;
  ctx.get().rng = absl::BitGenRef(numbers);
  // (Their own state is the stubs'.)
  Storage<HiddenNameNotes> notes;
  Storage<SillyRenames> silly_renames;
  HiddenFiles &hidden_files = ctx.get().hidden_files.emplace(
      *Cleared(notes.value), "", std::move(*Cleared(silly_renames.value)));

  absl::Status answer = Do(ctx.get(), hidden_files, caller);

  CheckAnyhow();
  CheckVacuity(answer);
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
