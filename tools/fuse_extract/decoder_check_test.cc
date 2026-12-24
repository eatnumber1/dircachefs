// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// dcfs's FUSE request decoders and reply encoders (dcfs/fuse_wire.{h,cc}),
// set against the table the Linux kernel's own source gives
// (tools/fuse_extract/table.txt). The decoders stay hand-written; this test
// is the check that they say what the table says, for every op the table
// has a derived row for.

// WHAT "CHECKED" MEANS. table.txt says that while some rows name no op (the
// `rows naming no opcode: C` of its `incomplete opcodes` rows, above 0 on
// every kernel) no op's rows may be called complete. So an op checked here
// agrees with every DERIVED shape of it, on all three pinned kernels, not
// with every shape the kernel can send: a shape the extractor did not derive
// is not compared. An op is checked fully, and need not be listed, when on
// every pinned kernel that has it in its enum the table has a derived row for
// it and no refusal or hand-built request names it. An op checked only
// against some of its rows is also listed in decoder_unchecked.txt as `partly`;
// an op with no row is only listed. Every expectation below must have been
// compared with an accepted message, and the file's reasons must match the
// rows, or the test fails.

// NO SILENT GAPS. Every op the decoder serves (any opcode that is not
// answered ENOSYS) is checked fully or named in decoder_unchecked.txt with
// its reason. A served op in neither fails; so does a listed op that is not
// served or is checked fully, so the file only shrinks.

// THE COMPARISON. For each op with derived rows the test forges every
// message of a finite set (below) and asks both the real decoder
// (DecodeDeviceMessage) and the reference reading of the table
// (decoder_reference.h, which shares no code with fuse_wire.cc) whether it
// fits. The two must agree on accept or refuse. When both accept, the
// decoded request must hold, for each part the reference places, what the
// UAPI struct at that place holds (a struct's fields) or lie at that place
// (a string's view into the message). The bytes of a struct are all distinct,
// so a field read from the wrong offset, or the wrong width, shows up as the
// wrong value. Not every field is held: LeftOutFields is the one list of those
// the decoded form drops, bit by bit, each with the reason, and the test fails
// when a bit of a struct is neither compared nor listed. Of the strings only
// TMPFILE's name is dropped (CheckTmpfile).
//
// THE MESSAGES. A decoder is a few ArgReader reads, each of which looks at
// one thing: a struct (Struct, LastStruct) at whether its size is left, a
// string (Name) at where the first NUL of what is left lies, the end (End)
// at whether anything is left. So a message matters only by its length
// against the struct sizes and by where the first NUL after them lies and
// what follows. The set holds every length from 0 to twice the struct sizes
// plus 16, and after a full struct part every string of 0 to kMaxRegion
// bytes over {NUL, not NUL}, all 2^n of each length n. That covers every
// accept-or-refuse path of the decoders (the design note,
// kernel-as-fuse-specification-2026-12-21.md, argues it). Branch coverage
// says nothing about VALUES, so it is not the argument for them (below).

// VALUES. Struct bytes start at each of kStarts and count up, so no two
// fields hold the same byte. Where a decoder computes with a field, only some
// values show it, so each such field is set to those (ValueCase): a flag
// word to none, each bit alone and all (every bit is asserted seen set and
// clear), an offset's sign, COPY_FILE_RANGE's length around the clamp. Whole
// structs of 0x00, 0x7f, 0x80 and 0xff are tried too. A decoder that gains a
// check on a value that no ValueCase names is not caught by this test.

// NOT INDEPENDENT. The table gives a struct's size, not its type or fields: the
// UAPI struct an op reads is the hand-written Check's, and its field offsets
// come from the same <linux/fuse.h> the decoder includes. What is independent
// is the table's sizes, strings and tail rule, which the reference reads.

// COUNTED PAYLOADS. The rows of SETXATTR, WRITE and IOCTL say which field of
// the struct counts the payload (`bytes[len == arg0.STRUCT.FIELD]`), so every
// string of up to kMaxRegion bytes is tried with every count around its length,
// and with the counts at which a sum in 32 bits or a signed size wraps. An
// IOCTL whose guard says that field is 0 has the struct alone: a payload of no
// bytes. BATCH_FORGET's counts structs (`FIELD*N`), and lists of a few are
// tried, each a byte shorter and longer too, with the counts around theirs and
// those at which the product in 32 bits wraps. `eq[var]` names no field, the
// reference refuses it, and a derived row that gains one fails this test rather
// than pass unchecked. A counted item in a reply (GETXATTR, LISTXATTR, READ,
// READDIR, READDIRPLUS) is the most the reply may hold: the size decoded is
// that field, and that a handler replies no more is not this test's. An
// `any[text]` item says nothing of the reply's size, so READLINK's and an
// IOCTL's are not checked (TheRepliesWhoseSizeIsNotCheckedAreTheseAlone).

// REQUESTS THAT ARE NONE. RELEASE's object is in the memory an OPEN's reply was
// put in, and whoever drops the last reference to the file sends it: that the
// release filled it first is the kernel's counting, which the table does not
// take for granted. Its rows `opcode=0` and
// `opcode=any[fuse_open_out.open_flags]` are of the object as it was made or
// with that reply in it. The opcode is then 0 or what dcfs's own OPEN reply
// says there, and the decoder must answer each of those with ENOSYS, whatever
// follows (AnObjectSentUnfilledIsNoOpDcfsServes).

// KERNELS AND GUARDS. The rows of every pinned kernel are compared, with one
// shape for each op: two shapes of one op, on one kernel or two, fail the
// test (a size-0 item, `fuse_zero_header`, is nothing on the wire and is
// dropped). A row's `compat=adjusted` stage rewrites a request only below the
// minors the kernel's `compat minor < ...` row lists; dcfs replies
// kFuseProtocolMinor in INIT (dcfs/fuse_wire.h), which must be at or above
// all of them. A row whose guard is `opaque` is a shape the kernel may send.
// `fuse_conn.setxattr_ext` is resolved against what ChooseInit grants a kernel
// that offers every flag, and `fuse_conn.minor < N` against the minor it
// replies: a shape that needs a flag dcfs does not grant, or an older minor, is
// not compared, and the decoder must refuse it. A row with another guard fails
// the test.

// NOTHING SKIPPED. A row with a flag that changes how arguments are copied
// where the row has no such argument (ReadFlags), a reply of a string, a
// line of table.txt of no kind its grammar has, and an op whose parsed derived
// rows are not as many as its op row counts, each fail the test.

// REPLIES. For an op whose derived row gives a reply size, the encoder dcfs
// replies with has exactly that size (a compile-time constant of its return
// type, compared with the row here). An op whose reply is no body (`out=-`)
// is answered with a header alone by dcfs/fuse_request.cc, which this test
// does not read. Whether a request waits for a reply at all (`noreply`) is what
// AwaitsReply says of its op.
#include <linux/fuse.h>
#include <sys/stat.h>
#include <sys/statvfs.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <iterator>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "absl/time/time.h"
#include "dcfs/fuse_init_policy.h"
#include "dcfs/fuse_wire.h"
#include "dcfs/span_of.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest-spi.h"
#include "gtest/gtest.h"
#include "tools/fuse_extract/decoder_reference.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

using Layout = RowLayout;
using Part = RowPart;
using Shape = RowShape;

// The longest string, in bytes, after the struct part of a message; every
// string of up to this length over {NUL, not NUL} is tried.
constexpr size_t kMaxRegion = 8;
// The first byte of each run of distinct struct bytes.
constexpr std::array<uint8_t, 6> kStarts = {1, 2, 7, 0x40, 0x41, 0x80};
// The bytes a whole struct is also tried filled with: all bits clear, the
// largest positive byte, the sign bit, all bits set.
constexpr std::array<uint8_t, 4> kUniformBytes = {0x00, 0x7f, 0x80, 0xff};
// A name of one byte and its NUL, which ends the messages of a shape with a
// string.
constexpr std::string_view kNameTail("a\0", 2);
// The clamp of a narrow COPY_FILE_RANGE's length, spelled out here (a page
// short of 4 GiB) so that a wrong kNarrowCopyLimit in dcfs/fuse_wire.h shows.
constexpr uint64_t kClampOfANarrowCopy = 0xfffff000;
// Past every opcode of the pinned kernels' enums, for the search for the
// opcodes the decoder serves.
constexpr uint32_t kProbedOpcodes = 100;
// The words an `op` row of the table starts with: kernel, `op`, value, name.
constexpr size_t kOpValueWord = 2;
constexpr size_t kOpNameWord = 3;
constexpr size_t kOpRowWords = kOpNameWord + 1;
// A message's unique, which no decoder reads.
constexpr uint64_t kUnique = 0x1122334455667788;
// The bytes past the sum of the struct sizes, twice over, that a message of a
// struct-only shape grows by.
constexpr size_t kGrowth = 16;
// The failures of one op that are reported, so a broken decoder does not
// print thousands.
constexpr size_t kMaxReported = 5;
// The kernels the table is derived for: 6.12, 6.18 and 7.3.
constexpr size_t kPinnedKernels = 3;

// ---- The table, read by this file's own few lines ----

struct Counts {
  int derived = 0;
  int refused = 0;
  int hand_built = 0;

  bool Complete() const {
    return derived > 0 && refused == 0 && hand_built == 0;
  }
};

// A shape the table gives an op.
struct DerivedRow {
  std::string kernel;
  Shape in;
  size_t out_bytes = 0;  // of all the reply's structs; 0 for `-`
  // The reply's payload: the most it may hold is a field of the request.
  std::optional<RowItem> out_payload = std::nullopt;
  bool out_exact = false;   // the payload must be as long as it may be
  bool out_short = false;   // the reply's struct may be cut short
  bool out_unsaid = false;  // the row does not say the reply's size
  bool noreply = false;     // nobody waits for a reply
  // Sent only to a daemon whose INIT reply has an older minor than dcfs's.
  bool older_minor = false;
  // The payload that a field of the first struct counts, which is 0: the row
  // has no item for it.
  std::optional<RowItem> no_bytes = std::nullopt;
  // The INIT flags without one of which the kernel does not send this shape;
  // 0 when it may always. `without` is the same of a shape sent only where a
  // flag is not granted.
  uint64_t needs = 0;
  uint64_t without = 0;
};

struct Op {
  uint32_t value = 0;
  absl::btree_map<std::string, Counts> kernels;  // the kernels that have it
  std::vector<DerivedRow> rows;
};

struct Table {
  absl::btree_map<std::string, Op> ops;  // by name, without `FUSE_`
  // Of each row of an object that was sent before a request was made of it, its
  // kernel and what its opcode is: `0[never stored]`, `any[STRUCT.FIELD]`.
  std::vector<std::pair<std::string, std::string>> unfilled;
  absl::btree_map<std::string, uint32_t> largest_compat;  // by kernel
};

std::string Read(std::string_view variable) {
  absl::StatusOr<std::string> text =
      ReadFileToString(RequiredVariable(variable));
  EXPECT_THAT(text, absl_testing::IsOk());
  return text.ok() ? *std::move(text) : "";
}

std::string_view FieldOf(const std::vector<std::string_view> &fields,
                         std::string_view name) {
  for (std::string_view field : fields) {
    if (absl::ConsumePrefix(&field, name)) {
      return field;
    }
  }
  return "";
}

int CountOf(const std::vector<std::string_view> &words, std::string_view name) {
  for (std::string_view word : words) {
    int count = 0;
    if (absl::ConsumePrefix(&word, name) && absl::SimpleAtoi(word, &count)) {
      return count;
    }
  }
  ADD_FAILURE() << "no " << name << " in an op row";
  return 0;
}

std::string NameOfOp(std::string_view text) {
  std::string_view name = text.substr(0, text.find(']'));
  name.remove_prefix(name.find('[') + 1);
  absl::ConsumePrefix(&name, "FUSE_");
  return std::string(name);
}

size_t StructBytes(const Shape &shape) {
  size_t bytes = 0;
  for (const RowItem &item : shape.items) {
    bytes += item.kind == RowItemKind::kStruct ? item.size : 0;
  }
  return bytes;
}

const RowItem *ItemOf(const Shape &shape, RowItemKind kind) {
  auto found = std::ranges::find(shape.items, kind, &RowItem::kind);
  return found == shape.items.end() ? nullptr : &*found;
}

bool HasString(const Shape &shape) {
  return ItemOf(shape, RowItemKind::kString) != nullptr;
}

// Whether no request has the page flag `flag` that a row of a send in
// `function` of the op `op` says is set. The rows of fuse_direct_io have
// such: fuse_get_user_pages, which it calls, sets in_pages for a write and
// out_pages for a read, and it tests the same `write`, which nothing changes,
// again to send the one or the other (fs/fuse/file.c, Linux v6.12, v6.18 and
// v7.3-rc7). The extractor does not relate the two tests, so it has a row for
// each pair.

// Nor has an IOCTL dcfs is sent in_pages without a payload: fuse_do_ioctl
// leaves the flag set only when it sends one again, for a reply that asked it
// to and gave another list, with no bytes to copy in (fs/fuse/ioctl.c, the same
// kernels), and no reply of dcfs's asks it to (NoIoctlIsAskedForAgain).
bool IsOfNoRequest(std::string_view function, std::string_view op,
                   std::string_view flag) {
  if (op == "IOCTL" && flag == "in_pages") {
    return function == "fs/fuse/ioctl.c:fuse_do_ioctl";
  }
  return function == "fs/fuse/file.c:fuse_direct_io" &&
         ((op == "READ" && flag == "in_pages") ||
          (op == "WRITE" && flag == "out_pages"));
}

// The flags of a row that change how its arguments are copied. `out_argvar` and
// `is_ext` say what the row's items do. The others put the last argument's
// bytes in the kernel's pages, and say what becomes of them there (fs/fuse/
// dev.c, fuse_copy_args and fuse_copy_folios, Linux v6.12, v6.18 and v7.3-rc7):
// the wire has the same bytes, as many as the size says, so they may be set
// where there are such bytes and nowhere else, whatever the guard, but in a row
// known to be of no request (IsOfNoRequest). `noreply` and `ext_idx` do not
// change what is on the wire.
void ReadFlags(std::string_view flags, std::string_view function,
               std::string_view op, std::string_view line, DerivedRow &row) {
  bool extended = ItemOf(row.in, RowItemKind::kExtension) != nullptr;
  bool data_in = ItemOf(row.in, RowItemKind::kPayload) != nullptr;
  bool data_out = row.out_payload.has_value() || row.out_unsaid;
  for (std::string_view flag : absl::StrSplit(flags, ',')) {
    std::vector<std::string_view> parts = absl::StrSplit(flag, ':');
    ASSERT_EQ(parts.size(), 2u) << line;
    if (parts[0] == "out_argvar") {
      EXPECT_TRUE(data_out || row.out_bytes > 0 || parts[1] == "0") << line;
      row.out_short = !data_out && parts[1] == "1";
      row.out_exact = row.out_payload.has_value() && parts[1] == "0";
    } else if (parts[0] == "is_ext") {
      EXPECT_EQ(parts[1], extended ? "1" : "0") << line;
    } else if (parts[0] == "noreply") {
      row.noreply = parts[1] == "1";
    } else if (parts[0] != "ext_idx") {
      bool data = parts[0] == "in_pages" ? data_in : data_out;
      EXPECT_TRUE(
          parts[1] == "0" ||
          (parts[1] == "1" && (data || IsOfNoRequest(function, op, parts[0]))))
          << "a flag of bytes the row does not have (" << flag << "): " << line;
    }
  }
}

// What the guard of a row says of the INIT flags: `fuse_conn.setxattr_ext` is
// set by process_init_reply for FUSE_SETXATTR_EXT alone (fs/fuse/inode.c, Linux
// v6.12, v6.18 and v7.3-rc7). Of the minor: process_init_reply sets
// `fuse_conn.minor` to the one the daemon replies, kFuseProtocolMinor, before
// any request but INIT is sent (the same function). `fuse_conn.sync_init`, set
// for a daemon that asked to be sent INIT while mount(2) waits (v6.18's
// FUSE_DEV_IOC_SYNC_INIT), says who waits for INIT, not what it is, and
// `fuse_conn.async_read` the same of a READ ahead. `!(arg0.STRUCT.FIELD)` says
// that a field of the request is 0: of a payload it counts there is none. An
// opaque literal says nothing; any other fails.
void ReadGuard(std::string_view guard, std::string_view line, DerivedRow &row) {
  for (std::string_view literal : absl::StrSplit(guard, " && ")) {
    std::string_view minor = literal;
    bool negated = absl::ConsumePrefix(&minor, "!(");
    uint32_t bound = 0;
    if (literal == "fuse_conn.setxattr_ext") {
      row.needs |= FUSE_SETXATTR_EXT;
    } else if (literal == "!(fuse_conn.setxattr_ext)") {
      row.without |= FUSE_SETXATTR_EXT;
    } else if (absl::ConsumePrefix(&minor, "fuse_conn.minor < ") &&
               (!negated || absl::ConsumeSuffix(&minor, ")")) &&
               absl::SimpleAtoi(minor, &bound)) {
      row.older_minor =
          row.older_minor || (kFuseProtocolMinor < bound) == negated;
    } else if (absl::StartsWith(literal, "!(arg0.")) {
      std::string_view field = literal;
      absl::ConsumePrefix(&field, "!(arg0.");
      absl::ConsumeSuffix(&field, ")");
      ASSERT_FALSE(row.in.items.empty()) << line;
      row.no_bytes = PayloadCountedBy(field, row.in.items.front());
      EXPECT_TRUE(row.no_bytes.has_value()) << line;
    } else if (literal != "-" && literal != "fuse_conn.sync_init" &&
               literal != "!(fuse_conn.sync_init)" &&
               literal != "fuse_conn.async_read" &&
               literal != "!(fuse_conn.async_read)") {
      EXPECT_EQ(literal, "opaque")
          << "a guard this test does not resolve: " << line;
    }
  }
}

// The row of a derived row's text (`in=`, `out=`, `flags=`, `guard=` and
// `op=` fields), with the op's name.
std::pair<std::string, DerivedRow> ShapeRow(
    const std::vector<std::string_view> &fields, std::string_view kernel,
    std::string_view line) {
  absl::StatusOr<Shape> in = ParseRowShape(FieldOf(fields, "in="));
  EXPECT_THAT(in, absl_testing::IsOk()) << line;
  DerivedRow row = {.kernel = std::string(kernel), .in = in.value_or(Shape{})};
  absl::StatusOr<Shape> out = ParseReplyShape(FieldOf(fields, "out="), row.in);
  EXPECT_THAT(out, absl_testing::IsOk()) << line;
  Shape reply = out.value_or(Shape{});
  EXPECT_FALSE(HasString(reply)) << "a string reply: " << line;
  row.out_bytes = StructBytes(reply);
  if (const RowItem *payload = ItemOf(reply, RowItemKind::kPayload)) {
    EXPECT_EQ(*payload, reply.items.back()) << "more after it: " << line;
    row.out_payload = *payload;
  }
  row.out_unsaid = ItemOf(reply, RowItemKind::kUnsaid) != nullptr;
  ReadGuard(FieldOf(fields, "guard="), line, row);
  if (ItemOf(row.in, RowItemKind::kExtension) != nullptr) {
    // get_create_ext makes an extension for fc->init_security or
    // fc->create_supp_group alone, each set by process_init_reply for its flag
    // (fs/fuse/dir.c and inode.c, Linux v6.12, v6.18 and v7.3-rc7); the row's
    // guard is on the size it computed, which is opaque.
    row.needs |= FUSE_SECURITY_CTX | FUSE_CREATE_SUPP_GROUP;
  }
  // `KERNEL FILE:FUNC#N derived`
  std::string_view function = fields[0].substr(0, fields[0].find('#'));
  function.remove_prefix(kernel.size() + 1);
  std::string op = NameOfOp(FieldOf(fields, "op="));
  ReadFlags(FieldOf(fields, "flags="), function, op, line, row);
  return {std::move(op), std::move(row)};
}

// The kinds of line table.txt has besides its comments (its header's
// grammar), by what each says.
enum class LineKind { kOp, kDerived, kUnfilled, kCompat, kOther, kUnknown };

LineKind KindOfLine(std::string_view line,
                    const std::vector<std::string_view> &fields,
                    const std::vector<std::string_view> &words) {
  if (words.size() >= kOpRowWords && words[1] == "op") {
    return LineKind::kOp;
  }
  if (fields[0].ends_with(" derived")) {
    return FieldOf(fields, "opcode=").empty() ? LineKind::kDerived
                                              : LineKind::kUnfilled;
  }
  if (absl::StrContains(line, " compat minor < ")) {
    return LineKind::kCompat;
  }
  for (std::string_view known :
       {" consumer modelled: ", " consumer not modelled",
        " not modelled: hand-built request",
        " incomplete opcodes: ", " ops compared with ", " compat unconditional",
        " compat not derived"}) {
    if (absl::StrContains(line, known)) {
      return LineKind::kOther;
    }
  }
  return LineKind::kUnknown;
}

Table ReadTable(std::string_view text) {
  Table table;
  std::vector<std::pair<std::string, DerivedRow>> derived;
  for (std::string_view line : absl::StrSplit(text, '\n', absl::SkipEmpty())) {
    if (line.starts_with('#')) {
      continue;
    }
    std::vector<std::string_view> fields = absl::StrSplit(line, " | ");
    std::vector<std::string_view> words =
        absl::StrSplit(fields[0], ' ', absl::SkipEmpty());
    LineKind kind = KindOfLine(line, fields, words);
    EXPECT_NE(kind, LineKind::kUnknown)
        << "a line of no kind the table's grammar has: " << line;
    if (kind == LineKind::kOp) {
      // KERNEL op VALUE NAME | derived=D refused=R hand-built=H | STATUS
      Op &op =
          table
              .ops[std::string(absl::StripPrefix(words[kOpNameWord], "FUSE_"))];
      EXPECT_TRUE(absl::SimpleAtoi(words[kOpValueWord], &op.value));
      std::vector<std::string_view> counts =
          absl::StrSplit(fields[1], ' ', absl::SkipEmpty());
      op.kernels[std::string(words[0])] = {
          .derived = CountOf(counts, "derived="),
          .refused = CountOf(counts, "refused="),
          .hand_built = CountOf(counts, "hand-built=")};
    } else if (kind == LineKind::kCompat) {
      std::string_view minors = line.substr(line.find('<'));
      absl::ConsumePrefix(&minors, "< ");
      uint32_t largest = 0;
      for (std::string_view minor : absl::StrSplit(minors, ';')) {
        uint32_t value = 0;
        EXPECT_TRUE(absl::SimpleAtoi(minor, &value)) << line;
        largest = std::max(largest, value);
      }
      table.largest_compat[std::string(words[0])] = largest;
    } else if (kind == LineKind::kDerived) {
      derived.push_back(ShapeRow(fields, words[0], line));
    } else if (kind == LineKind::kUnfilled) {
      table.unfilled.emplace_back(words[0], FieldOf(fields, "opcode="));
    }
  }
  for (auto &[name, row] : derived) {
    table.ops[name].rows.push_back(std::move(row));
  }
  return table;
}

Table LoadTable() { return ReadTable(Read("TABLE")); }

// The derived rows this test parsed of each op on each kernel are as many as
// the op rows count, so no row of the table went unread.
void ExpectEveryDerivedRowRead(const Table &table) {
  for (const auto &[name, op] : table.ops) {
    absl::btree_map<std::string, int> parsed;
    for (const DerivedRow &row : op.rows) {
      ++parsed[row.kernel];
    }
    for (const auto &[kernel, counts] : op.kernels) {
      EXPECT_EQ(parsed[kernel], counts.derived) << name << " on " << kernel;
      parsed.erase(kernel);
    }
    for (const auto &[kernel, count] : parsed) {
      EXPECT_EQ(count, 0) << name << " has rows on " << kernel << ", which "
                          << "has no op row for it";
    }
  }
}

// ---- What dcfs serves ----

absl::StatusOr<DecodedRequest> Decode(uint32_t opcode, std::string_view args,
                                      std::vector<char> &storage) {
  fuse_in_header header = {};
  header.len = static_cast<uint32_t>(sizeof(header) + args.size());
  header.opcode = opcode;
  header.unique = kUnique;
  storage.assign(sizeof(header) + args.size(), '\0');
  Store(std::span<char>(storage), header);
  std::ranges::copy(args, storage.begin() + sizeof(header));
  return DecodeDeviceMessage(storage, opcode == FUSE_INIT
                                          ? SessionState::kAwaitingInit
                                          : SessionState::kInitialized);
}

bool Accepts(uint32_t opcode, std::string_view args) {
  std::vector<char> storage;
  return Decode(opcode, args, storage).ok();
}

// The size a request decoded from `args` gives a handler for its reply, for the
// requests that ask for up to so many bytes; nothing when the message is
// refused or is another request.
std::optional<size_t> RoomDecoded(uint32_t opcode, std::string_view args) {
  std::vector<char> storage;
  absl::StatusOr<DecodedRequest> decoded = Decode(opcode, args, storage);
  RequestBody body =
      decoded.ok() ? decoded->body : RequestBody(UnsupportedRequest{});
  return std::visit(
      [](const auto &request) -> std::optional<size_t> {
        using Request = std::decay_t<decltype(request)>;
        if constexpr (std::is_same_v<Request, GetxattrRequest> ||
                      std::is_same_v<Request, ListxattrRequest> ||
                      std::is_same_v<Request, ReadRequest> ||
                      std::is_same_v<Request, ReaddirRequest> ||
                      std::is_same_v<Request, ReaddirplusRequest>) {
          return request.size;
        }
        if constexpr (std::is_same_v<Request, FuseIoctlRequest>) {
          return request.out_size;
        }
        return std::nullopt;
      },
      body);
}

// Whether the decoder reads the arguments of `opcode`: any answer but
// UnsupportedRequest, which the decoder gives whatever the arguments are.
bool Serves(uint32_t opcode) {
  std::vector<char> storage;
  for (std::string_view args :
       {std::string_view(), std::string_view("\0", 1)}) {
    absl::StatusOr<DecodedRequest> decoded = Decode(opcode, args, storage);
    if (!decoded.ok() ||
        !std::holds_alternative<UnsupportedRequest>(decoded->body)) {
      return true;
    }
  }
  return false;
}

// The names of the opcodes the decoder serves, by the table's names (an
// opcode no row names is `OP<N>`).
absl::btree_map<std::string, uint32_t> ServedOps(const Table &table) {
  absl::btree_map<uint32_t, std::string> names;
  absl::btree_set<uint32_t> probed;
  for (uint32_t opcode = 0; opcode <= kProbedOpcodes; ++opcode) {
    probed.insert(opcode);
  }
  for (const auto &[name, op] : table.ops) {
    names[op.value] = name;
    probed.insert(op.value);
  }
  absl::btree_map<std::string, uint32_t> served;
  for (uint32_t opcode : probed) {
    if (Serves(opcode)) {
      served[names.contains(opcode) ? names[opcode]
                                    : absl::StrCat("OP", opcode)] = opcode;
    }
  }
  return served;
}

// An op checked on every kernel that has it, by what the table counts.
bool CheckedFully(const Op &op) {
  return std::ranges::all_of(
      op.kernels, [](const auto &kernel) { return kernel.second.Complete(); });
}

// The ops decoder_unchecked.txt lists, by name, with their reasons.
absl::btree_map<std::string, std::string> ReadUnchecked() {
  absl::btree_map<std::string, std::string> listed;
  for (std::string_view line :
       absl::StrSplit(Read("UNCHECKED"), '\n', absl::SkipEmpty())) {
    if (line.starts_with('#')) {
      continue;
    }
    size_t bar = line.find(" | ");
    EXPECT_NE(bar, std::string_view::npos) << "not `OP | reason`: " << line;
    if (bar == std::string_view::npos) {
      continue;
    }
    EXPECT_TRUE(
        listed.emplace(line.substr(0, bar), line.substr(bar + 3)).second)
        << "listed twice: " << line;
    EXPECT_GT(line.size(), bar + 3) << "no reason: " << line;
  }
  return listed;
}

// ---- What a decoded request must hold ----

// The mismatches of one decoded request, by field.
class Mismatches {
 public:
  void Expect(bool holds, std::string_view field) {
    if (!holds) {
      fields_.emplace_back(field);
    }
  }
  std::string Text() const { return absl::StrJoin(fields_, ", "); }

 private:
  std::vector<std::string> fields_;
};

// The UAPI struct at `part`, the rest of it zero when the part is its start
// (the 8 bytes of a fuse_setxattr_in).
template <typename T>
T Load(std::string_view args, const Part &part) {
  std::array<char, sizeof(T)> raw = {};
  std::ranges::copy(args.substr(part.offset, std::min(sizeof(T), part.size)),
                    raw.begin());
  return std::bit_cast<T>(raw);
}

bool ViewIs(std::string_view view, std::string_view args, const Part &part) {
  return view.data() == args.substr(part.offset).data() &&
         view.size() == part.size;
}

// A check of one op: the decoded `body` against `args`, where `layout` says
// each part lies. Empty when it holds.
using Check = std::string (*)(const RequestBody &body, std::string_view args,
                              const Layout &layout);

template <typename Request>
const Request *As(const RequestBody &body, Mismatches &mismatches) {
  const Request *request = std::get_if<Request>(&body);
  mismatches.Expect(request != nullptr, "the type of request");
  return request;
}

std::string CheckGetattr(const RequestBody &body, std::string_view args,
                         const Layout &layout) {
  Mismatches m;
  if (const auto *r = As<GetattrRequest>(body, m)) {
    auto in = Load<fuse_getattr_in>(args, layout[0]);
    bool has_fh = (in.getattr_flags & FUSE_GETATTR_FH) != 0;
    m.Expect(r->fh.has_value() == has_fh, "fh present");
    m.Expect(!has_fh || (r->fh.has_value() && *r->fh == in.fh), "fh");
  }
  return m.Text();
}

constexpr uint32_t kNamedAttrBits = FATTR_MODE | FATTR_UID | FATTR_GID |
                                    FATTR_SIZE | FATTR_ATIME | FATTR_MTIME |
                                    FATTR_ATIME_NOW | FATTR_MTIME_NOW |
                                    FATTR_CTIME | FATTR_KILL_SUIDGID;

std::string CheckSetattr(const RequestBody &body, std::string_view args,
                         const Layout &layout) {
  Mismatches m;
  if (const auto *r = As<SetattrRequest>(body, m)) {
    auto in = Load<fuse_setattr_in>(args, layout[0]);
    auto bit = [&](bool changed, uint32_t flag, std::string_view name) {
      m.Expect(changed == ((in.valid & flag) != 0), name);
    };
    bit(r->changes.mode, FATTR_MODE, "mode bit");
    bit(r->changes.uid, FATTR_UID, "uid bit");
    bit(r->changes.gid, FATTR_GID, "gid bit");
    bit(r->changes.size, FATTR_SIZE, "size bit");
    bit(r->changes.atime, FATTR_ATIME, "atime bit");
    bit(r->changes.mtime, FATTR_MTIME, "mtime bit");
    bit(r->changes.atime_now, FATTR_ATIME_NOW, "atime_now bit");
    bit(r->changes.mtime_now, FATTR_MTIME_NOW, "mtime_now bit");
    bit(r->changes.ctime, FATTR_CTIME, "ctime bit");
    bit(r->changes.kill_suidgid, FATTR_KILL_SUIDGID, "kill_suidgid bit");
    m.Expect(
        r->changes.unnamed_bits ==
            ((in.valid & ~(kNamedAttrBits | FATTR_FH | FATTR_LOCKOWNER)) != 0),
        "unnamed bits");
    bool has_fh = (in.valid & FATTR_FH) != 0;
    m.Expect(r->fh.has_value() == has_fh, "fh present");
    m.Expect(!has_fh || (r->fh.has_value() && *r->fh == in.fh), "fh");
    m.Expect(r->mode == in.mode, "mode");
    m.Expect(r->uid == in.uid, "uid");
    m.Expect(r->gid == in.gid, "gid");
    m.Expect(r->size == in.size, "size");
    m.Expect(r->atime == in.atime, "atime");
    m.Expect(r->atimensec == in.atimensec, "atimensec");
    m.Expect(r->mtime == in.mtime, "mtime");
    m.Expect(r->mtimensec == in.mtimensec, "mtimensec");
    m.Expect(r->ctime == in.ctime, "ctime");
    m.Expect(r->ctimensec == in.ctimensec, "ctimensec");
  }
  return m.Text();
}

std::string CheckAccess(const RequestBody &body, std::string_view args,
                        const Layout &layout) {
  Mismatches m;
  if (const auto *r = As<AccessRequest>(body, m)) {
    m.Expect(r->mask == Load<fuse_access_in>(args, layout[0]).mask, "mask");
  }
  return m.Text();
}

std::string CheckFlush(const RequestBody &body, std::string_view args,
                       const Layout &layout) {
  Mismatches m;
  if (const auto *r = As<FlushRequest>(body, m)) {
    auto in = Load<fuse_flush_in>(args, layout[0]);
    m.Expect(r->fh == in.fh, "fh");
    m.Expect(r->lock_owner == in.lock_owner, "lock_owner");
  }
  return m.Text();
}

std::string CheckFallocate(const RequestBody &body, std::string_view args,
                           const Layout &layout) {
  Mismatches m;
  if (const auto *r = As<FallocateRequest>(body, m)) {
    auto in = Load<fuse_fallocate_in>(args, layout[0]);
    m.Expect(r->fh == in.fh, "fh");
    m.Expect(r->offset == in.offset, "offset");
    m.Expect(r->length == in.length, "length");
    m.Expect(r->mode == in.mode, "mode");
  }
  return m.Text();
}

std::string CheckLseek(const RequestBody &body, std::string_view args,
                       const Layout &layout) {
  Mismatches m;
  if (const auto *r = As<LseekRequest>(body, m)) {
    auto in = Load<fuse_lseek_in>(args, layout[0]);
    m.Expect(r->fh == in.fh, "fh");
    m.Expect(std::bit_cast<uint64_t>(r->offset) == in.offset, "offset");
    m.Expect(r->whence == in.whence, "whence");
  }
  return m.Text();
}

std::string CheckForget(const RequestBody &body, std::string_view args,
                        const Layout &layout) {
  Mismatches m;
  if (const auto *r = As<ForgetRequest>(body, m)) {
    m.Expect(r->nlookup == Load<fuse_forget_in>(args, layout[0]).nlookup,
             "nlookup");
  }
  return m.Text();
}

std::string CheckBatchForget(const RequestBody &body, std::string_view args,
                             const Layout &layout) {
  Mismatches m;
  if (const auto *r = As<BatchForgetRequest>(body, m)) {
    size_t count = Load<fuse_batch_forget_in>(args, layout[0]).count;
    m.Expect(r->forgets.size() == count, "count");
    for (size_t i = 0; i < std::min(count, r->forgets.size()); ++i) {
      auto one = Load<fuse_forget_one>(
          args, {.offset = layout[1].offset + (i * sizeof(fuse_forget_one)),
                 .size = sizeof(fuse_forget_one)});
      m.Expect(r->forgets[i].nodeid == one.nodeid, "nodeid");
      m.Expect(r->forgets[i].nlookup == one.nlookup, "nlookup");
    }
  }
  return m.Text();
}

std::string CheckInterrupt(const RequestBody &body, std::string_view args,
                           const Layout &layout) {
  Mismatches m;
  if (const auto *r = As<InterruptRequest>(body, m)) {
    m.Expect(r->target == Load<fuse_interrupt_in>(args, layout[0]).unique,
             "unique");
  }
  return m.Text();
}

std::string CheckRelease(const RequestBody &body, std::string_view args,
                         const Layout &layout) {
  Mismatches m;
  if (const auto *r = As<ReleaseRequest>(body, m)) {
    auto in = Load<fuse_release_in>(args, layout[0]);
    m.Expect(r->fh == in.fh, "fh");
    m.Expect(r->flags == in.flags, "flags");
    m.Expect(r->flush == ((in.release_flags & FUSE_RELEASE_FLUSH) != 0),
             "flush");
    m.Expect(r->flock_unlock ==
                 ((in.release_flags & FUSE_RELEASE_FLOCK_UNLOCK) != 0),
             "flock_unlock");
    m.Expect(r->lock_owner == in.lock_owner, "lock_owner");
  }
  return m.Text();
}

std::string CheckReleasedir(const RequestBody &body, std::string_view args,
                            const Layout &layout) {
  Mismatches m;
  if (const auto *r = As<ReleasedirRequest>(body, m)) {
    auto in = Load<fuse_release_in>(args, layout[0]);
    m.Expect(r->fh == in.fh, "fh");
    m.Expect(r->flags == in.flags, "flags");
  }
  return m.Text();
}

template <CopyWidth kWidth>
std::string CheckCopyFileRange(const RequestBody &body, std::string_view args,
                               const Layout &layout) {
  Mismatches m;
  if (const auto *r = As<CopyFileRangeRequest>(body, m)) {
    auto in = Load<fuse_copy_file_range_in>(args, layout[0]);
    m.Expect(r->fh_in == in.fh_in, "fh_in");
    m.Expect(std::bit_cast<uint64_t>(r->off_in) == in.off_in, "off_in");
    m.Expect(r->nodeid_out == in.nodeid_out, "nodeid_out");
    m.Expect(r->fh_out == in.fh_out, "fh_out");
    m.Expect(std::bit_cast<uint64_t>(r->off_out) == in.off_out, "off_out");
    bool wide = kWidth == CopyWidth::kWide;
    m.Expect(
        r->length == (wide ? in.len : std::min(in.len, kClampOfANarrowCopy)),
        "length");
    m.Expect(r->flags == in.flags, "flags");
    m.Expect(r->width == kWidth, "width");
  }
  return m.Text();
}

std::string CheckIoctl(const RequestBody &body, std::string_view args,
                       const Layout &layout) {
  Mismatches m;
  if (const auto *r = As<FuseIoctlRequest>(body, m)) {
    auto in = Load<fuse_ioctl_in>(args, layout[0]);
    m.Expect(r->fh == in.fh, "fh");
    m.Expect(r->flags == in.flags, "flags");
    m.Expect(r->cmd == in.cmd, "cmd");
    m.Expect(r->arg == in.arg, "arg");
    m.Expect(ViewIs({r->in.data(), r->in.size()}, args, layout[1]), "in");
    m.Expect(r->out_size == in.out_size, "out_size");
  }
  return m.Text();
}

std::string CheckStatfs(const RequestBody &body, std::string_view,
                        const Layout &) {
  Mismatches m;
  As<StatfsRequest>(body, m);
  return m.Text();
}

std::string CheckDestroy(const RequestBody &body, std::string_view,
                         const Layout &) {
  Mismatches m;
  As<DestroyRequest>(body, m);
  return m.Text();
}

std::string CheckUnlink(const RequestBody &body, std::string_view args,
                        const Layout &layout) {
  Mismatches m;
  if (const auto *r = As<UnlinkRequest>(body, m)) {
    m.Expect(ViewIs(r->name, args, layout[0]), "name");
  }
  return m.Text();
}

std::string CheckRmdir(const RequestBody &body, std::string_view args,
                       const Layout &layout) {
  Mismatches m;
  if (const auto *r = As<RmdirRequest>(body, m)) {
    m.Expect(ViewIs(r->name, args, layout[0]), "name");
  }
  return m.Text();
}

std::string CheckRemovexattr(const RequestBody &body, std::string_view args,
                             const Layout &layout) {
  Mismatches m;
  if (const auto *r = As<RemovexattrRequest>(body, m)) {
    m.Expect(ViewIs(r->name, args, layout[0]), "name");
  }
  return m.Text();
}

std::string CheckLookup(const RequestBody &body, std::string_view args,
                        const Layout &layout) {
  Mismatches m;
  if (const auto *r = As<LookupRequest>(body, m)) {
    m.Expect(ViewIs(r->name, args, layout[0]), "name");
  }
  return m.Text();
}

std::string CheckSymlink(const RequestBody &body, std::string_view args,
                         const Layout &layout) {
  Mismatches m;
  if (const auto *r = As<SymlinkRequest>(body, m)) {
    m.Expect(ViewIs(r->name, args, layout[0]), "name");
    m.Expect(ViewIs(r->target, args, layout[1]), "target");
  }
  return m.Text();
}

std::string CheckMknod(const RequestBody &body, std::string_view args,
                       const Layout &layout) {
  Mismatches m;
  if (const auto *r = As<MknodRequest>(body, m)) {
    auto in = Load<fuse_mknod_in>(args, layout[0]);
    m.Expect(r->mode == in.mode, "mode");
    m.Expect(r->rdev == in.rdev, "rdev");
    m.Expect(r->umask == in.umask, "umask");
    m.Expect(ViewIs(r->name, args, layout[1]), "name");
  }
  return m.Text();
}

std::string CheckMkdir(const RequestBody &body, std::string_view args,
                       const Layout &layout) {
  Mismatches m;
  if (const auto *r = As<MkdirRequest>(body, m)) {
    auto in = Load<fuse_mkdir_in>(args, layout[0]);
    m.Expect(r->mode == in.mode, "mode");
    m.Expect(r->umask == in.umask, "umask");
    m.Expect(ViewIs(r->name, args, layout[1]), "name");
  }
  return m.Text();
}

std::string CheckLink(const RequestBody &body, std::string_view args,
                      const Layout &layout) {
  Mismatches m;
  if (const auto *r = As<LinkRequest>(body, m)) {
    m.Expect(r->oldnodeid == Load<fuse_link_in>(args, layout[0]).oldnodeid,
             "oldnodeid");
    m.Expect(ViewIs(r->newname, args, layout[1]), "newname");
  }
  return m.Text();
}

std::string CheckCreate(const RequestBody &body, std::string_view args,
                        const Layout &layout) {
  Mismatches m;
  if (const auto *r = As<CreateRequest>(body, m)) {
    auto in = Load<fuse_create_in>(args, layout[0]);
    m.Expect(r->flags == in.flags, "flags");
    m.Expect(r->mode == in.mode, "mode");
    m.Expect(r->umask == in.umask, "umask");
    m.Expect(ViewIs(r->name, args, layout[1]), "name");
  }
  return m.Text();
}

// Its name is the dentry's, which names nothing: the request has none.
std::string CheckTmpfile(const RequestBody &body, std::string_view args,
                         const Layout &layout) {
  Mismatches m;
  if (const auto *r = As<TmpfileRequest>(body, m)) {
    auto in = Load<fuse_create_in>(args, layout[0]);
    m.Expect(r->flags == in.flags, "flags");
    m.Expect(r->mode == in.mode, "mode");
    m.Expect(r->umask == in.umask, "umask");
  }
  return m.Text();
}

std::string CheckRename(const RequestBody &body, std::string_view args,
                        const Layout &layout) {
  Mismatches m;
  if (const auto *r = As<RenameRequest>(body, m)) {
    m.Expect(r->newdir == Load<fuse_rename_in>(args, layout[0]).newdir,
             "newdir");
    m.Expect(r->flags == 0, "flags");
    m.Expect(ViewIs(r->oldname, args, layout[1]), "oldname");
    m.Expect(ViewIs(r->newname, args, layout[2]), "newname");
  }
  return m.Text();
}

std::string CheckRename2(const RequestBody &body, std::string_view args,
                         const Layout &layout) {
  Mismatches m;
  if (const auto *r = As<RenameRequest>(body, m)) {
    auto in = Load<fuse_rename2_in>(args, layout[0]);
    m.Expect(r->newdir == in.newdir, "newdir");
    m.Expect(r->flags == in.flags, "flags");
    m.Expect(ViewIs(r->oldname, args, layout[1]), "oldname");
    m.Expect(ViewIs(r->newname, args, layout[2]), "newname");
  }
  return m.Text();
}

template <typename Request>
std::string CheckOpen(const RequestBody &body, std::string_view args,
                      const Layout &layout) {
  Mismatches m;
  if (const auto *r = As<Request>(body, m)) {
    m.Expect(r->flags == Load<fuse_open_in>(args, layout[0]).flags, "flags");
  }
  return m.Text();
}

template <typename Request>
std::string CheckFsync(const RequestBody &body, std::string_view args,
                       const Layout &layout) {
  Mismatches m;
  if (const auto *r = As<Request>(body, m)) {
    auto in = Load<fuse_fsync_in>(args, layout[0]);
    m.Expect(r->fh == in.fh, "fh");
    m.Expect(r->datasync == ((in.fsync_flags & FUSE_FSYNC_FDATASYNC) != 0),
             "datasync");
  }
  return m.Text();
}

std::string CheckSetxattr(const RequestBody &body, std::string_view args,
                          const Layout &layout) {
  Mismatches m;
  if (const auto *r = As<SetxattrRequest>(body, m)) {
    m.Expect(r->flags == Load<fuse_setxattr_in>(args, layout[0]).flags,
             "flags");
    m.Expect(ViewIs(r->name, args, layout[1]), "name");
    m.Expect(ViewIs({r->value.data(), r->value.size()}, args, layout[2]),
             "value");
  }
  return m.Text();
}

std::string CheckGetxattr(const RequestBody &body, std::string_view args,
                          const Layout &layout) {
  Mismatches m;
  if (const auto *r = As<GetxattrRequest>(body, m)) {
    m.Expect(r->size == Load<fuse_getxattr_in>(args, layout[0]).size, "size");
    m.Expect(ViewIs(r->name, args, layout[1]), "name");
  }
  return m.Text();
}

// A READ, a READDIR or a READDIRPLUS, whose arguments are one struct's.
template <typename Request>
std::string CheckRead(const RequestBody &body, std::string_view args,
                      const Layout &layout) {
  Mismatches m;
  if (const auto *r = As<Request>(body, m)) {
    auto in = Load<fuse_read_in>(args, layout[0]);
    m.Expect(r->fh == in.fh, "fh");
    m.Expect(r->offset == in.offset, "offset");
    m.Expect(r->size == in.size, "size");
    if constexpr (std::is_same_v<Request, ReadRequest>) {
      m.Expect(r->flags == in.flags, "flags");
    }
  }
  return m.Text();
}

std::string CheckWrite(const RequestBody &body, std::string_view args,
                       const Layout &layout) {
  Mismatches m;
  if (const auto *r = As<WriteRequest>(body, m)) {
    auto in = Load<fuse_write_in>(args, layout[0]);
    m.Expect(r->fh == in.fh, "fh");
    m.Expect(r->offset == in.offset, "offset");
    m.Expect(ViewIs({r->data.data(), r->data.size()}, args, layout[1]), "data");
    m.Expect(r->flags == in.flags, "flags");
    m.Expect(r->cache == ((in.write_flags & FUSE_WRITE_CACHE) != 0), "cache");
  }
  return m.Text();
}

std::string CheckInit(const RequestBody &body, std::string_view args,
                      const Layout &layout) {
  Mismatches m;
  if (const auto *r = As<InitRequest>(body, m)) {
    auto in = Load<fuse_init_in>(args, layout[0]);
    m.Expect(r->offer.major == in.major, "major");
    m.Expect(r->offer.minor == in.minor, "minor");
    m.Expect(r->offer.max_readahead == in.max_readahead, "max_readahead");
    bool extended = (in.flags & FUSE_INIT_EXT) != 0;
    uint64_t upper = extended ? in.flags2 : 0;
    constexpr int kUpperShift = std::numeric_limits<uint32_t>::digits;
    m.Expect(r->offer.flags == ((upper << kUpperShift) | in.flags), "flags");
  }
  return m.Text();
}

std::string CheckReadlink(const RequestBody &body, std::string_view,
                          const Layout &) {
  Mismatches m;
  As<ReadlinkRequest>(body, m);
  return m.Text();
}

std::string CheckListxattr(const RequestBody &body, std::string_view args,
                           const Layout &layout) {
  Mismatches m;
  if (const auto *r = As<ListxattrRequest>(body, m)) {
    m.Expect(r->size == Load<fuse_getxattr_in>(args, layout[0]).size, "size");
  }
  return m.Text();
}

// A field of a struct set to each of `values`, in messages that otherwise
// hold distinct bytes: the values a decoder computes with (a flag word, a
// clamp, a sign) take effect only at the values that matter.
struct ValueCase {
  size_t offset;
  size_t width;  // 4 or 8 bytes
  std::vector<uint64_t> values;
};

ValueCase Field(size_t offset, size_t width, std::vector<uint64_t> values) {
  return {.offset = offset, .width = width, .values = std::move(values)};
}

// The values of a 32-bit flag word: none, each bit alone, all.
std::vector<uint64_t> FlagValues() {
  std::vector<uint64_t> values = {0, std::numeric_limits<uint32_t>::max()};
  for (int bit = 0; bit < std::numeric_limits<uint32_t>::digits; ++bit) {
    values.push_back(uint64_t{1} << bit);
  }
  return values;
}

// The values of a 64-bit offset: small, the sign bit and what is below it,
// and all ones (-1).
std::vector<uint64_t> OffsetValues() {
  constexpr uint64_t kSign = uint64_t{1} << 63;
  return {0, 1, kSign - 1, kSign, std::numeric_limits<uint64_t>::max()};
}

// A narrow COPY_FILE_RANGE's length is clamped to kNarrowCopyLimit: the
// values around it, and around the 32 bits it stands for.
std::vector<uint64_t> CopyLengthValues() {
  constexpr uint64_t kSomeLength = 0x123456;
  constexpr uint64_t kFourGiB = uint64_t{1} << 32;
  return {0,
          1,
          kSomeLength,
          kClampOfANarrowCopy - 1,
          kClampOfANarrowCopy,
          kClampOfANarrowCopy + 1,
          kFourGiB,
          std::numeric_limits<uint64_t>::max()};
}

// The size a request asks for in its reply: 0, which is a (LIST|GET)XATTR's
// query of the size the value needs, then one byte, a page-sized buffer's worth
// more, and the largest.
std::vector<uint64_t> RoomValues() {
  constexpr uint64_t kLargeBuffer = 65536;
  return {0, 1, kLargeBuffer, std::numeric_limits<uint32_t>::max()};
}

// What is known of each checked op beyond the table: the sizeof of the UAPI
// struct it decodes (0 for none), which the table's size must be, the check
// of its decoded request, the struct fields whose values matter, and the
// 32-bit flag word, if any, whose every bit must be seen set and clear in an
// accepted message.
struct Expectation {
  size_t uapi_struct_size;
  Check check;
  std::vector<ValueCase> values = {};
  std::optional<size_t> flag_word = std::nullopt;
};

Expectation FsyncExpectation(Check check) {
  return {.uapi_struct_size = sizeof(fuse_fsync_in),
          .check = check,
          .values = {Field(offsetof(fuse_fsync_in, fsync_flags),
                           sizeof(fuse_fsync_in::fsync_flags), FlagValues())},
          .flag_word = offsetof(fuse_fsync_in, fsync_flags)};
}

Expectation CopyExpectation(Check check) {
  return {.uapi_struct_size = sizeof(fuse_copy_file_range_in),
          .check = check,
          .values =
              {Field(offsetof(fuse_copy_file_range_in, off_in),
                     sizeof(fuse_copy_file_range_in::off_in), OffsetValues()),
               Field(offsetof(fuse_copy_file_range_in, off_out),
                     sizeof(fuse_copy_file_range_in::off_out), OffsetValues()),
               Field(offsetof(fuse_copy_file_range_in, len),
                     sizeof(fuse_copy_file_range_in::len), CopyLengthValues())},
          .flag_word = std::nullopt};
}

Expectation ReadExpectation(Check check) {
  return {.uapi_struct_size = sizeof(fuse_read_in),
          .check = check,
          .values = {Field(offsetof(fuse_read_in, offset),
                           sizeof(fuse_read_in::offset), OffsetValues()),
                     Field(offsetof(fuse_read_in, size),
                           sizeof(fuse_read_in::size), RoomValues())},
          .flag_word = std::nullopt};
}

const absl::btree_map<std::string, Expectation> &Expectations() {
  static const absl::NoDestructor<absl::btree_map<std::string, Expectation>>
      kExpectations(absl::btree_map<std::string, Expectation>{
          {"GETATTR",
           {.uapi_struct_size = sizeof(fuse_getattr_in),
            .check = CheckGetattr,
            .values = {Field(offsetof(fuse_getattr_in, getattr_flags),
                             sizeof(fuse_getattr_in::getattr_flags),
                             FlagValues())},
            .flag_word = offsetof(fuse_getattr_in, getattr_flags)}},
          {"SETATTR",
           {.uapi_struct_size = sizeof(fuse_setattr_in),
            .check = CheckSetattr,
            .values = {Field(offsetof(fuse_setattr_in, valid),
                             sizeof(fuse_setattr_in::valid), FlagValues())},
            .flag_word = offsetof(fuse_setattr_in, valid)}},
          {"ACCESS",
           {.uapi_struct_size = sizeof(fuse_access_in), .check = CheckAccess}},
          {"FLUSH",
           {.uapi_struct_size = sizeof(fuse_flush_in), .check = CheckFlush}},
          {"FALLOCATE",
           {.uapi_struct_size = sizeof(fuse_fallocate_in),
            .check = CheckFallocate}},
          {"LSEEK",
           {.uapi_struct_size = sizeof(fuse_lseek_in),
            .check = CheckLseek,
            .values = {Field(offsetof(fuse_lseek_in, offset),
                             sizeof(fuse_lseek_in::offset), OffsetValues())}}},
          {"FORGET",
           {.uapi_struct_size = sizeof(fuse_forget_in), .check = CheckForget}},
          {"BATCH_FORGET",
           {.uapi_struct_size = sizeof(fuse_batch_forget_in),
            .check = CheckBatchForget}},
          {"INTERRUPT",
           {.uapi_struct_size = sizeof(fuse_interrupt_in),
            .check = CheckInterrupt}},
          {"RELEASE",
           {.uapi_struct_size = sizeof(fuse_release_in),
            .check = CheckRelease,
            .values = {Field(offsetof(fuse_release_in, release_flags),
                             sizeof(fuse_release_in::release_flags),
                             FlagValues())},
            .flag_word = offsetof(fuse_release_in, release_flags)}},
          {"RELEASEDIR",
           {.uapi_struct_size = sizeof(fuse_release_in),
            .check = CheckReleasedir}},
          {"COPY_FILE_RANGE",
           CopyExpectation(CheckCopyFileRange<CopyWidth::kNarrow>)},
          {"COPY_FILE_RANGE_64",
           CopyExpectation(CheckCopyFileRange<CopyWidth::kWide>)},
          {"IOCTL",
           {.uapi_struct_size = sizeof(fuse_ioctl_in),
            .check = CheckIoctl,
            .values = {Field(offsetof(fuse_ioctl_in, out_size),
                             sizeof(fuse_ioctl_in::out_size), RoomValues())}}},
          {"LOOKUP", {.uapi_struct_size = 0, .check = CheckLookup}},
          {"SYMLINK", {.uapi_struct_size = 0, .check = CheckSymlink}},
          {"MKNOD",
           {.uapi_struct_size = sizeof(fuse_mknod_in), .check = CheckMknod}},
          {"MKDIR",
           {.uapi_struct_size = sizeof(fuse_mkdir_in), .check = CheckMkdir}},
          {"LINK",
           {.uapi_struct_size = sizeof(fuse_link_in), .check = CheckLink}},
          {"CREATE",
           {.uapi_struct_size = sizeof(fuse_create_in), .check = CheckCreate}},
          {"TMPFILE",
           {.uapi_struct_size = sizeof(fuse_create_in), .check = CheckTmpfile}},
          {"RENAME",
           {.uapi_struct_size = sizeof(fuse_rename_in), .check = CheckRename}},
          {"RENAME2",
           {.uapi_struct_size = sizeof(fuse_rename2_in),
            .check = CheckRename2}},
          {"OPEN",
           {.uapi_struct_size = sizeof(fuse_open_in),
            .check = CheckOpen<OpenRequest>}},
          {"OPENDIR",
           {.uapi_struct_size = sizeof(fuse_open_in),
            .check = CheckOpen<OpendirRequest>}},
          {"FSYNC", FsyncExpectation(CheckFsync<FsyncRequest>)},
          {"FSYNCDIR", FsyncExpectation(CheckFsync<FsyncdirRequest>)},
          {"SETXATTR",
           {.uapi_struct_size = FUSE_COMPAT_SETXATTR_IN_SIZE,
            .check = CheckSetxattr}},
          {"GETXATTR",
           {.uapi_struct_size = sizeof(fuse_getxattr_in),
            .check = CheckGetxattr,
            .values = {Field(offsetof(fuse_getxattr_in, size),
                             sizeof(fuse_getxattr_in::size), RoomValues())}}},
          {"LISTXATTR",
           {.uapi_struct_size = sizeof(fuse_getxattr_in),
            .check = CheckListxattr,
            .values = {Field(offsetof(fuse_getxattr_in, size),
                             sizeof(fuse_getxattr_in::size), RoomValues())}}},
          {"READ", ReadExpectation(CheckRead<ReadRequest>)},
          {"READDIR", ReadExpectation(CheckRead<ReaddirRequest>)},
          {"READDIRPLUS", ReadExpectation(CheckRead<ReaddirplusRequest>)},
          {"WRITE",
           {.uapi_struct_size = sizeof(fuse_write_in),
            .check = CheckWrite,
            .values = {Field(offsetof(fuse_write_in, offset),
                             sizeof(fuse_write_in::offset), OffsetValues()),
                       Field(offsetof(fuse_write_in, write_flags),
                             sizeof(fuse_write_in::write_flags), FlagValues())},
            .flag_word = offsetof(fuse_write_in, write_flags)}},
          {"INIT",
           {.uapi_struct_size = sizeof(fuse_init_in),
            .check = CheckInit,
            .values = {Field(offsetof(fuse_init_in, flags),
                             sizeof(fuse_init_in::flags), FlagValues())},
            .flag_word = offsetof(fuse_init_in, flags)}},
          {"READLINK", {.uapi_struct_size = 0, .check = CheckReadlink}},
          {"STATFS", {.uapi_struct_size = 0, .check = CheckStatfs}},
          {"DESTROY", {.uapi_struct_size = 0, .check = CheckDestroy}},
          {"UNLINK", {.uapi_struct_size = 0, .check = CheckUnlink}},
          {"RMDIR", {.uapi_struct_size = 0, .check = CheckRmdir}},
          {"REMOVEXATTR", {.uapi_struct_size = 0, .check = CheckRemovexattr}},
      });
  return *kExpectations;
}

// ---- What the decoded requests leave out ----

// The bits of one field of the UAPI struct of `ops` that a decoded request
// does not hold, and why dcfs needs none of them.
struct LeftOut {
  std::vector<std::string_view> ops;
  std::string_view field;
  size_t offset;
  size_t width;  // 4 or 8 bytes
  uint64_t bits;
  std::string_view reason;
  // An INIT flag dcfs must not grant for the reason to hold, or 0.
  uint64_t not_granted;
  size_t times = 1;  // the elements of an array, each `width` bytes
};

constexpr uint64_t kWholeWord = std::numeric_limits<uint32_t>::max();
constexpr std::string_view kNoMeaning =
    "padding: the protocol's header gives it no meaning";
constexpr std::string_view kOneFlag =
    "the header names one flag of the word, which is compared";
constexpr std::string_view kNoLocks =
    "whose locks the data meets, for a server that keeps locks: dcfs keeps "
    "none, the kernel does";

LeftOut Padding(std::vector<std::string_view> ops, std::string_view field,
                size_t offset, size_t times = 1) {
  return {.ops = std::move(ops),
          .field = field,
          .offset = offset,
          .width = sizeof(uint32_t),
          .bits = kWholeWord,
          .reason = kNoMeaning,
          .not_granted = 0,
          .times = times};
}

// The one place that says what of a struct dcfs drops. It is complete:
// CompareOp finds by itself which bits of the struct each Check depends on, and
// fails for one that is neither compared nor here, or both. So a field a later
// header adds or renames fails here or does not compile, and so does one a
// Check stops comparing.
const std::vector<LeftOut> &LeftOutFields() {
  static const absl::NoDestructor<std::vector<LeftOut>> kLeftOut({
      Padding({"GETATTR"}, "dummy", offsetof(fuse_getattr_in, dummy)),
      {.ops = {"GETATTR"},
       .field = "getattr_flags",
       .offset = offsetof(fuse_getattr_in, getattr_flags),
       .width = sizeof(fuse_getattr_in::getattr_flags),
       .bits = kWholeWord & ~uint64_t{FUSE_GETATTR_FH},
       .reason = kOneFlag,
       .not_granted = 0},
      Padding({"SETATTR"}, "padding", offsetof(fuse_setattr_in, padding)),
      Padding({"SETATTR"}, "unused4", offsetof(fuse_setattr_in, unused4)),
      Padding({"SETATTR"}, "unused5", offsetof(fuse_setattr_in, unused5)),
      {.ops = {"SETATTR"},
       .field = "valid",
       .offset = offsetof(fuse_setattr_in, valid),
       .width = sizeof(fuse_setattr_in::valid),
       .bits = FATTR_LOCKOWNER,
       .reason = "says that lock_owner is set, which is left out",
       .not_granted = FUSE_POSIX_LOCKS},
      {.ops = {"SETATTR"},
       .field = "lock_owner",
       .offset = offsetof(fuse_setattr_in, lock_owner),
       .width = sizeof(fuse_setattr_in::lock_owner),
       .bits = std::numeric_limits<uint64_t>::max(),
       .reason = "whose locks a truncate meets, for a server that keeps locks "
                 "(fs/fuse/dir.c, fuse_do_setattr, Linux v6.12 and v7.3-rc7): "
                 "dcfs keeps none, the kernel does",
       .not_granted = FUSE_POSIX_LOCKS},
      Padding({"ACCESS"}, "padding", offsetof(fuse_access_in, padding)),
      Padding({"FLUSH"}, "unused", offsetof(fuse_flush_in, unused)),
      Padding({"FLUSH"}, "padding", offsetof(fuse_flush_in, padding)),
      Padding({"FALLOCATE"}, "padding", offsetof(fuse_fallocate_in, padding)),
      Padding({"LSEEK"}, "padding", offsetof(fuse_lseek_in, padding)),
      Padding({"BATCH_FORGET"}, "dummy", offsetof(fuse_batch_forget_in, dummy)),
      {.ops = {"RELEASE"},
       .field = "release_flags",
       .offset = offsetof(fuse_release_in, release_flags),
       .width = sizeof(fuse_release_in::release_flags),
       .bits = kWholeWord &
               ~uint64_t{FUSE_RELEASE_FLUSH | FUSE_RELEASE_FLOCK_UNLOCK},
       .reason = "the header names two flags of the word, which are compared",
       .not_granted = 0},
      // fuse_file_release (fs/fuse/file.c, Linux v6.12, v6.18 and v7.3-rc7)
      // sets both for a file or directory that was locked by flock(2) through
      // the server (`ff->flock`).
      {.ops = {"RELEASEDIR"},
       .field = "release_flags",
       .offset = offsetof(fuse_release_in, release_flags),
       .width = sizeof(fuse_release_in::release_flags),
       .bits = kWholeWord,
       .reason = "the one the kernel sets is of an flock(2) the server keeps",
       .not_granted = FUSE_FLOCK_LOCKS},
      {.ops = {"RELEASEDIR"},
       .field = "lock_owner",
       .offset = offsetof(fuse_release_in, lock_owner),
       .width = sizeof(fuse_release_in::lock_owner),
       .bits = std::numeric_limits<uint64_t>::max(),
       .reason = "the owner of that flock(2)",
       .not_granted = FUSE_FLOCK_LOCKS},
      Padding({"MKNOD"}, "padding", offsetof(fuse_mknod_in, padding)),
      Padding({"RENAME2"}, "padding", offsetof(fuse_rename2_in, padding)),
      Padding({"GETXATTR", "LISTXATTR"}, "padding",
              offsetof(fuse_getxattr_in, padding)),
      Padding({"FSYNC", "FSYNCDIR"}, "padding",
              offsetof(fuse_fsync_in, padding)),
      {.ops = {"FSYNC", "FSYNCDIR"},
       .field = "fsync_flags",
       .offset = offsetof(fuse_fsync_in, fsync_flags),
       .width = sizeof(fuse_fsync_in::fsync_flags),
       .bits = kWholeWord & ~uint64_t{FUSE_FSYNC_FDATASYNC},
       .reason = kOneFlag,
       .not_granted = 0},
      // The one flag of both words, FUSE_OPEN_KILL_SUIDGID, asks the server to
      // clear setuid and setgid of a file the open truncates (kernel source of
      // Linux v6.12, v6.18 and v7.3-rc7).
      {.ops = {"OPEN", "OPENDIR"},
       .field = "open_flags",
       .offset = offsetof(fuse_open_in, open_flags),
       .width = sizeof(fuse_open_in::open_flags),
       .bits = kWholeWord,
       .reason = "fuse_send_open (fs/fuse/file.c) sets the flag only with "
                 "O_TRUNC, which it takes out without FUSE_ATOMIC_O_TRUNC",
       .not_granted = FUSE_ATOMIC_O_TRUNC},
      {.ops = {"CREATE", "TMPFILE"},
       .field = "open_flags",
       .offset = offsetof(fuse_create_in, open_flags),
       .width = sizeof(fuse_create_in::open_flags),
       .bits = kWholeWord,
       .reason = "the file is new, so nothing is truncated: fuse_atomic_open "
                 "(fs/fuse/dir.c) sends a CREATE only for a name just found "
                 "absent, and a TMPFILE has no name",
       .not_granted = 0},
      Padding({"INIT"}, "unused", offsetof(fuse_init_in, unused),
              std::size(fuse_init_in{}.unused)),
      Padding({"READ", "READDIR", "READDIRPLUS"}, "padding",
              offsetof(fuse_read_in, padding)),
      {.ops = {"READ", "READDIR", "READDIRPLUS"},
       .field = "read_flags",
       .offset = offsetof(fuse_read_in, read_flags),
       .width = sizeof(fuse_read_in::read_flags),
       .bits = kWholeWord,
       .reason = "its one flag says that lock_owner is set, which is left out",
       .not_granted = FUSE_POSIX_LOCKS},
      {.ops = {"READ", "READDIR", "READDIRPLUS"},
       .field = "lock_owner",
       .offset = offsetof(fuse_read_in, lock_owner),
       .width = sizeof(fuse_read_in::lock_owner),
       .bits = std::numeric_limits<uint64_t>::max(),
       .reason = kNoLocks,
       .not_granted = FUSE_POSIX_LOCKS},
      {.ops = {"READDIR", "READDIRPLUS"},
       .field = "flags",
       .offset = offsetof(fuse_read_in, flags),
       .width = sizeof(fuse_read_in::flags),
       .bits = kWholeWord,
       .reason = "the open flags of a directory, which change no reading of "
                 "it: dcfs has them from OPENDIR",
       .not_granted = 0},
      Padding({"WRITE"}, "padding", offsetof(fuse_write_in, padding)),
      // FUSE_WRITE_KILL_SUIDGID: the kernel sends the removal as a SETATTR
      // before the write (docs/design.md, "Write"), and a test of dir_cache_fs
      // holds that dcfs's write does the same with the flag as without.
      {.ops = {"WRITE"},
       .field = "write_flags",
       .offset = offsetof(fuse_write_in, write_flags),
       .width = sizeof(fuse_write_in::write_flags),
       .bits = kWholeWord & ~uint64_t{FUSE_WRITE_CACHE},
       .reason =
           "of the two other flags one says that lock_owner is set, which "
           "is left out, and one asks for what a SETATTR did before",
       .not_granted = FUSE_POSIX_LOCKS},
      {.ops = {"WRITE"},
       .field = "lock_owner",
       .offset = offsetof(fuse_write_in, lock_owner),
       .width = sizeof(fuse_write_in::lock_owner),
       .bits = std::numeric_limits<uint64_t>::max(),
       .reason = kNoLocks,
       .not_granted = FUSE_POSIX_LOCKS},
  });
  return *kLeftOut;
}

// The bits of `value`, `width` bytes, as they lie in memory.
std::vector<uint8_t> InMemory(uint64_t value, size_t width) {
  std::vector<uint8_t> bytes(width);
  if (width == sizeof(uint32_t)) {
    auto narrow = std::bit_cast<std::array<uint8_t, sizeof(uint32_t)>>(
        static_cast<uint32_t>(value));
    std::ranges::copy(narrow, bytes.begin());
  } else {
    std::ranges::copy(std::bit_cast<std::array<uint8_t, sizeof(value)>>(value),
                      bytes.begin());
  }
  return bytes;
}

// The bits LeftOutFields names of the struct of `name`, `size` bytes.
std::vector<uint8_t> LeftOutBits(std::string_view name, size_t size) {
  std::vector<uint8_t> bits(size);
  for (const LeftOut &left_out : LeftOutFields()) {
    if (std::ranges::find(left_out.ops, name) == left_out.ops.end()) {
      continue;
    }
    std::vector<uint8_t> field = InMemory(left_out.bits, left_out.width);
    for (size_t i = 0; i < field.size() * left_out.times; ++i) {
      bits[left_out.offset + i] |= field[i % field.size()];
    }
  }
  return bits;
}

// The bits of each byte of the struct of `name` that are neither in `compared`
// nor left out, and those that are both; empty when there are none.
std::string WronglyAccounted(std::string_view name,
                             const std::vector<uint8_t> &compared) {
  std::vector<uint8_t> left_out = LeftOutBits(name, compared.size());
  std::string text;
  for (size_t i = 0; i < compared.size(); ++i) {
    uint8_t both = compared[i] & left_out[i];
    auto neither = static_cast<uint8_t>(~(compared[i] | left_out[i]));
    if (neither != 0) {
      absl::StrAppend(&text, "byte ", i, ": bits 0x", absl::Hex(neither),
                      " neither compared nor in LeftOutFields\n");
    }
    if (both != 0) {
      absl::StrAppend(&text, "byte ", i, ": bits 0x", absl::Hex(both),
                      " in LeftOutFields and compared\n");
    }
  }
  return text;
}

// ---- The messages ----

// `size` distinct bytes: start, start + 1, ...
std::string Distinct(uint8_t start, size_t size) {
  std::string bytes(size, '\0');
  for (size_t i = 0; i < size; ++i) {
    bytes[i] = static_cast<char>(start + i);
  }
  return bytes;
}

// A string of `length` bytes with a NUL where `nuls` has a bit set, and the
// letters a, b, ... elsewhere.
std::string Region(size_t length, uint32_t nuls) {
  std::string region(length, '\0');
  for (size_t i = 0; i < length; ++i) {
    bool nul = ((nuls >> i) % 2) != 0;
    region[i] = nul ? '\0' : static_cast<char>('a' + i);
  }
  return region;
}

// Whether the shape's structs all come before its strings and a payload last,
// the order the messages are made in and RowItemKind names the kinds in.
bool StructsThenStrings(const Shape &shape) {
  return std::ranges::is_sorted(shape.items, {}, &RowItem::kind);
}

// The messages of a shape with no string: every length up to twice its
// struct bytes and kGrowth more.
void AddStructMessages(uint8_t start, size_t fixed,
                       std::vector<std::string> &messages) {
  for (size_t size = 0; size <= (2 * fixed) + kGrowth; ++size) {
    messages.push_back(Distinct(start, size));
  }
}

// The messages of a shape with a string: every shorter than its struct
// bytes, and the whole struct bytes with every string up to kMaxRegion.
void AddStringMessages(uint8_t start, size_t fixed,
                       std::vector<std::string> &messages) {
  for (size_t size = 0; size < fixed; ++size) {
    messages.push_back(Distinct(start, size));
  }
  for (size_t length = 0; length <= kMaxRegion; ++length) {
    for (uint32_t nuls = 0; nuls < (uint32_t{1} << length); ++nuls) {
      messages.push_back(Distinct(start, fixed) + Region(length, nuls));
    }
  }
}

// The messages of a shape whose payload `count_at` bytes into its structs
// counts: every string of up to kMaxRegion bytes over {NUL, not NUL} after the
// structs, for every count up to one more than that, so that each place the
// name may end meets a payload one short, exact and one over; the counts an
// addition to a 32-bit or a signed size would wrap at; and payloads longer than
// one read of a page, with their count off by one each way.
void AddCountedMessages(size_t fixed, size_t count_at,
                        std::vector<std::string> &messages) {
  constexpr uint32_t kMax = std::numeric_limits<uint32_t>::max();
  constexpr uint32_t kSign = uint32_t{1} << 31;
  constexpr uint32_t kLong = 65536;
  std::vector<uint32_t> counts = {kSign - 1, kSign, kSign + 1};
  for (uint32_t near = 0; near <= kMaxRegion + 1; ++near) {
    counts.push_back(near);
    counts.push_back(kMax - near);
    counts.push_back(kMax - static_cast<uint32_t>(fixed) - near);
  }
  auto counted = [&](uint8_t start, uint32_t count, std::string_view rest) {
    std::string message = Distinct(start, fixed);
    Store(std::span<char>(message).subspan(count_at), count);
    messages.push_back(absl::StrCat(message, rest));
  };
  for (uint32_t count : counts) {
    for (size_t length = 0; length <= kMaxRegion; ++length) {
      for (uint32_t nuls = 0; nuls < (uint32_t{1} << length); ++nuls) {
        counted(kStarts[0], count, Region(length, nuls));
      }
    }
  }
  for (uint8_t start : kStarts) {
    std::string rest = absl::StrCat(kNameTail, std::string(kLong, 'v'));
    for (uint32_t count : {kLong - 1, kLong, kLong + 1}) {
      counted(start, count, rest);
    }
  }
}

// The messages of a shape whose payload is structs of `each` bytes, which the
// 32 bits `count_at` count: lists of a few, whole, a byte short and a byte
// over, with the counts around theirs, and with those that are the same, or one
// more, when the product is taken in 32 bits.
void AddListMessages(size_t fixed, size_t count_at, size_t each,
                     std::vector<std::string> &messages) {
  constexpr uint32_t kMost = 3;
  constexpr uint64_t kWords = uint64_t{1} << 32;
  for (uint32_t structs = 0; structs <= kMost; ++structs) {
    std::vector<uint32_t> counts = {structs, structs + 1,
                                    std::numeric_limits<uint32_t>::max()};
    if (structs > 0) {
      counts.push_back(structs - 1);
    }
    for (uint64_t wraps = kWords / each; wraps < kWords; wraps *= 2) {
      counts.push_back(static_cast<uint32_t>(wraps) + structs);
    }
    for (uint32_t count : counts) {
      std::string message = Distinct(kStarts[0], fixed);
      Store(std::span<char>(message).subspan(count_at), count);
      std::string list = Distinct(kStarts[1], structs * each);
      messages.push_back(absl::StrCat(message, list));
      messages.push_back(absl::StrCat(message, list, "x"));
      if (!list.empty()) {
        list.pop_back();
        messages.push_back(absl::StrCat(message, list));
      }
    }
  }
}

// The struct bytes of a message, distinct, with `field` set to `value`.
std::string WithValue(size_t fixed, const ValueCase &field, uint64_t value) {
  std::string bytes = Distinct(kStarts[0], fixed);
  if (field.width == sizeof(uint32_t)) {
    Store(std::span<char>(bytes).subspan(field.offset),
          static_cast<uint32_t>(value));
  } else {
    Store(std::span<char>(bytes).subspan(field.offset), value);
  }
  return bytes;
}

// The messages that set one field to each of its values, and those whose
// struct bytes are all alike (every bit clear, or set, or only the sign).
// Each is followed by `names`, which make a message of a shape with strings
// valid, and by a payload, which `payload` counts, in a shape with one.
void AddValueMessages(size_t fixed, const std::vector<ValueCase> &cases,
                      std::string_view names, const RowItem *payload,
                      std::vector<std::string> &messages) {
  constexpr uint32_t kCounted = 4;
  auto add = [&](std::string bytes) {
    std::string data;
    if (payload != nullptr) {
      uint32_t count = kCounted;
      data = Distinct(kStarts[0], count * payload->size);
      Store(std::span<char>(bytes).subspan(payload->count_at), count);
    }
    messages.push_back(absl::StrCat(bytes, names, data));
  };
  for (const ValueCase &field : cases) {
    for (uint64_t value : field.values) {
      add(WithValue(fixed, field, value));
    }
  }
  for (uint8_t byte : kUniformBytes) {
    add(std::string(fixed, static_cast<char>(byte)));
  }
}

// The arguments of every message of the set the header describes, for
// `shape` and the fields of it whose values matter.
std::vector<std::string> Messages(const Shape &shape,
                                  const std::vector<ValueCase> &cases = {}) {
  EXPECT_TRUE(StructsThenStrings(shape)) << "a struct after a string or both "
                                         << "after a payload";
  const RowItem *payload = ItemOf(shape, RowItemKind::kPayload);
  std::vector<std::string> messages;
  for (uint8_t start : kStarts) {
    if (HasString(shape)) {
      AddStringMessages(start, StructBytes(shape), messages);
    } else {
      AddStructMessages(start, StructBytes(shape), messages);
    }
  }
  if (StructBytes(shape) > 0) {
    std::string names;
    for (const RowItem &item : shape.items) {
      absl::StrAppend(&names, item.kind == RowItemKind::kString
                                  ? kNameTail
                                  : std::string_view());
    }
    AddValueMessages(StructBytes(shape), cases, names, payload, messages);
  }
  if (payload != nullptr && payload->size == 1) {
    AddCountedMessages(StructBytes(shape), payload->count_at, messages);
  } else if (payload != nullptr) {
    AddListMessages(StructBytes(shape), payload->count_at, payload->size,
                    messages);
  }
  return messages;
}

std::string Hex(std::string_view bytes) {
  std::string text;
  for (char byte : bytes) {
    absl::StrAppend(&text,
                    absl::Hex(static_cast<uint8_t>(byte), absl::kZeroPad2));
  }
  return text;
}

// The INIT flags dcfs grants a kernel that offers every one.
uint64_t Granted() {
  constexpr uint32_t kPageSize = 4096;
  absl::StatusOr<InitChoice> choice =
      ChooseInit({.major = kFuseProtocolMajor,
                  .minor = kFuseProtocolMinor,
                  .flags = ~uint64_t{0}},
                 /*max_backing_stack_depth=*/0, kPageSize);
  EXPECT_THAT(choice, absl_testing::IsOk());
  return choice.ok() ? choice->grants.flags() : 0;
}

// Whether a kernel may send dcfs this shape, by what dcfs grants.
bool SentToDcfs(const DerivedRow &row) {
  static const uint64_t kGranted = Granted();
  EXPECT_EQ(row.without & kGranted, 0u)
      << "dcfs grants a flag that ends the shape it decodes";
  return !row.older_minor && (row.needs == 0 || (row.needs & kGranted) != 0);
}

// The shape of `row`, with the payload of no bytes that its guard says it has.
Shape WithNoBytes(const DerivedRow &row) {
  Shape shape = row.in;
  shape.items.push_back(row.no_bytes.value_or(RowItem{}));
  return shape;
}

// The one shape the derived rows of `name` that dcfs may be sent give on all
// the kernels: that of a row that has it with no bytes in its payload is the
// same.
Shape ShapeOf(const std::string &name, const Op &op) {
  Shape shape;
  bool sent = false;
  for (const DerivedRow &row : op.rows) {
    if (SentToDcfs(row) &&
        (!sent || row.in.items.size() > shape.items.size())) {
      shape = row.in;
      sent = true;
    }
  }
  for (const DerivedRow &row : op.rows) {
    if (!SentToDcfs(row) ||
        (row.no_bytes.has_value() && WithNoBytes(row) == shape)) {
      continue;
    }
    EXPECT_EQ(row.in, shape)
        << name << ": the rows give two shapes (" << row.kernel
        << " differs): this test compares one";
  }
  EXPECT_TRUE(sent) << name << ": no row dcfs may be sent";
  return shape;
}

// How the decoder and the reference differ on `args`, if they do; and whether
// both accepted it.
struct Verdict {
  std::string difference;
  bool accepted = false;
};

// Adds to `compared`, one byte for each of the struct's, the bits of the
// accepted message `args` that its comparison depends on: with that bit alone
// changed, and `body` as it was decoded, the reference places the parts
// elsewhere or `check` finds a mismatch.
void MarkCompared(const Shape &shape, Check check, const RequestBody &body,
                  const Layout &layout, std::span<char> args,
                  std::vector<uint8_t> &compared) {
  std::string_view changed(args.data(), args.size());
  for (size_t i = 0; i < compared.size(); ++i) {
    for (int bit = 0; bit < std::numeric_limits<uint8_t>::digits; ++bit) {
      auto mask = static_cast<uint8_t>(1U << static_cast<unsigned>(bit));
      if ((compared[i] & mask) != 0) {
        continue;
      }
      char original = args[i];
      args[i] = static_cast<char>(static_cast<uint8_t>(original) ^ mask);
      if (PlaceInRow(shape, changed) != layout ||
          !check(body, changed, layout).empty()) {
        compared[i] |= mask;
      }
      args[i] = original;
    }
  }
}

// The verdict on the message `args` that both accepted, as `body` and as
// `layout`.
Verdict CompareAccepted(const Shape &shape, Check check,
                        const RequestBody &body, const Layout &layout,
                        std::span<char> args, std::vector<uint8_t> &compared) {
  Verdict verdict = {
      .difference =
          check(body, std::string_view(args.data(), args.size()), layout),
      .accepted = true};
  if (verdict.difference.empty()) {
    MarkCompared(shape, check, body, layout, args, compared);
  }
  return verdict;
}

Verdict Compare(uint32_t opcode, const Shape &shape, Check check,
                std::string_view args, std::vector<uint8_t> &compared) {
  std::vector<char> storage;
  absl::StatusOr<DecodedRequest> decoded = Decode(opcode, args, storage);
  std::optional<Layout> layout = PlaceInRow(shape, args);
  if (decoded.ok() != layout.has_value()) {
    return {.difference = decoded.ok()
                              ? "the decoder accepts, the table refuses"
                              : "the decoder refuses, the table accepts"};
  }
  if (decoded.ok()) {
    return CompareAccepted(
        shape, check, decoded->body, layout.value_or(Layout{}),
        std::span(storage).subspan(sizeof(fuse_in_header), args.size()),
        compared);
  }
  return {};
}

TEST(DecoderCheckTest, TheDerivedRowsOfEveryKernelAreComparable) {
  Table table = LoadTable();
  ASSERT_FALSE(table.ops.empty());
  ExpectEveryDerivedRowRead(table);
  absl::btree_set<std::string> kernels;
  for (const auto &[name, op] : table.ops) {
    for (const auto &[kernel, counts] : op.kernels) {
      kernels.insert(kernel);
    }
  }
  EXPECT_EQ(kernels.size(), kPinnedKernels);
  for (const std::string &kernel : kernels) {
    ASSERT_TRUE(table.largest_compat.contains(kernel))
        << kernel << ": no `compat minor < ...` row, so its compat stage may "
        << "rewrite a request at any minor";
    EXPECT_LE(table.largest_compat.at(kernel), kFuseProtocolMinor) << kernel;
  }
}

// A page flag of a row that has no such bytes is refused, whatever the row's
// guard and function, but for the two that fuse_direct_io's rows have of no
// request; and the table does have those, so the exemption is needed.
TEST(DecoderCheckTest, APageFlagWithoutItsBytesIsRefused) {
  auto row = [](std::string_view function, std::string_view op,
                std::string_view flag) {
    bool read = op == "15[FUSE_READ]";
    return absl::StrCat(
        "6.18.68 fs/fuse/", function, "#1 derived | via=v | op=", op, " | in=",
        read ? "40[sizeof(ia->read.in)]"
             : "40[sizeof(ia->write.in)];bytes[len == arg0.fuse_write_in.size]",
        " | out=",
        read ? "bytes[len == arg0.fuse_read_in.size]"
             : "8[sizeof(ia->write.out)]",
        " | flags=", flag, " | compat=none | guard=opaque");
  };
  constexpr std::string_view kRead = "15[FUSE_READ]";
  constexpr std::string_view kWrite = "16[FUSE_WRITE]";
  constexpr std::string_view kDirect = "file.c:fuse_direct_io";
  constexpr std::string_view kRefusal = "a flag of bytes the row does not have";
  for (const std::string &refused :
       {row("file.c:fuse_perform_write", kWrite, "out_pages:1"),
        row("file.c:fuse_do_readfolio", kRead, "in_pages:1"),
        row("dir.c:fuse_direct_io", kRead, "in_pages:1"),
        row(kDirect, kWrite, "page_zeroing:1"),
        row(kDirect, kWrite, "page_replace:1")}) {
    EXPECT_NONFATAL_FAILURE(ReadTable(refused), std::string(kRefusal));
  }
  for (const std::string &taken :
       {row(kDirect, kRead, "in_pages:1"), row(kDirect, kWrite, "out_pages:1"),
        row("file.c:fuse_do_readfolio", kRead, "out_pages:1"),
        row("file.c:fuse_perform_write", kWrite, "in_pages:1")}) {
    ReadTable(taken);
  }
  std::string table = Read("TABLE");
  EXPECT_THAT(table, testing::ContainsRegex(
                         "fuse_direct_io#.*FUSE_READ.*flags=in_pages:1"));
  EXPECT_THAT(table,
              testing::ContainsRegex(
                  "fuse_direct_io#.*FUSE_WRITE.*flags=in_pages:0,out_pages:1"));
}

// The kernels an op's rows are from.
absl::btree_set<std::string> RowKernels(const Op &op) {
  absl::btree_set<std::string> kernels;
  for (const DerivedRow &row : op.rows) {
    kernels.insert(row.kernel);
  }
  return kernels;
}

// The kernels a `partly: kernels=A,B; ...` reason says the op is compared on.
absl::btree_set<std::string> NamedKernels(std::string_view reason) {
  absl::ConsumePrefix(&reason, "partly: kernels=");
  absl::btree_set<std::string> kernels =
      absl::StrSplit(reason.substr(0, reason.find(';')), ',');
  return kernels;
}

// A listed reason says what the table says of the op: `partly` for an op with
// rows, on the kernels the line names; `refused`, `hand-built` and `no
// derived row` for the ops the counts of some kernel (or of none) say so.
void ExpectReasonMatchesTable(const std::string &name, std::string_view reason,
                              const Table &table) {
  Op none;
  auto found = table.ops.find(name);
  const Op &op = found != table.ops.end() ? found->second : none;
  bool partly = absl::StartsWith(reason, "partly:");
  EXPECT_EQ(partly, !op.rows.empty())
      << name << " has " << (op.rows.empty() ? "no rows" : "rows")
      << ", which its reason (`partly:` or not) does not say: " << reason;
  if (partly) {
    EXPECT_EQ(NamedKernels(reason), RowKernels(op))
        << name << ": the kernels its `partly:` line names are not those its "
        << "rows are from: " << reason;
    return;
  }
  Counts total;
  for (const auto &[kernel, counts] : op.kernels) {
    total.derived += counts.derived;
    total.refused += counts.refused;
    total.hand_built += counts.hand_built;
  }
  if (absl::StartsWith(reason, "refused:")) {
    EXPECT_GT(total.refused, 0) << name << " is no refused op: " << reason;
  } else if (absl::StartsWith(reason, "hand-built:")) {
    EXPECT_GT(total.hand_built, 0)
        << name << " is no hand-built op: " << reason;
  } else if (absl::StartsWith(reason, "no derived row")) {
    EXPECT_EQ(total.derived + total.refused + total.hand_built, 0)
        << name << " has a row of a kernel: " << reason;
  } else {
    ADD_FAILURE() << name << ": a reason of no kind the file's header names: "
                  << reason;
  }
}

TEST(DecoderCheckTest, EveryOpTheDecoderServesIsCheckedOrListed) {
  Table table = LoadTable();
  absl::btree_map<std::string, std::string> listed = ReadUnchecked();
  absl::btree_map<std::string, uint32_t> served = ServedOps(table);
  absl::btree_set<std::string> checked_fully;
  for (const auto &[name, opcode] : served) {
    auto op = table.ops.find(name);
    bool fully = op != table.ops.end() && CheckedFully(op->second);
    if (fully) {
      checked_fully.insert(name);
      EXPECT_FALSE(listed.contains(name))
          << name << " is checked fully now: delete its line of "
          << "decoder_unchecked.txt";
    } else {
      EXPECT_TRUE(listed.contains(name))
          << name << " (opcode " << opcode << ") is served and not checked "
          << "against every derived row: check it or list it, with a "
          << "reason, in decoder_unchecked.txt";
    }
  }
  for (const auto &[name, reason] : listed) {
    EXPECT_TRUE(served.contains(name))
        << name << " is listed but the decoder does not serve it: delete its "
        << "line of decoder_unchecked.txt";
    ExpectReasonMatchesTable(name, reason, table);
  }
  std::cout << "served: " << served.size()
            << " ops; checked fully: " << checked_fully.size() << " ("
            << absl::StrJoin(checked_fully, " ")
            << "); listed: " << listed.size() << "\n";
}

// Each way the kernel is known to send these ops has a row on each kernel: one
// whose object the extractor stopped following would be a refusal that names no
// op, which no count of the op shows.
TEST(DecoderCheckTest, EachKnownPathOfTheAsynchronousOpsHasARow) {
  std::vector<std::string> lines = absl::StrSplit(Read("TABLE"), '\n');
  absl::btree_set<std::string> kernels;
  for (const auto &[name, op] : LoadTable().ops) {
    for (const auto &[kernel, counts] : op.kernels) {
      kernels.insert(kernel);
    }
  }
  EXPECT_EQ(kernels.size(), kPinnedKernels);
  struct SentBy {
    std::string_view function;
    std::string_view via;  // the callee that sends, or empty for any
    std::string_view op;
    std::string_view series =
        {};  // the one that has the path, or empty for each
  };
  constexpr auto kPaths = std::to_array<SentBy>(
      {{.function = "file.c:fuse_readahead#1",
        .via = "fuse_send_readpages | ",
        .op = "READ]"},
       {.function = "file.c:fuse_direct_io#1",
        .via = "fuse_send_write | ",
        .op = "WRITE]"},
       {.function = "file.c:fuse_direct_io#2",
        .via = "fuse_send_read | ",
        .op = "READ]"},
       {.function = "file.c:fuse_flush_writepages#1",
        .via = "fuse_send_writepage | ",
        .op = "WRITE]"},
       {.function = "file.c:fuse_file_put#1", .via = "", .op = "RELEASE]"},
       {.function = "file.c:fuse_file_put#2", .via = "", .op = "RELEASE]"},
       {.function = "file.c:fuse_file_put#1", .via = "", .op = "RELEASEDIR]"},
       {.function = "file.c:fuse_file_put#2", .via = "", .op = "RELEASEDIR]"},
       {.function = "ioctl.c:fuse_do_ioctl#1", .via = "", .op = "IOCTL]"},
       {.function = "ioctl.c:fuse_priv_ioctl#1", .via = "", .op = "IOCTL]"},
       {.function = "dev.c:fuse_read_single_forget#1",
        .via = "",
        .op = "FORGET]"},
       {.function = "dev.c:fuse_read_batch_forget#1",
        .via = "",
        .op = "BATCH_FORGET]"},
       {.function = "dev.c:fuse_read_interrupt#1",
        .via = "",
        .op = "INTERRUPT]"},
       {.function = "file.c:fuse_handle_readahead#1",
        .via = "fuse_send_readpages | ",
        .op = "READ]",
        .series = "7.3."},
       {.function = "file.c:fuse_writepage_end#1",
        .via = "fuse_send_writepage | ",
        .op = "WRITE]",
        .series = "6.12."}});
  for (const std::string &kernel : kernels) {
    for (const auto &[function, via, op, series] : kPaths) {
      if (!kernel.starts_with(series)) {
        continue;
      }
      std::string head =
          absl::StrCat(kernel, " fs/fuse/", function, " derived | via=", via);
      EXPECT_TRUE(std::ranges::any_of(
          lines,
          [&](const std::string &line) {
            return absl::StartsWith(line, head) &&
                   absl::StrContains(line, absl::StrCat("[FUSE_", op));
          }))
          << head << " of " << op;
    }
  }
}

// The file of a row `KERNEL FILE:FUNC...`.
std::string_view FileOf(std::string_view line) {
  std::vector<std::string_view> words = absl::StrSplit(line, ' ');
  return words.size() < 2 ? "" : words[1].substr(0, words[1].find(':'));
}

// A refusal that names no op may be a send of any, and the table's counts of an
// op do not have it. In a file that sends READ or WRITE, whose requests go by
// more ways than a path can be known by name, there is none.
TEST(DecoderCheckTest, NoRefusalWhereDataIsSentLeavesItsOpUnsaid) {
  absl::btree_set<std::string> files;
  std::string table = Read("TABLE");
  for (std::string_view line : absl::StrSplit(table, '\n')) {
    if (absl::StrContains(line, " derived | ") &&
        (absl::StrContains(line, "[FUSE_READ]") ||
         absl::StrContains(line, "[FUSE_WRITE]"))) {
      files.emplace(FileOf(line));
    }
  }
  EXPECT_THAT(files, testing::Contains("fs/fuse/file.c"));
  std::string refusals = Read("REFUSALS");
  for (std::string_view line : absl::StrSplit(refusals, '\n')) {
    EXPECT_FALSE(!line.starts_with('#') && files.contains(FileOf(line)) &&
                 !absl::StrContains(line, " | op="))
        << line;
  }
}

struct OpOutcome {
  size_t cases = 0;
  size_t accepted = 0;
};

// Every message of the op's set against the decoder and the reference, and,
// where the op has a flag word, whether each of its bits was seen set and
// clear in an accepted message.
OpOutcome CompareOp(const std::string &name, uint32_t opcode,
                    const Shape &shape, const Expectation &expectation) {
  OpOutcome outcome;
  size_t failures = 0;
  uint32_t seen_set = 0;
  uint32_t seen_clear = 0;
  std::vector<uint8_t> compared(expectation.uapi_struct_size);
  for (const std::string &args : Messages(shape, expectation.values)) {
    Verdict verdict = Compare(opcode, shape, expectation.check, args, compared);
    ++outcome.cases;
    outcome.accepted += verdict.accepted ? 1 : 0;
    if (verdict.accepted && expectation.flag_word.has_value()) {
      auto word = Load<uint32_t>(
          args, {.offset = *expectation.flag_word, .size = sizeof(uint32_t)});
      seen_set |= word;
      seen_clear |= ~word;
    }
    if (!verdict.difference.empty() && failures++ < kMaxReported) {
      ADD_FAILURE() << name << ": " << verdict.difference << " on "
                    << args.size() << " bytes: " << Hex(args);
    }
  }
  if (expectation.flag_word.has_value()) {
    EXPECT_EQ(seen_set, std::numeric_limits<uint32_t>::max())
        << name << ": a flag bit never set in an accepted message";
    EXPECT_EQ(seen_clear, std::numeric_limits<uint32_t>::max())
        << name << ": a flag bit never clear in an accepted message";
  }
  EXPECT_EQ(WronglyAccounted(name, compared), "") << name;
  return outcome;
}

TEST(DecoderCheckTest, TheDecodersAgreeWithTheTable) {
  Table table = LoadTable();
  absl::btree_map<std::string, uint32_t> served = ServedOps(table);
  size_t cases = 0;
  size_t accepted = 0;
  absl::btree_map<std::string, size_t> accepted_by_op;
  for (const auto &[name, opcode] : served) {
    auto op = table.ops.find(name);
    if (op == table.ops.end() || op->second.rows.empty()) {
      continue;
    }
    SCOPED_TRACE(name);
    Shape shape = ShapeOf(name, op->second);
    auto expectation = Expectations().find(name);
    ASSERT_NE(expectation, Expectations().end())
        << "no expectations for " << name << ": say what its decoded request "
        << "holds";
    ASSERT_EQ(StructBytes(shape), expectation->second.uapi_struct_size)
        << "the table's struct is not the UAPI struct dcfs reads";
    OpOutcome outcome = CompareOp(name, opcode, shape, expectation->second);
    cases += outcome.cases;
    accepted += outcome.accepted;
    accepted_by_op[name] += outcome.accepted;
  }
  // An expectation of an op that was not compared, or never with a message
  // both took, checks nothing.
  for (const auto &[name, expectation] : Expectations()) {
    EXPECT_GT(accepted_by_op[name], 0u)
        << name << " has an expectation and no message of it was accepted";
  }
  std::cout << cases << " messages, " << accepted << " accepted\n";
  EXPECT_GT(accepted, 0u);
}

// A field is left out for a reason, and some reasons rest on an INIT flag dcfs
// does not grant.
TEST(DecoderCheckTest, TheReasonsOfTheFieldsLeftOutHold) {
  uint64_t granted = Granted();
  EXPECT_NE(granted, 0u);
  for (const LeftOut &left_out : LeftOutFields()) {
    EXPECT_EQ(left_out.not_granted & granted, 0u)
        << left_out.field << ": " << left_out.reason;
    for (std::string_view op : left_out.ops) {
      EXPECT_TRUE(Expectations().contains(op)) << op << " is not compared";
    }
  }
}

// A shape the kernel sends only with an INIT flag dcfs does not grant: should
// one come, the decoder must refuse it, never read it as the shape it knows.
// SETXATTR's 16-byte struct (FUSE_SETXATTR_EXT) puts setxattr_flags and a
// padding where the name starts. The padding is zero (fs/fuse/xattr.c,
// fuse_setxattr clears the struct, Linux v6.12, v6.18 and v7.3-rc7; the table
// does not say so), so the name read ends in it and what is left is always
// longer than the size.
TEST(DecoderCheckTest, AShapeOfAFlagDcfsDoesNotGrantIsRefused) {
  Table table = LoadTable();
  const Op &op = table.ops.at("SETXATTR");
  absl::btree_set<std::string> kernels;
  size_t cases = 0;
  size_t failures = 0;
  for (const DerivedRow &row : op.rows) {
    if (SentToDcfs(row)) {
      continue;
    }
    ASSERT_EQ(StructBytes(row.in), sizeof(fuse_setxattr_in)) << row.kernel;
    kernels.insert(row.kernel);
    for (std::string args : Messages(row.in)) {
      if (!PlaceInRow(row.in, args).has_value()) {
        continue;
      }
      std::ranges::fill(
          std::span<char>(args).subspan(offsetof(fuse_setxattr_in, padding),
                                        sizeof(fuse_setxattr_in::padding)),
          '\0');
      ++cases;
      if (Accepts(op.value, args) && failures++ < kMaxReported) {
        ADD_FAILURE() << "accepted, " << args.size() << " bytes: " << Hex(args);
      }
    }
  }
  EXPECT_EQ(kernels.size(), kPinnedKernels);
  EXPECT_GT(cases, 0u);
}

// A WRITE of a kernel that was told a minor below 9: a struct without
// lock_owner, flags and padding (FUSE_COMPAT_WRITE_IN_SIZE), which dcfs, whose
// minor is later, is not sent. Read as the whole struct, the data that fills it
// is missing from what is left, which is then always shorter than the size
// says.
TEST(DecoderCheckTest, AWriteOfAnOlderMinorIsRefused) {
  Table table = LoadTable();
  const Op &op = table.ops.at("WRITE");
  absl::btree_set<std::string> kernels;
  size_t cases = 0;
  for (const DerivedRow &row : op.rows) {
    if (!row.older_minor) {
      continue;
    }
    ASSERT_EQ(StructBytes(row.in), size_t{FUSE_COMPAT_WRITE_IN_SIZE})
        << row.kernel;
    kernels.insert(row.kernel);
    for (const std::string &args : Messages(row.in)) {
      if (PlaceInRow(row.in, args).has_value()) {
        ++cases;
        EXPECT_FALSE(Accepts(op.value, args)) << Hex(args);
      }
    }
  }
  EXPECT_EQ(kernels.size(), kPinnedKernels);
  EXPECT_GT(cases, 0u);
}

// The first message of the shape `extended`, one that fits `plain` with some
// bytes after it, that the decoder accepts, in hex; empty when there is none.
std::string FirstExtendedAccepted(uint32_t opcode, const Shape &extended,
                                  const Shape &plain) {
  // A NUL, another byte, and a header of extensions with a group
  // (fuse_ext_header of 16 bytes and type 1) or none.
  constexpr std::string_view kHeaders(
      "\x10\0\0\0\x01\0\0\0gggggggg\0\0\0\0\0\0\0", 23);
  for (const std::string &args : Messages(plain)) {
    if (!PlaceInRow(plain, args).has_value()) {
      continue;
    }
    for (std::string_view extension :
         {std::string_view("\0", 1), std::string_view("e"),
          kHeaders.substr(0, 16), kHeaders.substr(16)}) {
      std::string message = absl::StrCat(args, extension);
      EXPECT_TRUE(PlaceInRow(extended, message).has_value());
      if (Accepts(opcode, message)) {
        return Hex(message);
      }
    }
  }
  return "";
}

// An extension comes only to a daemon granted FUSE_SECURITY_CTX or
// FUSE_CREATE_SUPP_GROUP, which dcfs is not. Its row is the row dcfs is sent
// with some bytes more, and the decoder refuses each message that is that, of
// every op that has such a row.
TEST(DecoderCheckTest, AnExtensionIsRefused) {
  Table table = LoadTable();
  absl::btree_map<std::string, uint32_t> served = ServedOps(table);
  size_t rows = 0;
  for (const auto &[name, op] : table.ops) {
    if (!served.contains(name)) {
      continue;
    }
    for (const DerivedRow &row : op.rows) {
      if (ItemOf(row.in, RowItemKind::kExtension) == nullptr) {
        continue;
      }
      ++rows;
      EXPECT_FALSE(SentToDcfs(row)) << name;
      Shape plain = row.in;
      plain.items.pop_back();
      EXPECT_EQ(plain, ShapeOf(name, op)) << name << " on " << row.kernel;
      EXPECT_EQ(FirstExtendedAccepted(op.value, row.in, plain), "")
          << name << " on " << row.kernel;
    }
  }
  EXPECT_GT(rows, 0u);
}

// The room the reply of a sized query has is what the table says counts it:
// the size a handler is given is that field, whatever its value.
TEST(DecoderCheckTest, ACountedReplysRoomIsTheSizeDecoded) {
  Table table = LoadTable();
  size_t rows = 0;
  for (const auto &[name, op] : table.ops) {
    for (const DerivedRow &row : op.rows) {
      if (!row.out_payload.has_value()) {
        continue;
      }
      const RowItem &payload = *row.out_payload;
      ++rows;
      for (const std::string &args :
           Messages(row.in, Expectations().at(name).values)) {
        // Of another op than the two, nothing says where the room is decoded.
        std::optional<size_t> expected;
        if (PlaceInRow(row.in, args).has_value()) {
          expected = PayloadSize(payload, args);
        }
        EXPECT_EQ(RoomDecoded(op.value, args), expected)
            << name << ": " << Hex(args);
      }
    }
  }
  EXPECT_GT(rows, 0u);
}

// The ops whose request is checked and whose reply's size is not, as their rows
// do not say it (`any[...]`): READLINK's is what is left of the kernel's page,
// which fuse_readlink_folio keeps in a struct the extractor does not follow
// (fs/fuse/dir.c); a caller's IOCTL's is a page, or the bytes the request says
// when they are more, of which the kernel takes no more than those
// (fs/fuse/ioctl.c, fuse_do_ioctl). A row that says it, or another that does
// not, fails here.
TEST(DecoderCheckTest, TheRepliesWhoseSizeIsNotCheckedAreTheseAlone) {
  Table table = LoadTable();
  absl::btree_set<std::string> unsaid;
  for (const auto &[name, op] : table.ops) {
    if (std::ranges::any_of(op.rows, &DerivedRow::out_unsaid)) {
      unsaid.insert(name);
    }
  }
  EXPECT_THAT(unsaid, testing::ElementsAre("IOCTL", "READLINK"));
}

// An object that is sent as it was made, or with an OPEN's reply in it: what is
// then the opcode is no op dcfs serves, so whatever follows no handler runs.
TEST(DecoderCheckTest, AnObjectSentUnfilledIsNoOpDcfsServes) {
  std::vector<uint32_t> in_reply;
  for (const OpenReply &reply :
       {OpenReply{.fh = std::numeric_limits<uint64_t>::max(),
                  .backing_id = std::nullopt},
        OpenReply{.backing_id = std::numeric_limits<int32_t>::max()}}) {
    auto encoded = EncodeOpen(reply);
    in_reply.push_back(std::bit_cast<fuse_open_out>(encoded).open_flags);
  }
  absl::btree_set<std::string> kernels;
  for (const auto &[kernel, opcode] : LoadTable().unfilled) {
    kernels.insert(kernel);
    std::vector<uint32_t> opcodes = {0};
    if (opcode != "0[never stored]") {
      ASSERT_EQ(opcode, "any[fuse_open_out.open_flags]") << kernel;
      opcodes = in_reply;
    }
    for (uint32_t value : opcodes) {
      EXPECT_FALSE(Serves(value)) << value;
    }
  }
  EXPECT_EQ(kernels.size(), kPinnedKernels);
}

// The kernel sends an IOCTL again only for a reply with FUSE_IOCTL_RETRY
// (fs/fuse/ioctl.c, fuse_do_ioctl), which no reply of dcfs's has.
TEST(DecoderCheckTest, NoIoctlIsAskedForAgain) {
  for (int32_t result : {0, -1, std::numeric_limits<int32_t>::max()}) {
    std::string reply = EncodeIoctl(result, "bytes");
    EXPECT_EQ(
        Load<fuse_ioctl_out>(reply, {.offset = 0, .size = reply.size()}).flags,
        0u);
  }
}

// Nobody waits for a reply of the rows with `noreply:1`, and of no others.
TEST(DecoderCheckTest, ARequestAwaitsAReplyWhenItsRowSaysSo) {
  size_t rows = 0;
  for (const auto &[name, op] : LoadTable().ops) {
    for (const DerivedRow &row : op.rows) {
      ++rows;
      EXPECT_EQ(AwaitsReply(op.value), !row.noreply)
          << name << " on " << row.kernel;
    }
  }
  EXPECT_GT(rows, 0u);
}

// The fields of a header built by hand that are not zero. dcfs reads the node
// of a FORGET from it, and nothing but the opcode and the length of the two
// others', whose nodes and target are in their arguments
// (dcfs/fuse_dispatch.cc, dcfs/session_loop.cc).
TEST(DecoderCheckTest, TheHeadersBuiltByHandHaveWhatDcfsReads) {
  absl::btree_map<std::string, absl::btree_set<std::string>> headers;
  std::string table = Read("TABLE");
  for (std::string_view line : absl::StrSplit(table, '\n')) {
    std::vector<std::string_view> fields = absl::StrSplit(line, " | ");
    std::string_view header = FieldOf(fields, "header=");
    if (!header.empty() && !line.starts_with('#')) {
      headers[NameOfOp(FieldOf(fields, "op="))].emplace(header);
    }
  }
  using testing::ElementsAre;
  using testing::Pair;
  EXPECT_THAT(
      headers,
      ElementsAre(Pair("BATCH_FORGET", ElementsAre("len,opcode,unique")),
                  Pair("FORGET", ElementsAre("len,nodeid,opcode,unique")),
                  Pair("INTERRUPT", ElementsAre("len,opcode,unique"))));
}

// The ops whose reply's payload must be as long as the request says, or the
// kernel refuses it (out_argvar:0; fs/fuse/dev.c, copy_out_args): the ioctls
// the kernel makes itself, fuse_priv_ioctl's. That a handler's reply is, is not
// this test's.
TEST(DecoderCheckTest, ThePayloadsThatMustFillTheirRoomAreTheseAlone) {
  Table table = LoadTable();
  absl::btree_set<std::string> exact;
  absl::btree_set<std::string> cut_short;
  for (const auto &[name, op] : table.ops) {
    if (std::ranges::any_of(op.rows, &DerivedRow::out_exact)) {
      exact.insert(name);
    }
    if (std::ranges::any_of(op.rows, &DerivedRow::out_short)) {
      cut_short.insert(name);
    }
  }
  EXPECT_THAT(exact, testing::ElementsAre("IOCTL"));
  // And INIT's reply is a struct an older daemon may cut short: dcfs's is
  // whole, by its size, compared below.
  EXPECT_THAT(cut_short, testing::ElementsAre("INIT"));
}

TEST(DecoderCheckTest, AnOpOfTheTableDcfsDoesNotServeIsAnsweredEnosys) {
  Table table = LoadTable();
  absl::btree_map<std::string, uint32_t> served = ServedOps(table);
  size_t cases = 0;
  for (const auto &[name, op] : table.ops) {
    if (op.rows.empty() || served.contains(name)) {
      continue;
    }
    for (const std::string &args : Messages(ShapeOf(name, op))) {
      ++cases;
      std::vector<char> storage;
      absl::StatusOr<DecodedRequest> decoded = Decode(op.value, args, storage);
      EXPECT_TRUE(decoded.ok() &&
                  std::holds_alternative<UnsupportedRequest>(decoded->body))
          << name << " on " << args.size() << " bytes: " << Hex(args);
    }
  }
  EXPECT_GT(cases, 0u);
}

// The size of the body each encoder returns, which is a type's constant.
template <typename Bytes>
constexpr size_t BodySize(const Bytes &) {
  return std::tuple_size_v<Bytes>;
}

TEST(DecoderCheckTest, TheRepliesAreTheSizeTheTableGives) {
  struct stat attr = {};
  struct statvfs stats = {};
  absl::btree_map<std::string, size_t> encoded = {
      {"GETATTR", BodySize(EncodeAttr(attr, absl::ZeroDuration()))},
      {"SETATTR", BodySize(EncodeAttr(attr, absl::ZeroDuration()))},
      {"STATFS", BodySize(EncodeStatfs(stats))},
      {"LSEEK", BodySize(EncodeLseek(0))},
      {"COPY_FILE_RANGE", BodySize(EncodeCopied(CopyWidth::kNarrow, 0))},
      {"COPY_FILE_RANGE_64", BodySize(EncodeCopied(CopyWidth::kWide, 0))},
      {"IOCTL", EncodeIoctl(0, "").size()},
      {"GETXATTR", BodySize(EncodeXattrSize(0))},
      {"LISTXATTR", BodySize(EncodeXattrSize(0))},
      {"LOOKUP", BodySize(EncodeEntry({}))},
      {"MKNOD", BodySize(EncodeEntry({}))},
      {"MKDIR", BodySize(EncodeEntry({}))},
      {"SYMLINK", BodySize(EncodeEntry({}))},
      {"LINK", BodySize(EncodeEntry({}))},
      {"CREATE", BodySize(EncodeCreate({}, {}))},
      {"TMPFILE", BodySize(EncodeCreate({}, {}))},
      {"OPEN", BodySize(EncodeOpen({}))},
      {"OPENDIR", BodySize(EncodeOpen({}))},
      {"WRITE", BodySize(EncodeWritten(0))},
      {"INIT", BodySize(EncodeInit(InitGrants(InitOffer{}), InitLimits{}))},
  };
  Table table = LoadTable();
  absl::btree_map<std::string, uint32_t> served = ServedOps(table);
  size_t compared = 0;
  for (const auto &[name, opcode] : served) {
    auto op = table.ops.find(name);
    if (op == table.ops.end()) {
      continue;
    }
    for (const DerivedRow &row : op->second.rows) {
      if (row.out_bytes == 0) {
        continue;
      }
      auto encoder = encoded.find(name);
      ASSERT_NE(encoder, encoded.end())
          << name << " has a reply of " << row.out_bytes << " bytes on "
          << row.kernel << " and no encoder is named here";
      EXPECT_EQ(encoder->second, row.out_bytes) << name << " on " << row.kernel;
      ++compared;
    }
  }
  std::cout << compared << " reply sizes compared\n";
  EXPECT_GT(compared, 0u);
}

}  // namespace
}  // namespace dcfs
