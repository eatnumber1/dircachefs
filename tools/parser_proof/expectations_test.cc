// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The expectations of expectations.h, which the crux-llvm proofs check up to a
// bound, run natively for each opcode and shape on a message of every byte of
// every field distinct, and on messages that must be refused with EIO (a byte
// short or long, a wrong `len`, an extension, the wrong state, a count that
// overruns, a second NUL), from exact-size heap blocks, so that a sanitizer
// sees a read past the message. What the proofs' stubs hide (a refusal's text
// and errno, `memchr`), their bounds (names and payloads over 255 bytes, more
// than 4 forgets) and the builds they skip (sanitizers, coverage, arm64) are
// left to this.
#include "tools/parser_proof/expectations.h"

#include <linux/fuse.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "dcfs/fuse_init_policy.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/init_choice.h"
#include "gtest/gtest.h"
#include "tools/fuse_extract/decoder_reference.h"

namespace dcfs {
namespace {

// What a message of one run holds beyond the row: how many items its payload
// counts and how long its names are.
struct Size {
  size_t payload_items;
  size_t name_length;
  // The byte every byte of a struct is, instead of distinct ones: all ones
  // set every flag, zero none (a flag's branch is taken both ways).
  std::optional<uint8_t> fill = std::nullopt;
};

// Distinct bytes, none of them zero, counting up and wrapping.
class Bytes {
 public:
  uint8_t Next() {
    next_ = next_ == kLast ? kFirst : static_cast<uint8_t>(next_ + 1);
    return next_;
  }

 private:
  static constexpr uint8_t kFirst = 0x11;
  static constexpr uint8_t kLast = 0xf7;
  uint8_t next_ = kFirst - 1;
};

// The arguments the row says: its structs of distinct bytes, a name of
// `size.name_length` bytes and a NUL for each string, and for a payload as many
// items as `size.payload_items`, which the struct before it counts.
std::string Arguments(std::span<const RowItem> row, const Size &size) {
  Bytes bytes;
  std::string args;
  char letter = 'a';
  for (const RowItem &item : row) {
    if (item.kind == RowItemKind::kStruct) {
      for (size_t i = 0; i < item.size; ++i) {
        args.push_back(static_cast<char>(size.fill.value_or(bytes.Next())));
      }
    } else if (item.kind == RowItemKind::kString) {
      args.append(size.name_length, letter++);
      args.push_back('\0');
    } else if (item.kind == RowItemKind::kPayload) {
      uint32_t count = static_cast<uint32_t>(size.payload_items);
      Store(std::span<char>(args).subspan(item.count_at), count);
      for (size_t i = 0; i < size.payload_items * item.size; ++i) {
        args.push_back(static_cast<char>(bytes.Next()));
      }
    }
  }
  return args;
}

// What is sent: `args` after a header, and what the header says of them.
struct Send {
  std::string args;
  int len_delta = 0;            // added to the header's `len`
  uint16_t extension = 0;       // its `total_extlen`
  bool opposite_state = false;  // the state that takes no such opcode
};

// The decoder's answer to a message, and the exact-size block it was read from
// (the decoded request points into it).
struct Run {
  std::unique_ptr<char[]> absl_nullable block;
  size_t size = 0;
  absl::StatusOr<DecodedRequest> decoded = InternalErrorBuilder() << "not run";
  std::span<const char> Message() const { return SpanOf(block.get(), size); }
};

constexpr size_t kShortName = 6;    // a name's length in a message
constexpr size_t kLongName = 300;   // over the 255 the proofs bound
constexpr size_t kFewBytes = 5;     // a payload's length in a message
constexpr size_t kManyBytes = 300;  // over the 255 the proofs bound
constexpr size_t kFewForgets = 3;
constexpr size_t kManyForgets = 6;  // over the 4 the proofs bound
constexpr size_t kLongTail = 9;     // bytes after the last part
constexpr uint8_t kAllOnes = 0xff;
constexpr uint8_t kAllZeros = 0x00;

// Header fields that differ from each other, so that one read from another's
// place shows.
constexpr uint64_t kUnique = 0x0102030405060708;
constexpr uint64_t kNodeId = 0x1112131415161718;
constexpr uint32_t kUid = 0x21222324;
constexpr uint32_t kGid = 0x31323334;
constexpr uint32_t kPid = 0x41424344;

// `send` of `opcode`, decoded from a block of exactly its size.
Run Decoded(uint32_t opcode, const Send &send) {
  fuse_in_header header = {};
  header.len = static_cast<uint32_t>(kHeader + send.args.size() +
                                     static_cast<size_t>(send.len_delta));
  header.opcode = opcode;
  header.unique = kUnique;
  header.nodeid = kNodeId;
  header.uid = kUid;
  header.gid = kGid;
  header.pid = kPid;
  header.total_extlen = send.extension;
  std::string message(reinterpret_cast<const char *>(&header), kHeader);
  message += send.args;
  Run run;
  run.size = message.size();
  run.block = std::make_unique<char[]>(run.size);
  std::ranges::copy(message, run.block.get());
  bool initialized = (opcode == FUSE_INIT) == send.opposite_state;
  run.decoded = DecodeDeviceMessage(
      run.Message(),
      initialized ? SessionState::kInitialized : SessionState::kAwaitingInit);
  return run;
}

// A refusal is dcfs's own, and a caller sees EIO.
void ExpectRefusedWithEio(const absl::StatusOr<DecodedRequest> &decoded,
                          const std::string &what) {
  EXPECT_FALSE(decoded.ok()) << what;
  EXPECT_EQ(StatusToErrno(decoded.status()), EIO) << what;
  EXPECT_TRUE(ProducedByDcfs(decoded.status())) << what;
}

// `send` of `opcode` against the table's row: accepted exactly when the header
// lets it through and the row places the arguments; if accepted, every field
// is what the message holds, else it is refused with EIO.
template <uint32_t op>
void Probe(const Send &send, const std::string &what) {
  constexpr std::span<const RowItem> kRow = Row(op);
  RowShape shape;
  for (const RowItem &item : kRow) shape.items.push_back(item);
  Run run = Decoded(op, send);
  const absl::StatusOr<DecodedRequest> &decoded = run.decoded;
  std::optional<RowLayout> layout = PlaceInRow(shape, send.args);
  bool header_ok =
      send.len_delta == 0 && send.extension == 0 && !send.opposite_state;
  std::string label = absl::StrCat(what, " of ", op);
  if (!(header_ok && layout.has_value())) {
    ExpectRefusedWithEio(decoded, label);
    return;
  }
  ASSERT_TRUE(decoded.ok()) << label << ": " << decoded.status();
  auto check = [&label](bool condition, std::string_view field) {
    EXPECT_TRUE(condition) << label << ": " << field;
  };
  CheckHeaderWith(check, decoded->header, run.Message());
  CheckFields<op>(check, decoded->body, run.Message().subspan(kHeader),
                  *layout);
}

// A name with a second NUL, and bytes after the first, a NUL inside a name, and
// an empty name: the first NUL ends a name and what follows is the next
// item's. The name's place is the row's (a struct's bytes may hold a zero).
template <uint32_t op>
void ProbeNames(size_t items) {
  constexpr std::span<const RowItem> kRow = Row(op);
  std::string args =
      Arguments(kRow, {.payload_items = items, .name_length = kShortName});
  RowShape shape;
  for (const RowItem &item : kRow) shape.items.push_back(item);
  std::optional<RowLayout> layout = PlaceInRow(shape, args);
  if (!layout.has_value()) {
    ADD_FAILURE() << "the message of " << op << " is not in its row";
    return;
  }
  size_t at = 0;
  while (kRow[at].kind != RowItemKind::kString) ++at;
  RowPart name = layout->at(at);
  ASSERT_GE(name.size, size_t{2});
  size_t first_nul = name.offset + name.size;
  EXPECT_EQ(args[first_nul], '\0');
  std::string second = args;
  second.insert(first_nul + 1, 1, '\0');
  Probe<op>({second}, "a second NUL after the first");
  std::string inside = args;
  inside[name.offset + 1] = '\0';
  Probe<op>({inside}, "a NUL inside the name");
  std::string empty = args;
  empty.erase(name.offset, name.size);
  Probe<op>({empty}, "an empty name");
}

// The count of the payload one more than the payload holds.
template <uint32_t op>
void ProbeCountOverrun(size_t items) {
  constexpr std::span<const RowItem> kRow = Row(op);
  std::string args =
      Arguments(kRow, {.payload_items = items, .name_length = kShortName});
  for (const RowItem &item : kRow) {
    if (item.kind == RowItemKind::kPayload) {
      Store(std::span<char>(args).subspan(item.count_at),
            static_cast<uint32_t>(items) + 1);
    }
  }
  Probe<op>({args}, "a count one too many");
}

// Each bit of a SETATTR's `valid` alone: each change, and FATTR_FH, without
// the others.
template <uint32_t op>
void ProbeEachValidBit(size_t items) {
  constexpr std::span<const RowItem> kRow = Row(op);
  for (int bit = 0; bit < std::numeric_limits<uint32_t>::digits; ++bit) {
    // The other fields keep their distinct bytes, so that a field read from
    // another's place (fh from lock_owner) shows with its bit set.
    std::string args =
        Arguments(kRow, {.payload_items = items, .name_length = kShortName});
    Store(std::span<char>(args).subspan(offsetof(fuse_setattr_in, valid)),
          uint32_t{1} << bit);
    Probe<op>({args}, "one bit of valid");
  }
}

// An INIT with FUSE_INIT_EXT among distinct bytes: flags2 joined to flags, and
// each read from its own place.
template <uint32_t op>
void ProbeInitExt(size_t items) {
  constexpr std::span<const RowItem> kRow = Row(op);
  std::string args =
      Arguments(kRow, {.payload_items = items, .name_length = kShortName});
  fuse_init_in in = Load<fuse_init_in>(std::span<const char>(args));
  in.flags |= FUSE_INIT_EXT;
  Store(std::span<char>(args), in);
  Probe<op>({args}, "INIT_EXT among distinct bytes");
}

template <uint32_t op>
void RunOp() {
  constexpr std::span<const RowItem> kRow = Row(op);
  bool has_string = false;
  bool has_payload = false;
  for (const RowItem &item : kRow) {
    has_string = has_string || item.kind == RowItemKind::kString;
    has_payload = has_payload || item.kind == RowItemKind::kPayload;
  }
  // The shape's own message, and the same with the kinds beyond what the
  // proofs bound: a name of 300 bytes, a payload of 300 bytes or 6 forgets.
  bool forgets = op == FUSE_BATCH_FORGET;
  size_t few = forgets ? kFewForgets : kFewBytes;
  size_t many = forgets ? kManyForgets : kManyBytes;
  std::string exact =
      Arguments(kRow, {.payload_items = few, .name_length = kShortName});
  Probe<op>({exact}, "the message");
  if (has_string) {
    Probe<op>(
        {Arguments(kRow, {.payload_items = few, .name_length = kLongName})},
        "a long name");
  }
  if (has_payload) {
    Probe<op>(
        {Arguments(kRow, {.payload_items = many, .name_length = kShortName})},
        "a long payload");
  }
  // The structs all ones and all zeros: every flag set, and none.
  for (uint8_t fill : {kAllOnes, kAllZeros}) {
    Probe<op>({Arguments(kRow, {.payload_items = few,
                                .name_length = kShortName,
                                .fill = fill})},
              "a struct of one byte");
  }
  // Refused: every prefix of the message, a byte long, a wrong len either
  // way, an extension, the other state.
  for (size_t length = 0; length < exact.size(); ++length) {
    Probe<op>({exact.substr(0, length)}, "a prefix");
  }
  Probe<op>({exact + "x"}, "a byte long");
  Probe<op>({exact + std::string(kLongTail, 'y')}, "more bytes long");
  Probe<op>({.args = exact, .len_delta = +1}, "len too long");
  Probe<op>({.args = exact, .len_delta = -1}, "len too short");
  Probe<op>({.args = exact, .extension = 1}, "an extension");
  Probe<op>({.args = exact, .opposite_state = true}, "the other state");
  if (has_string) ProbeNames<op>(few);
  if (has_payload) {
    ProbeCountOverrun<op>(few);
    // No payload: the count 0.
    Probe<op>(
        {Arguments(kRow, {.payload_items = 0, .name_length = kShortName})},
        "no payload");
  }
  if constexpr (op == FUSE_SETATTR) ProbeEachValidBit<op>(few);
  if constexpr (op == FUSE_INIT) ProbeInitExt<op>(few);
  // A message shorter than its header.
  {
    std::string message(kHeader - 1, '\0');
    auto block = std::make_unique<char[]>(message.size());
    absl::StatusOr<DecodedRequest> decoded = DecodeDeviceMessage(
        SpanOf(block.get(), message.size()), SessionState::kInitialized);
    ExpectRefusedWithEio(decoded, "a header cut short");
  }
}

template <uint32_t... ops>
void RunAll(std::integer_sequence<uint32_t, ops...>) {
  (RunOp<ops>(), ...);
}

TEST(ExpectationsTest,
     EveryOpcodeAndShapeIsDecodedAsTheTableSaysAndRefusalsAreEio) {
  RunAll(std::integer_sequence<
         uint32_t, FUSE_INIT, FUSE_DESTROY, FUSE_FORGET, FUSE_INTERRUPT,
         FUSE_GETATTR, FUSE_SETATTR, FUSE_READLINK, FUSE_STATFS, FUSE_ACCESS,
         FUSE_LOOKUP, FUSE_UNLINK, FUSE_RMDIR, FUSE_REMOVEXATTR, FUSE_SYMLINK,
         FUSE_MKNOD, FUSE_MKDIR, FUSE_RENAME, FUSE_RENAME2, FUSE_LINK,
         FUSE_CREATE, FUSE_TMPFILE, FUSE_OPEN, FUSE_OPENDIR, FUSE_READ,
         FUSE_READDIR, FUSE_READDIRPLUS, FUSE_RELEASE, FUSE_RELEASEDIR,
         FUSE_FSYNC, FUSE_FSYNCDIR, FUSE_FLUSH, FUSE_WRITE, FUSE_IOCTL,
         FUSE_FALLOCATE, FUSE_LSEEK, FUSE_COPY_FILE_RANGE,
         FUSE_COPY_FILE_RANGE_64, FUSE_GETXATTR, FUSE_LISTXATTR, FUSE_SETXATTR,
         FUSE_BATCH_FORGET>{});
}

// Whether the decoder reads the arguments of `opcode`: any answer but
// UnsupportedRequest to a header alone or to a header and a NUL.
bool Serves(uint32_t opcode) {
  for (size_t extra : {size_t{0}, size_t{1}}) {
    Send send{.args = std::string(extra, '\0')};
    Run run = Decoded(opcode, send);
    if (!run.decoded.ok() ||
        !std::holds_alternative<UnsupportedRequest>(run.decoded->body)) {
      return true;
    }
  }
  return false;
}

// The INIT flags dcfs grants a kernel that offers every one.
uint64_t Granted() {
  constexpr uint32_t kPageSize = 4096;
  absl::StatusOr<InitChoice> choice = ChooseInit(
      {.major = kFuseProtocolMajor,
       .minor = kFuseProtocolMinor,
       .flags = ~uint64_t{0}},
      /*max_backing_stack_depth=*/0, kPageSize, SymlinkRereads::kKernel);
  EXPECT_TRUE(choice.ok());
  return choice.ok() ? choice->grants.flags() : 0;
}

// A field no request holds (`dropped_` in NameEveryField, and the flag words'
// other bits) is dropped for a reason, and some reasons rest on an INIT flag
// dcfs does not grant: lock_owner of READ, READDIR, READDIRPLUS, WRITE and
// SETATTR goes with FUSE_POSIX_LOCKS, RELEASEDIR's lock_owner and flags with
// FUSE_FLOCK_LOCKS, and OPEN's and OPENDIR's open_flags with
// FUSE_ATOMIC_O_TRUNC. Should one be granted, the field would matter.
TEST(ExpectationsTest, TheReasonsOfTheFieldsLeftOutHold) {
  uint64_t granted = Granted();
  EXPECT_NE(granted, 0u);
  for (uint64_t flag : {uint64_t{FUSE_POSIX_LOCKS}, uint64_t{FUSE_FLOCK_LOCKS},
                        uint64_t{FUSE_ATOMIC_O_TRUNC}}) {
    EXPECT_EQ(granted & flag, 0u) << flag;
  }
}

// An opcode the decoder serves that the test above does not run is a gap.
TEST(ExpectationsTest, NoServedOpcodeIsLeftOut) {
  constexpr std::array<uint32_t, 41> kRun = {FUSE_INIT,
                                             FUSE_DESTROY,
                                             FUSE_FORGET,
                                             FUSE_INTERRUPT,
                                             FUSE_GETATTR,
                                             FUSE_SETATTR,
                                             FUSE_READLINK,
                                             FUSE_STATFS,
                                             FUSE_ACCESS,
                                             FUSE_LOOKUP,
                                             FUSE_UNLINK,
                                             FUSE_RMDIR,
                                             FUSE_REMOVEXATTR,
                                             FUSE_SYMLINK,
                                             FUSE_MKNOD,
                                             FUSE_MKDIR,
                                             FUSE_RENAME,
                                             FUSE_RENAME2,
                                             FUSE_LINK,
                                             FUSE_CREATE,
                                             FUSE_TMPFILE,
                                             FUSE_OPEN,
                                             FUSE_OPENDIR,
                                             FUSE_READ,
                                             FUSE_READDIR,
                                             FUSE_READDIRPLUS,
                                             FUSE_RELEASE,
                                             FUSE_RELEASEDIR,
                                             FUSE_FSYNC,
                                             FUSE_FSYNCDIR,
                                             FUSE_FLUSH,
                                             FUSE_WRITE,
                                             FUSE_IOCTL,
                                             FUSE_FALLOCATE,
                                             FUSE_LSEEK,
                                             FUSE_COPY_FILE_RANGE,
                                             FUSE_COPY_FILE_RANGE_64,
                                             FUSE_GETXATTR,
                                             FUSE_LISTXATTR,
                                             FUSE_SETXATTR,
                                             FUSE_BATCH_FORGET};
  constexpr uint32_t kProbed = 4096;
  size_t served = 0;
  for (uint32_t opcode = 0; opcode < kProbed; ++opcode) {
    bool run = std::ranges::find(kRun, opcode) != kRun.end();
    EXPECT_EQ(Serves(opcode), run) << opcode;
    served += Serves(opcode) ? 1 : 0;
  }
  EXPECT_EQ(served, kRun.size());
}

}  // namespace
}  // namespace dcfs
