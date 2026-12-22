// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// dcfs's FUSE request decoders and reply encoders (dcfs/fuse_wire.{h,cc}),
// set against the table the Linux kernel's own source gives
// (tools/fuse_extract/table.txt). The decoders stay hand-written; this test
// is the check that they say what the table says, for every op the table
// has a derived row for (or a refused site whose only refusal is its reply's).

// WHAT "CHECKED" MEANS. table.txt says that while some rows name no op (the
// `rows naming no opcode: C` of its `incomplete opcodes` rows, above 0 on
// every kernel) no op's rows may be called complete. So an op checked here
// agrees with every DERIVED shape of it, on all three pinned kernels, not
// with every shape the kernel can send: a shape the extractor did not derive
// is not compared. An op is checked fully, and need not be listed, when on
// every pinned kernel that has it in its enum the table has a derived row for
// it and no refusal or hand-built request names it. An op checked only
// against some of its rows (FORGET, COPY_FILE_RANGE, GETXATTR, LISTXATTR) is
// also listed in decoder_unchecked.txt as `partly`; an op with no row is only
// listed. Every expectation below must have been compared with an accepted
// message, and the file's reasons must match the rows, or the test fails.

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
// wrong value.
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

// COUNTED PAYLOADS (WRITE, IOCTL, SETXATTR, BATCH_FORGET) have no derived
// row: the table's `eq[var]` item names no struct field, so no count
// boundary can be compared with it. Those ops are listed. The reference
// refuses such an item, so a derived row that gains one fails this test
// rather than pass unchecked.

// KERNELS AND GUARDS. The rows of every pinned kernel are compared, with one
// shape for each op: two shapes of one op, on one kernel or two, fail the
// test (a size-0 item, `fuse_zero_header`, is nothing on the wire and is
// dropped). A row's `compat=adjusted` stage rewrites a request only below the
// minors the kernel's `compat minor < ...` row lists; dcfs replies
// kFuseProtocolMinor in INIT (dcfs/fuse_wire.h), which must be at or above
// all of them. Every derived row of an op checked here has `guard=opaque`
// (a shape the kernel may send); a row with another guard fails the test:
// resolving one is built with the first row that needs it.

// NOTHING SKIPPED. A row with a flag that changes how arguments are copied
// (is_ext, out_argvar, in_pages, out_pages, page_*), a reply of a string, a
// line of table.txt of no kind its grammar has, and an op whose parsed derived
// rows are not as many as its op row counts, each fail the test.

// REPLIES. For an op whose derived row gives a reply size, the encoder dcfs
// replies with has exactly that size (a compile-time constant of its return
// type, compared with the row here). An op whose reply is no body (`out=-`)
// is answered with a header alone by dcfs/fuse_request.cc, which this test
// does not read.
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
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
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
#include "dcfs/fuse_wire.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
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

// A shape the table gives an op: a derived row, or the `in=` of a refused
// site whose only refusal is its reply's size.
struct DerivedRow {
  std::string kernel;
  Shape in;
  size_t out_bytes = 0;  // of all the reply's items; 0 for `-`
  bool derived = true;   // false: from refusals.txt
};

struct Op {
  uint32_t value = 0;
  absl::btree_map<std::string, Counts> kernels;  // the kernels that have it
  std::vector<DerivedRow> rows;
};

struct Table {
  absl::btree_map<std::string, Op> ops;  // by name, without `FUSE_`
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

bool HasString(const Shape &shape) {
  return std::ranges::any_of(shape.items, [](const RowItem &item) {
    return item.kind == RowItemKind::kString;
  });
}

// The flags of a row that change how its arguments are copied, which this
// test does not model: each must be 0 (`noreply` and `ext_idx` do not change
// what is on the wire).
void ExpectPlainFlags(std::string_view flags, std::string_view line) {
  for (std::string_view flag : absl::StrSplit(flags, ',')) {
    std::vector<std::string_view> parts = absl::StrSplit(flag, ':');
    bool modelled = parts[0] == "noreply" || parts[0] == "ext_idx";
    EXPECT_TRUE(modelled || (parts.size() == 2 && parts[1] == "0"))
        << "a row with a flag this test does not model (" << flag
        << "): " << line;
  }
}

// The size of the items of a reply (`out=`), or a failure for a string.
size_t OutBytes(std::string_view out, std::string_view line) {
  absl::StatusOr<Shape> shape = ParseRowShape(out);
  EXPECT_THAT(shape, absl_testing::IsOk()) << line;
  size_t bytes = StructBytes(shape.value_or(Shape{}));
  EXPECT_FALSE(HasString(shape.value_or(Shape{})))
      << "a string reply: " << line;
  return bytes;
}

// The row of a derived row's or a refused site's text (`in=`, `out=`,
// `flags=`, `guard=` and `op=` fields), with the op's name.
std::pair<std::string, DerivedRow> ShapeRow(
    const std::vector<std::string_view> &fields, std::string_view kernel,
    bool derived, std::string_view line) {
  absl::StatusOr<Shape> in = ParseRowShape(FieldOf(fields, "in="));
  EXPECT_THAT(in, absl_testing::IsOk()) << line;
  EXPECT_EQ(FieldOf(fields, "guard="), "opaque") << line;
  ExpectPlainFlags(FieldOf(fields, "flags="), line);
  return {NameOfOp(FieldOf(fields, "op=")),
          {.kernel = std::string(kernel),
           .in = in.value_or(Shape{}),
           .out_bytes = OutBytes(FieldOf(fields, "out="), line),
           .derived = derived}};
}

// The kinds of line table.txt has besides its comments (its header's
// grammar), by what each says.
enum class LineKind { kOp, kDerived, kCompat, kOther, kUnknown };

LineKind KindOfLine(std::string_view line,
                    const std::vector<std::string_view> &fields,
                    const std::vector<std::string_view> &words) {
  if (words.size() >= kOpRowWords && words[1] == "op") {
    return LineKind::kOp;
  }
  if (fields[0].ends_with(" derived")) {
    return LineKind::kDerived;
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
      derived.push_back(ShapeRow(fields, words[0], /*derived=*/true, line));
    }
  }
  for (auto &[name, row] : derived) {
    table.ops[name].rows.push_back(std::move(row));
  }
  return table;
}

// What refusals.txt says of one refused site: the reasons it is not derived,
// and the lines of its `site not wholly derived` rows (all of them, so that
// two that disagree show).
struct RefusedSite {
  std::vector<std::string> reasons;
  std::vector<std::string_view> shape_lines;
};

// Adds to `table` the `in=` shape of each refused site whose only refusals
// are of its reply (`out_args[...]`: the size of the reply is not constant,
// the request is): that shape is as sound as a derived row's for the request.
// A line that is no refusal fails.
void AddReplyOnlyRefusals(std::string_view text, Table &table) {
  constexpr std::string_view kWhole = "site not wholly derived";
  constexpr std::string_view kNotDerived = " not derived: ";
  absl::btree_map<std::string, RefusedSite> sites;
  for (std::string_view line : absl::StrSplit(text, '\n', absl::SkipEmpty())) {
    if (line.starts_with('#')) {
      continue;
    }
    std::vector<std::string_view> fields = absl::StrSplit(line, " | ");
    std::vector<std::string_view> words =
        absl::StrSplit(fields[0], ' ', absl::SkipEmpty());
    size_t at = fields[0].find(kNotDerived);
    EXPECT_NE(at, std::string_view::npos) << "not a refusal: " << line;
    if (at == std::string_view::npos || words.size() < 2) {
      continue;
    }
    std::string_view reason = fields[0].substr(at + kNotDerived.size());
    RefusedSite &site = sites[absl::StrCat(words[0], " ", words[1])];
    if (reason == kWhole) {
      site.shape_lines.push_back(line);
    } else {
      site.reasons.emplace_back(reason);
    }
  }
  for (auto &[key, site] : sites) {
    bool reply_only = !site.reasons.empty() &&
                      std::ranges::all_of(site.reasons, [](const auto &reason) {
                        return reason.starts_with("out_args[");
                      });
    if (!reply_only) {
      continue;
    }
    for (std::string_view line : site.shape_lines) {
      std::vector<std::string_view> fields = absl::StrSplit(line, " | ");
      std::vector<std::string_view> words =
          absl::StrSplit(fields[0], ' ', absl::SkipEmpty());
      auto [name, row] = ShapeRow(fields, words[0], /*derived=*/false, line);
      table.ops[name].rows.push_back(std::move(row));
    }
  }
}

// The table and the shapes of the reply-only refusals.
Table LoadTable() {
  Table table = ReadTable(Read("TABLE"));
  AddReplyOnlyRefusals(Read("REFUSALS"), table);
  return table;
}

// The derived rows this test parsed of each op on each kernel are as many as
// the op rows count, so no row of the table went unread.
void ExpectEveryDerivedRowRead(const Table &table) {
  for (const auto &[name, op] : table.ops) {
    absl::btree_map<std::string, int> parsed;
    for (const DerivedRow &row : op.rows) {
      parsed[row.kernel] += row.derived ? 1 : 0;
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
  std::memcpy(storage.data(), &header, sizeof(header));
  std::ranges::copy(args, storage.begin() + sizeof(header));
  return DecodeDeviceMessage(storage, SessionState::kInitialized);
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

template <typename T>
T Load(std::string_view args, const Part &part) {
  T value = {};
  std::memcpy(&value, args.data() + part.offset, sizeof(value));
  return value;
}

bool ViewIs(std::string_view view, std::string_view args, const Part &part) {
  return view.data() == args.data() + part.offset && view.size() == part.size;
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
    m.Expect(r->length == std::min(in.len, kClampOfANarrowCopy), "length");
    m.Expect(r->flags == in.flags, "flags");
    m.Expect(r->width == CopyWidth::kNarrow, "width");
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

std::string CheckGetxattr(const RequestBody &body, std::string_view args,
                          const Layout &layout) {
  Mismatches m;
  if (const auto *r = As<GetxattrRequest>(body, m)) {
    m.Expect(r->size == Load<fuse_getxattr_in>(args, layout[0]).size, "size");
    m.Expect(ViewIs(r->name, args, layout[1]), "name");
  }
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

// A (LIST|GET)XATTR's size: 0 is the query of the size the value needs, then
// one byte, a page-sized buffer's worth more, and the largest.
std::vector<uint64_t> XattrSizeValues() {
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
  std::vector<ValueCase> values;
  std::optional<size_t> flag_word;
};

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
          {"COPY_FILE_RANGE",
           {.uapi_struct_size = sizeof(fuse_copy_file_range_in),
            .check = CheckCopyFileRange,
            .values = {Field(offsetof(fuse_copy_file_range_in, off_in),
                             sizeof(fuse_copy_file_range_in::off_in),
                             OffsetValues()),
                       Field(offsetof(fuse_copy_file_range_in, off_out),
                             sizeof(fuse_copy_file_range_in::off_out),
                             OffsetValues()),
                       Field(offsetof(fuse_copy_file_range_in, len),
                             sizeof(fuse_copy_file_range_in::len),
                             CopyLengthValues())}}},
          {"GETXATTR",
           {.uapi_struct_size = sizeof(fuse_getxattr_in),
            .check = CheckGetxattr,
            .values = {Field(offsetof(fuse_getxattr_in, size),
                             sizeof(fuse_getxattr_in::size),
                             XattrSizeValues())}}},
          {"LISTXATTR",
           {.uapi_struct_size = sizeof(fuse_getxattr_in),
            .check = CheckListxattr,
            .values = {Field(offsetof(fuse_getxattr_in, size),
                             sizeof(fuse_getxattr_in::size),
                             XattrSizeValues())}}},
          {"STATFS", {.uapi_struct_size = 0, .check = CheckStatfs}},
          {"DESTROY", {.uapi_struct_size = 0, .check = CheckDestroy}},
          {"UNLINK", {.uapi_struct_size = 0, .check = CheckUnlink}},
          {"RMDIR", {.uapi_struct_size = 0, .check = CheckRmdir}},
          {"REMOVEXATTR", {.uapi_struct_size = 0, .check = CheckRemovexattr}},
      });
  return *kExpectations;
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

// Whether the shape's structs all come before its strings, the order the
// messages are made in.
bool StructsThenStrings(const Shape &shape) {
  bool string_seen = false;
  for (const RowItem &item : shape.items) {
    if (item.kind == RowItemKind::kString) {
      string_seen = true;
    } else if (string_seen) {
      return false;
    }
  }
  return true;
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

// The struct bytes of a message, distinct, with `field` set to `value`.
std::string WithValue(size_t fixed, const ValueCase &field, uint64_t value) {
  std::string bytes = Distinct(kStarts[0], fixed);
  if (field.width == sizeof(uint32_t)) {
    auto narrow = static_cast<uint32_t>(value);
    std::memcpy(bytes.data() + field.offset, &narrow, sizeof(narrow));
  } else {
    std::memcpy(bytes.data() + field.offset, &value, sizeof(value));
  }
  return bytes;
}

// The messages that set one field to each of its values, and those whose
// struct bytes are all alike (every bit clear, or set, or only the sign).
// Each is followed by `tail`: the name that makes a message of a shape with a
// string valid.
void AddValueMessages(size_t fixed, const std::vector<ValueCase> &cases,
                      std::string_view tail,
                      std::vector<std::string> &messages) {
  for (const ValueCase &field : cases) {
    for (uint64_t value : field.values) {
      messages.push_back(absl::StrCat(WithValue(fixed, field, value), tail));
    }
  }
  for (uint8_t byte : kUniformBytes) {
    messages.push_back(
        absl::StrCat(std::string(fixed, static_cast<char>(byte)), tail));
  }
}

// The arguments of every message of the set the header describes, for
// `shape` and the fields of it whose values matter.
std::vector<std::string> Messages(const Shape &shape,
                                  const std::vector<ValueCase> &cases = {}) {
  EXPECT_TRUE(StructsThenStrings(shape)) << "a struct after a string";
  std::vector<std::string> messages;
  for (uint8_t start : kStarts) {
    if (HasString(shape)) {
      AddStringMessages(start, StructBytes(shape), messages);
    } else {
      AddStructMessages(start, StructBytes(shape), messages);
    }
  }
  if (StructBytes(shape) > 0) {
    AddValueMessages(StructBytes(shape), cases,
                     HasString(shape) ? kNameTail : std::string_view(),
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

// The one shape the derived rows of `name` give on all the kernels.
Shape ShapeOf(const std::string &name, const Op &op) {
  Shape shape;
  for (const DerivedRow &row : op.rows) {
    EXPECT_EQ(row.in, op.rows.front().in)
        << name << ": the rows give two shapes (" << row.kernel
        << " differs): this test compares one";
    shape = op.rows.front().in;
  }
  return shape;
}

// How the decoder and the reference differ on `args`, if they do; and whether
// both accepted it.
struct Verdict {
  std::string difference;
  bool accepted = false;
};

Verdict Compare(uint32_t opcode, const Shape &shape, Check check,
                std::string_view args) {
  std::vector<char> storage;
  absl::StatusOr<DecodedRequest> decoded = Decode(opcode, args, storage);
  std::optional<Layout> layout = PlaceInRow(shape, args);
  if (decoded.ok() != layout.has_value()) {
    return {.difference = decoded.ok()
                              ? "the decoder accepts, the table refuses"
                              : "the decoder refuses, the table accepts"};
  }
  if (decoded.ok()) {
    std::string_view in_storage(storage.data() + sizeof(fuse_in_header),
                                args.size());
    return {.difference =
                check(decoded->body, in_storage, layout.value_or(Layout{})),
            .accepted = true};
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
  for (const std::string &args : Messages(shape, expectation.values)) {
    Verdict verdict = Compare(opcode, shape, expectation.check, args);
    ++outcome.cases;
    outcome.accepted += verdict.accepted ? 1 : 0;
    if (verdict.accepted && expectation.flag_word.has_value()) {
      uint32_t word = 0;
      std::memcpy(&word, args.data() + *expectation.flag_word, sizeof(word));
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
      // A refused site's reply is the refusal: it is not compared.
      if (!row.derived || row.out_bytes == 0) {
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
