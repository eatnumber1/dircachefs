// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proof of how a start finds the names of earlier runs
// (harness_earlier_names.cc): an NFS server with two directories, the client in
// front of it, the notes of hidden names, what dcfs keeps of them
// (HiddenFiles), and the metadata cache. Each stub is the contract of the
// function it is linked over: any answer that it may give, failures included,
// and its change of the ghost (earlier_names_ghost.h). A failure has the value
// too (Raw), so that crux still knows it where the call has not failed.

// What is taken for true:
// - The server says ESTALE or ENOENT of a directory only if it was removed, and
//   it removes none that has a name. The client may go on opening one that was
//   removed, until it is made to ask (AT_STATX_FORCE_SYNC).
// - A directory that was reached by the handle of its note is opened by its row
//   afterwards, or that fails, but not as one that is gone.
#include <asm-generic/errno.h>
#include <dirent.h>
#include <fcntl.h>
#include <linux/stat.h>
#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/fd.h"
#include "bedrock/proof/crucible.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/file_handle.h"
#include "dcfs/hidden_files.h"
#include "dcfs/hidden_name_notes.h"
#include "dcfs/hidden_names.h"
#include "dcfs/interrupted_readings.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/mount_fds.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/proof_only/earlier_names_ghost.h"
#include "tools/parser_proof/proof_only/raw_answer.h"

namespace dcfs {

EarlierGhost g_earlier;

namespace {

constexpr uint64_t kRootIno = 1;
// The inode number of the first directory; the second has the next. Chosen.
constexpr uint64_t kInoOfFirst = 100;
// A descriptor's number says what it is of: this and a directory's place, or
// for what the one name leads to that begins as a hidden one, kNameFd and that.
constexpr int kDirectoryFd = 100;
// Chosen, as kDirectoryFd: neither range meets the other.
constexpr int kNameFd = 200;
// And so does a handle's type.
constexpr int kHandleType = 10;

int NumberOf(const FileDescriptor &fd) {
  static_assert(sizeof(fd) == sizeof(int));
  return *reinterpret_cast<const int *>(&fd);
}
FileDescriptor Descriptor(int number) {
  FileDescriptor fd;
  *reinterpret_cast<int *>(&fd) = number;
  return fd;
}

size_t PlaceOf(InodeId id) {
  Check(id == kEarlierIds[0] || id == kEarlierIds[1], "another-directory");
  return id == kEarlierIds[0] ? 0 : 1;
}
EarlierDirectory &DirectoryOf(InodeId id) {
  return g_earlier.directories[PlaceOf(id)];
}
size_t PlaceOf(const FileHandle &handle) {
  bool first = handle.handle_type == kHandleType;
  Check(first || handle.handle_type == kHandleType + 1, "another-directory");
  return first ? 0 : 1;
}
size_t PlaceOf(const FileDescriptor &fd) {
  bool first = NumberOf(fd) == kDirectoryFd;
  Check(first || NumberOf(fd) == kDirectoryFd + 1, "another-directory");
  return first ? 0 : 1;
}

bool Fails(const void *absl_nonnull what) {
  bool fails = Either(what);
  g_earlier.failed = g_earlier.failed || fails;
  return fails;
}
absl::Status DatabaseError() { return ProducedErrnoToStatus(EIO, ""); }
uintptr_t ReadStatus(const void *absl_nonnull what) {
  return Fails(what) ? Inlined(DatabaseError()) : Inlined(0);
}

// An error that does not say that something was removed. The code tells no two
// others apart but the refusal of root (NoteIfRootIsRefused), and each more is
// a path of its own for crux from there on.
absl::Status AnotherErrno() {
  return ErrnoToStatus(Either("refused") ? EACCES : EIO, "");
}
uintptr_t ServerStatus(const void *absl_nonnull what) {
  return Fails(what) ? Inlined(AnotherErrno()) : Inlined(0);
}
// The descriptor, and the handle, of the file that a directory's name leads to.
bool IsOfName(const FileDescriptor &fd) { return NumberOf(fd) >= kNameFd; }
size_t PlaceOfName(const FileDescriptor &fd) {
  bool first = NumberOf(fd) == kNameFd;
  Check(first || NumberOf(fd) == kNameFd + 1, "another-file");
  return first ? 0 : 1;
}
// The handle's type of the first file; the second has the next. Chosen: no
// directory has it.
constexpr int kNamesHandleType = 20;
FileHandle HandleOfName(size_t place) {
  return {.handle_type = kNamesHandleType + static_cast<int>(place),
          .bytes = {}};
}

absl::Status Removed(const void *absl_nonnull which) {
  return ErrnoToStatus(Either(which) ? ENOENT : ESTALE, "");
}

// What the client answers of `directory`: that it was removed only if it was,
// and always if it `asks` the server.
absl::Status Answer(EarlierDirectory &directory, bool asks) {
  Check(!g_earlier.in_transaction, "disk-in-a-transaction");
  if (Fails("backing")) return AnotherErrno();
  if (directory.gone && (asks || Either("client-knows"))) {
    directory.told_gone = true;
    return Removed("which-removed");
  }
  return absl::OkStatus();
}

}  // namespace

FileHandle HandleOfPlace(size_t place) {
  FileHandle handle;
  handle.handle_type = kHandleType + static_cast<int>(place);
  handle.bytes.push_back(static_cast<uint8_t>(place));
  return handle;
}

// --- The backing filesystem -------------------------------------------------

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`.
Raw<FileDescriptor> OpenedQuietly(
    const FileHandle &handle, const MountFds &,
    int flags) __asm__("_ZNK4dcfs10FileHandle11OpenQuietlyERKNS_8MountFdsEi");
Raw<FileDescriptor> OpenedQuietly(const FileHandle &handle, const MountFds &,
                                  int flags) {
  Check((flags & (O_DIRECTORY | O_ACCMODE)) == (O_DIRECTORY | O_RDONLY),
        "directory-flags");
  size_t place = PlaceOf(handle);
  int number = kDirectoryFd + static_cast<int>(place);
  EarlierDirectory &directory = g_earlier.directories[place];
  if (Fails("open")) return {Inlined(AnotherErrno()), Descriptor(number)};
  if (!directory.found) {
    ++directory.looks;
    // open_by_handle_at says nothing else of what is gone.
    if (directory.gone && Either("open-knows")) {
      directory.told_gone = true;
      return {Inlined(ErrnoToStatus(ESTALE, "")), Descriptor(number)};
    }
  }
  return {Inlined(0), Descriptor(number)};
}

Raw<FileHandle> HandleOf(const FileDescriptor &fd) __asm__(
    "_ZN4dcfs10FileHandle6FromFdERKN7bedrock14FileDescriptorE");
Raw<FileHandle> HandleOf(const FileDescriptor &fd) {
  if (IsOfName(fd)) {
    return {ServerStatus("handle-of-name"), HandleOfName(PlaceOfName(fd))};
  }
  size_t place = PlaceOf(fd);
  return {Inlined(Answer(g_earlier.directories[place], false)),
          HandleOfPlace(place)};
}

absl::StatusOr<uint64_t> ReadGeneration(const FileDescriptor &fd, mode_t mode) {
  PlaceOf(fd);
  Check(S_ISDIR(mode), "generation-mode");
  return 1;
}

Raw<struct statx> AnyStatx(DirFd, std::string_view, int, unsigned int) __asm__(
    "_ZN7bedrock12BackingStatxENS_5DirFdENSt3__117basic_string_viewIcNS1_11ch"
    "ar_traitsIcEEEEij");
Raw<struct statx> AnyStatx(DirFd fd, std::string_view path, int flags,
                           unsigned int) {
  Check(path.empty() && (flags & AT_EMPTY_PATH) != 0, "statx-of-a-path");
  if (IsOfName(*fd.descriptor())) {
    struct statx of_name = {};
    of_name.stx_ino = kHiddenIno + PlaceOfName(*fd.descriptor());
    return {ServerStatus("statx-of-name"), of_name};
  }
  size_t place = PlaceOf(*fd.descriptor());
  EarlierDirectory &directory = g_earlier.directories[place];
  bool asks = (flags & AT_STATX_FORCE_SYNC) != 0;
  struct statx stx = {};
  stx.stx_ino = kInoOfFirst + place;
  stx.stx_mode = S_IFDIR;
  stx.stx_nlink = 2;
  // By its row it is opened after that said that it is there.
  if (directory.found && !asks) return {Inlined(0), stx};
  absl::Status answer = Answer(directory, asks);
  if (answer.ok() && directory.gone && Either("no-links")) {
    directory.told_gone = true;
    stx.stx_nlink = 0;
  }
  if (answer.ok() && asks) directory.asked_again = true;
  return {Inlined(answer), stx};
}

// The full one, of a directory that is recorded. SettleStat is another proof's.
Raw<struct statx>
AttributesOf(Context &, Request &, const FileDescriptor &fd) __asm__(
    "_ZN4dcfs6StatFdERNS_7ContextERNS_7RequestERKN7bedrock14FileDescripto"
    "rE");
Raw<struct statx> AttributesOf(Context &, Request &, const FileDescriptor &fd) {
  size_t place = PlaceOf(fd);
  struct statx stx = {};
  stx.stx_ino = kInoOfFirst + place;
  stx.stx_mode = S_IFDIR;
  stx.stx_nlink = 2;
  return {Inlined(Answer(g_earlier.directories[place], false)), stx};
}
Raw<struct statx>
SettledStat(Context &, Request &, const FileDescriptor &fd, struct statx stx) __asm__(
    "_ZN4dcfs10SettleStatERNS_7ContextERNS_7RequestERKN7bedrock14"
    "FileDescriptorE5statx");
Raw<struct statx> SettledStat(Context &, Request &, const FileDescriptor &fd,
                              struct statx stx) {
  PlaceOf(fd);
  return {Inlined(0), stx};
}

// What a population of a directory may do (PopulateDirectory).
Raw<Populated> AnyPopulation(Context &, Request &, InodeId dir) __asm__(
    "_ZN4dcfs17PopulateDirectoryERNS_7ContextERNS_7RequestEl");
Raw<Populated> AnyPopulation(Context &, Request &, InodeId dir) {
  EarlierDirectory &directory = DirectoryOf(dir);
  Check(directory.suspect, "listed-before-it-is-suspect");
  Check(!directory.whole, "listed-twice");
  ++directory.populations;
  Populated populated = {.cached = true};
  // It asks the server, as the directory is suspect.
  absl::Status answer = Answer(directory, true);
  if (!answer.ok()) return {Inlined(answer), populated};
  // (Two parts are enough for a loop that ends at the first.)
  populated.waits = directory.populations == 1 && Either("waits");
  directory.whole = !populated.waits;
  return {Inlined(0), populated};
}

// The lookup of a name. That of the client's may be removed at any moment, also
// between its open and its statx, which then says ESTALE.
Raw<LookupResult>
AnyLookup(Context &, Request &, InodeId parent, std::string_view name) __asm__(
    "_ZN4dcfs16LookupOrPopulateERNS_7ContextERNS_7RequestElNSt3__117basic"
    "_string_viewIcNS4_11char_traitsIcEEEE");
Raw<LookupResult> AnyLookup(Context &, Request &, InodeId parent,
                            std::string_view name) {
  EarlierDirectory &directory = DirectoryOf(parent);
  Check(directory.whole, "asked-before-the-listing");
  Check(name == kClientsName, "a-programs-name-asked-for");
  directory.clients_asked = true;
  absl::Status answer = Answer(directory, true);
  // Chosen: no directory of the proof has it.
  constexpr InodeId kFoundId = 9;
  LookupResult found = {.kind = LookupResult::Kind::kFound, .id = kFoundId};
  if (answer.ok() && Either("client-removes-it")) {
    directory.clients_gone = true;
    return {Inlined(ErrnoToStatus(ESTALE, "")), found};
  }
  return {Inlined(answer), found};
}

// Whether the name goes back is its own proof (hidden_step_settle_at_start).
absl::Status SettleNameTakenBefore(Context &, Request &,
                                   HiddenFiles &hidden_files) {
  Check(g_earlier.taken && !g_earlier.settled, "settled-in-vain");
  const std::optional<HiddenFiles::Unreturned> &taken =
      hidden_files.unreturned();
  if (!taken.has_value()) {
    Check(false, "settled-in-vain");
    return absl::OkStatus();
  }
  Check(taken->name.directory == kEarlierIds[0] &&
            taken->name.name == kTakenName && taken->hidden_name == kDcfsName,
        "another-taken-name");
  if (Fails("settle")) return AnotherErrno();
  g_earlier.settled = true;
  hidden_files.Resume({});
  return absl::OkStatus();
}
// NOLINTEND(misc-use-internal-linkage)

namespace {

constexpr size_t kNameAt = offsetof(struct dirent64, d_name);
constexpr size_t kWord = sizeof(uint64_t);
constexpr size_t WordsOf(std::string_view name) {
  return (kNameAt + name.size() + kWord) / kWord;
}
// The records of "." and of one name, whatever its length: crux cannot follow a
// list of names that grows.
constexpr size_t kNameFrom = WordsOf(".");
constexpr size_t kMostWords =
    kNameFrom + std::max(WordsOf(kProgramsName), WordsOf(kDcfsName));
using Words = std::array<uint64_t, kMostWords>;

// The record of `name` (getdents64(2)), from word `at` on.
consteval void PutRecord(Words &words, size_t at, uint64_t ino,
                         std::string_view name) {
  constexpr size_t kReclenAt = offsetof(struct dirent64, d_reclen);
  constexpr size_t kTypeAt = offsetof(struct dirent64, d_type);
  auto put = [&](size_t byte, uint64_t value) {
    words.at(at + (byte / kWord)) |= value << (byte % kWord * CHAR_BIT);
  };
  words.at(at) = ino;
  put(kReclenAt, WordsOf(name) * kWord);
  put(kTypeAt, DT_REG);
  for (size_t i = 0; i < name.size(); ++i) {
    put(kNameAt + i, static_cast<unsigned char>(name[i]));
  }
}
consteval Words NamesWith(uint64_t ino, std::string_view name) {
  Words words = {};
  // Chosen: nothing reads the number of ".".
  constexpr uint64_t kInoOfDot = 50;
  PutRecord(words, 0, kInoOfDot, ".");
  PutRecord(words, kNameFrom, ino, name);
  return words;
}
// The number of the program's file. Chosen: another than the hidden ones'.
constexpr uint64_t kProgramsIno = 51;
// What a list with that file holds.
constexpr Words kWithPrograms = NamesWith(kProgramsIno, kProgramsName);
constexpr std::array<Words, kEarlierDirectories> kWithDcfs = {
    NamesWith(kHiddenIno, kDcfsName), NamesWith(kHiddenIno + 1, kDcfsName)};

std::span<const uint64_t> WordsIn(size_t place) {
  bool has_one = g_earlier.directories[place].has != Has::kNothing;
  std::span<const uint64_t> words = has_one ? kWithDcfs[place] : kWithPrograms;
  return words.first(kNameFrom + WordsOf(has_one ? kDcfsName : kProgramsName));
}

}  // namespace

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these too.
Raw<FileDescriptor>
OpenedName(DirFd dir, std::string_view name, int flags, mode_t) __asm__(
    "_ZN7bedrock13BackingOpenatENS_5DirFdENSt3__117basic_string_viewIcNS1_11ch"
    "ar_traitsIcEEEEij");
Raw<FileDescriptor> OpenedName(DirFd dir, std::string_view name, int flags,
                               mode_t) {
  size_t place = PlaceOf(*dir.descriptor());
  Check(name == kDcfsName, "openat-of-another-name");
  Check((flags & (O_PATH | O_NOFOLLOW)) == (O_PATH | O_NOFOLLOW),
        "openat-flags");
  return {ServerStatus("openat"),
          Descriptor(kNameFd + static_cast<int>(place))};
}

// The names come in one part, and the next call says that there are no more.
// What it writes is for AddPart to say: crux cannot follow the names through
// the buffer, which holds any bytes until then.
Raw<ssize_t>
PartOfNames(const FileDescriptor &fd, void *absl_nonnull, size_t count) __asm__(
    "_ZN7bedrock17BackingGetdents64ERKNS_14FileDescriptorEPvm");
Raw<ssize_t> PartOfNames(const FileDescriptor &fd, void *absl_nonnull,
                         size_t count) {
  size_t place = PlaceOf(fd);
  EarlierDirectory &directory = g_earlier.directories[place];
  Check(directory.asked_again, "believed-the-client");
  Check(!directory.all_read, "read-twice");
  ++directory.parts;
  size_t size = directory.parts == 1 ? WordsIn(place).size_bytes() : 0;
  Check(size <= count, "small-buffer");
  // Of the first part, a run of its own: a size that hangs on an answer makes
  // crux ask about each byte of each name.
  bool fails = directory.parts == 1 ? g_earlier.unreadable : Fails("getdents");
  if (fails && directory.parts == 1) g_earlier.failed = true;
  directory.all_read = size == 0 && !fails;
  return {fails ? Inlined(AnotherErrno()) : Inlined(0),
          static_cast<ssize_t>(size)};
}
// NOLINTEND(misc-use-internal-linkage)

// NOLINTNEXTLINE(performance-unnecessary-value-param): as it is declared.
void DirectoryNames::AddPart(std::vector<uint64_t> part) {
  size_t place = PlaceOf(fd());
  std::span<const uint64_t> read = WordsIn(place);
  Check(part.size() == read.size(), "another-size");
  std::vector<uint64_t> words(read.begin(), read.end());
  bytes_ += words.size() * sizeof(uint64_t);
  parts_.push_back(std::move(words));
}

// --- The notes, and what is kept of them ------------------------------------

// NOLINTBEGIN(readability-convert-member-functions-to-static): the classes are
// dcfs's own, which have them as members.
absl::StatusOr<HiddenNameNotes::Before> HiddenNameNotes::BeginRun(
    std::string_view) {
  return Before{.on_this_boot = g_earlier.on_this_boot};
}

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these too.
Raw<std::vector<LateObject>> NoLateObjects(
    HiddenNameNotes *absl_nonnull) __asm__("_ZN4dcfs15HiddenNameNotes4LateEv");
Raw<std::vector<LateObject>> NoLateObjects(HiddenNameNotes *absl_nonnull) {
  return {Inlined(0), {}};
}

Raw<std::vector<NotedDirectory>> AllNotes(
    HiddenNameNotes
        *absl_nonnull) __asm__("_ZN4dcfs15HiddenNameNotes11DirectoriesEv");
Raw<std::vector<NotedDirectory>> AllNotes(HiddenNameNotes *absl_nonnull) {
  Check(!g_earlier.taken || g_earlier.settled, "read-with-a-name-taken");
  std::vector<NotedDirectory> notes;
  notes.reserve(g_earlier.notes.size());
  for (const EarlierNote &note : g_earlier.notes) {
    notes.push_back(
        {.directory = HandleOfPlace(note.directory),
         .boot_id = std::string(note.this_boot ? kThisBoot : kAnotherBoot)});
  }
  return {ReadStatus("notes"), std::move(notes)};
}

Raw<std::optional<TakenName>> AnyTakenName(
    HiddenNameNotes *absl_nonnull) __asm__("_ZN4dcfs15HiddenNameNotes5TakenEv");
Raw<std::optional<TakenName>> AnyTakenName(HiddenNameNotes *absl_nonnull) {
  std::optional<TakenName> taken;
  if (g_earlier.taken) {
    taken = TakenName{.directory = HandleOfPlace(0),
                      .name = std::string(kTakenName),
                      .hidden_name = std::string(kDcfsName)};
  }
  return {ReadStatus("taken"), std::move(taken)};
}
// NOLINTEND(misc-use-internal-linkage)

absl::Status HiddenFiles::GiveBack() {
  Check(g_earlier.taken && !g_earlier.settled, "given-back-in-vain");
  Check(g_earlier.directories[0].told_gone, "taken-name-forgotten");
  if (Fails("give-back")) return DatabaseError();
  g_earlier.settled = true;
  return absl::OkStatus();
}

// The note goes only where nothing is left to find.
absl::Status HiddenNameNotes::Forget(const FileHandle &directory) {
  EarlierDirectory &noted = g_earlier.directories[PlaceOf(directory)];
  Check(noted.noted, "note-forgotten-twice");
  Check(noted.told_gone || noted.all_read, "note-forgotten-unread");
  Check(noted.gone || noted.has != Has::kHidden,
        "note-of-a-hidden-name-forgotten");
  if (Fails("forget")) return DatabaseError();
  noted.noted = false;
  return absl::OkStatus();
}

// Whether it is one: MakeHiddenName's proof (harness_hidden_names.cc) says that
// of the name, for the file and the directory that it is asked for.
bool IsHiddenName(const HiddenNameKey &, std::string_view name,
                  const HiddenNameFile &file) {
  size_t place = PlaceOf(file.directory);
  Check(
      file.ino == kHiddenIno + place &&
          file.handle.handle_type == kNamesHandleType + static_cast<int>(place),
      "file-of-another");
  Check(name == kDcfsName, "another-name");
  return g_earlier.directories[place].has == Has::kHidden;
}
bool HiddenFiles::Found(uint64_t ino, const NameInDirectory &name) {
  size_t place = PlaceOf(name.directory);
  Check(ino == kHiddenIno + place && name.name == kDcfsName,
        "another-hidden-name");
  g_earlier.directories[place].known = true;
  return true;
}
// A crash would leave what is recorded of them wrong.
absl::Status MarkHiddenNameFound(Context &, InodeId dir, uint64_t ino) {
  Check(ino == kHiddenIno + PlaceOf(dir), "another-hidden-name");
  if (Fails("mark-found")) return DatabaseError();
  g_earlier.directories[PlaceOf(dir)].marked = true;
  return absl::OkStatus();
}

void HiddenFiles::KeepPrior(const HiddenName &hidden) {
  EarlierDirectory &directory = DirectoryOf(hidden.name.directory);
  Check(directory.known && hidden.name.name == kDcfsName &&
            hidden.ino == kHiddenIno + PlaceOf(hidden.name.directory),
        "another-hidden-name");
  directory.prior = true;
}

void HiddenFiles::Suspect(const AnswerMark &mark, int64_t directory,
                          std::span<const int64_t> files) {
  Check(mark.Names(directory), "not-marked");
  Check(files.empty(), "files-suspected");
  DirectoryOf(directory).suspect = true;
}
AnswerMark HiddenFiles::MarkSuspected(ChangeClock &answers,
                                      int64_t directory) const {
  return {answers, directory};
}
std::vector<int64_t> HiddenFiles::EndSuspicion(const AnswerMark &mark,
                                               int64_t directory) {
  Check(mark.Names(directory), "not-marked");
  EarlierDirectory &suspected = DirectoryOf(directory);
  Check(suspected.told_gone, "suspicion-ended-though-there");
  suspected.suspect = false;
  return {};
}
bool HiddenFiles::IsSuspect(int64_t id) const {
  return DirectoryOf(id).suspect;
}
// NOLINTEND(readability-convert-member-functions-to-static)

// --- The cache --------------------------------------------------------------

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these too.
absl::Status
AnyTransaction(sqlite3::Connection &, absl::FunctionRef<absl::Status()> body, sqlite3::Durability) __asm__(
    "_ZN7bedrock7sqlite310Connection11TransactionEN4absl12lts_2026081711"
    "FunctionRefIFNS3_6StatusEvEEENS0_10DurabilityE");
absl::Status AnyTransaction(sqlite3::Connection &,
                            absl::FunctionRef<absl::Status()> body,
                            sqlite3::Durability) {
  Check(!g_earlier.in_transaction, "nested");
  g_earlier.in_transaction = true;
  absl::Status status = body();
  g_earlier.in_transaction = false;
  if (status.ok() && Fails("commit")) return DatabaseError();
  return status;
}

Raw<std::vector<DirtyRow>>
DirtyDirectories(Context &, const DirtyStretch &stretch, DirtyKind kind) __asm__(
    "_ZN4dcfs9NextDirtyERNS_7ContextERKNS_12DirtyStretchENS_9DirtyKindE");
Raw<std::vector<DirtyRow>> DirtyDirectories(Context &,
                                            const DirtyStretch &stretch,
                                            DirtyKind kind) {
  Check(kind == DirtyKind::kDirectories && stretch.after == 0 &&
            stretch.last > kEarlierIds[1],
        "not-all-the-directories");
  std::vector<DirtyRow> dirty;
  // Not to grow: crux cannot copy the padding of a row.
  dirty.reserve(g_earlier.dirty.size());
  for (const EarlierDirty &row : g_earlier.dirty) {
    dirty.push_back({.id = kEarlierIds[row.directory],
                     .mode = S_IFDIR,
                     .reason = row.reason});
  }
  return {ReadStatus("dirty"), std::move(dirty)};
}

Raw<std::vector<UnknownRow>>
UnknownNames(Context &, InodeId dir, int64_t cursor, int64_t limit, ListingOf) __asm__(
    "_ZN4dcfs15ListUnknownRowsERNS_7ContextElllNS_9ListingOfE");
Raw<std::vector<UnknownRow>> UnknownNames(Context &, InodeId dir,
                                          int64_t cursor, int64_t limit,
                                          ListingOf of) {
  EarlierDirectory &directory = DirectoryOf(dir);
  Check(directory.whole, "asked-before-the-listing");
  Check(cursor == 0 && limit > 2 && of == ListingOf::kObjects,
        "not-all-the-names");
  directory.unknown_listed = true;
  std::vector<UnknownRow> unknown;
  unknown.reserve(2);
  unknown.push_back({.cursor = 1, .name = std::string(kProgramsName)});
  unknown.push_back({.cursor = 2, .name = std::string(kClientsName)});
  return {ReadStatus("unknown-rows"), std::move(unknown)};
}

Raw<AttrAndHandle> AnyRow(Context &, InodeId id) __asm__(
    "_ZN4dcfs16GetAttrAndHandleERNS_7ContextEl");
Raw<AttrAndHandle> AnyRow(Context &, InodeId id) {
  size_t place = PlaceOf(id);
  Check(g_earlier.directories[place].found, "listed-though-not-found");
  AttrAndHandle row;
  // No birth time and no times: the bytes behind that are any, not unset.
  CrucibleHavocMemory(&row.attr.btime, sizeof(row.attr.btime));
  CrucibleHavocMemory(&row.attr.times, sizeof(row.attr.times));
  std::construct_at(&row.attr.btime);
  std::construct_at(&row.attr.times);
  row.attr.valid = true;
  row.attr.backing_ino = kInoOfFirst + place;
  row.attr.st.st_mode = S_IFDIR;
  row.handle = HandleOfPlace(place);
  return {ReadStatus("get-row"), std::move(row)};
}
absl::Status ReconcileAttrs(Context &, CacheFill, InodeId id,
                            const CachedAttr &, const struct statx &) {
  PlaceOf(id);
  return absl::OkStatus();
}
std::optional<absl::Time> KnownBtime(const struct statx &) {
  return std::nullopt;
}
struct timespec BtimeOrZero(std::optional<absl::Time>) { return {}; }
struct timespec BtimeOrZero(const CachedAttr &) { return {}; }

Raw<CachedAttr> RootsRow(Context &,
                         InodeId id) __asm__("_ZN4dcfs7GetAttrERNS_7ContextEl");
Raw<CachedAttr> RootsRow(Context &, InodeId id) {
  Check(id == kRootInode, "attributes-of-another");
  CachedAttr attr;
  CrucibleHavocMemory(&attr.btime, sizeof(attr.btime));
  CrucibleHavocMemory(&attr.times, sizeof(attr.times));
  std::construct_at(&attr.btime);
  std::construct_at(&attr.times);
  attr.backing_ino = kRootIno;
  return {ReadStatus("get-root"), attr};
}

// That the row is the directory's is parent_of's to prove, whose code this is.
Raw<UpsertResult>
RowOf(Context &, CacheFill, const FileHandle &handle, const struct statx &stx, uint64_t, StatOnDisk, Born) __asm__(
    "_ZN4dcfs11UpsertInodeERNS_7ContextENS_9CacheFillERKNS_"
    "10FileHandleERK5statxmNS_10StatOnDiskENS_4BornE");
Raw<UpsertResult> RowOf(Context &, CacheFill, const FileHandle &handle,
                        const struct statx &stx, uint64_t, StatOnDisk, Born) {
  size_t place = PlaceOf(handle);
  Check(stx.stx_ino == kInoOfFirst + place, "row-of-another");
  g_earlier.directories[place].found = true;
  return {ReadStatus("upsert"), UpsertResult{.id = kEarlierIds[place],
                                             .fuse_gen = 1,
                                             .created = Either("made")}};
}
// NOLINTEND(misc-use-internal-linkage)
CacheFill BeginFill(const Context &) { return {.seq = 1}; }
bool CanFill(const Context &, CacheFill, InodeId) { return true; }
bool MayStoreUnseen(const Context &, InodeId, mode_t) { return false; }
bool StatxTimesAreTimes(const struct statx &) { return true; }
absl::Status MarkAttrsUnknown(Context &, InodeId) { return absl::OkStatus(); }
absl::Status MarkDirty(Context &, std::span<const InodeId>, DirtyNeeds) {
  if (Fails("mark-dirty")) return DatabaseError();
  return absl::OkStatus();
}
absl::Status EnsureDirectory(Context &, InodeId) {
  if (Fails("ensure-directory")) return DatabaseError();
  return absl::OkStatus();
}

}  // namespace dcfs
