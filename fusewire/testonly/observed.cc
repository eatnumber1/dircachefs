// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "fusewire/testonly/observed.h"

#include <linux/fuse.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/span_of.h"

namespace dcfs {
namespace {

// What an opcode's body is, from the opcode's struct in <linux/fuse.h> and
// what fs/fuse puts after it.
enum class Body {
  kFixed,    // a struct (or nothing), its length whatever the kernel sent
  kStrings,  // `fixed` bytes of struct, then `strings` NUL-terminated names
  kCounted,  // `fixed` bytes of struct, then the bytes its field counts
  kUnclassified,  // no structure known here
};

class Opcode {
 public:
  constexpr Opcode(uint32_t number, std::string_view name, Body body,
                   size_t fixed = 0, size_t strings = 0)
      : number_(number),
        name_(name),
        body_(body),
        fixed_(fixed),
        strings_(strings) {}

  constexpr uint32_t number() const { return number_; }
  constexpr std::string_view name() const { return name_; }
  constexpr Body body() const { return body_; }
  constexpr size_t fixed() const { return fixed_; }
  constexpr size_t strings() const { return strings_; }

 private:
  uint32_t number_;
  std::string_view name_;
  Body body_;
  size_t fixed_;
  size_t strings_;
};

constexpr Opcode Fixed(uint32_t number, std::string_view name) {
  return {number, name, Body::kFixed};
}
constexpr Opcode Unknown(uint32_t number, std::string_view name) {
  return {number, name, Body::kUnclassified};
}
constexpr Opcode Strings(uint32_t number, std::string_view name, size_t fixed,
                         size_t strings) {
  return {number, name, Body::kStrings, fixed, strings};
}
constexpr Opcode Counted(uint32_t number, std::string_view name, size_t fixed) {
  return {number, name, Body::kCounted, fixed};
}

// Every opcode of the header's enum. The sizes are those of the structs of
// the header this is built with (Linux v7.3).
constexpr Opcode kOpcodes[] = {
    Strings(FUSE_LOOKUP, "LOOKUP", 0, 1),
    Fixed(FUSE_FORGET, "FORGET"),
    Fixed(FUSE_GETATTR, "GETATTR"),
    Fixed(FUSE_SETATTR, "SETATTR"),
    Fixed(FUSE_READLINK, "READLINK"),
    Strings(FUSE_SYMLINK, "SYMLINK", 0, 2),
    Strings(FUSE_MKNOD, "MKNOD", sizeof(fuse_mknod_in), 1),
    Strings(FUSE_MKDIR, "MKDIR", sizeof(fuse_mkdir_in), 1),
    Strings(FUSE_UNLINK, "UNLINK", 0, 1),
    Strings(FUSE_RMDIR, "RMDIR", 0, 1),
    Strings(FUSE_RENAME, "RENAME", sizeof(fuse_rename_in), 2),
    Strings(FUSE_LINK, "LINK", sizeof(fuse_link_in), 1),
    Fixed(FUSE_OPEN, "OPEN"),
    Fixed(FUSE_READ, "READ"),
    Counted(FUSE_WRITE, "WRITE", sizeof(fuse_write_in)),
    Fixed(FUSE_STATFS, "STATFS"),
    Fixed(FUSE_RELEASE, "RELEASE"),
    Fixed(FUSE_FSYNC, "FSYNC"),
    Counted(FUSE_SETXATTR, "SETXATTR", 0),
    Strings(FUSE_GETXATTR, "GETXATTR", sizeof(fuse_getxattr_in), 1),
    Fixed(FUSE_LISTXATTR, "LISTXATTR"),
    Strings(FUSE_REMOVEXATTR, "REMOVEXATTR", 0, 1),
    Fixed(FUSE_FLUSH, "FLUSH"),
    Fixed(FUSE_INIT, "INIT"),
    Fixed(FUSE_OPENDIR, "OPENDIR"),
    Fixed(FUSE_READDIR, "READDIR"),
    Fixed(FUSE_RELEASEDIR, "RELEASEDIR"),
    Fixed(FUSE_FSYNCDIR, "FSYNCDIR"),
    Unknown(FUSE_GETLK, "GETLK"),
    Unknown(FUSE_SETLK, "SETLK"),
    Unknown(FUSE_SETLKW, "SETLKW"),
    Fixed(FUSE_ACCESS, "ACCESS"),
    Strings(FUSE_CREATE, "CREATE", sizeof(fuse_create_in), 1),
    Fixed(FUSE_INTERRUPT, "INTERRUPT"),
    Unknown(FUSE_BMAP, "BMAP"),
    Fixed(FUSE_DESTROY, "DESTROY"),
    Counted(FUSE_IOCTL, "IOCTL", sizeof(fuse_ioctl_in)),
    Unknown(FUSE_POLL, "POLL"),
    Unknown(FUSE_NOTIFY_REPLY, "NOTIFY_REPLY"),
    Counted(FUSE_BATCH_FORGET, "BATCH_FORGET", sizeof(fuse_batch_forget_in)),
    Fixed(FUSE_FALLOCATE, "FALLOCATE"),
    Fixed(FUSE_READDIRPLUS, "READDIRPLUS"),
    Strings(FUSE_RENAME2, "RENAME2", sizeof(fuse_rename2_in), 2),
    Fixed(FUSE_LSEEK, "LSEEK"),
    Fixed(FUSE_COPY_FILE_RANGE, "COPY_FILE_RANGE"),
    Unknown(FUSE_SETUPMAPPING, "SETUPMAPPING"),
    Unknown(FUSE_REMOVEMAPPING, "REMOVEMAPPING"),
    Unknown(FUSE_SYNCFS, "SYNCFS"),
    Strings(FUSE_TMPFILE, "TMPFILE", sizeof(fuse_create_in), 1),
    Unknown(FUSE_STATX, "STATX"),
    Fixed(FUSE_COPY_FILE_RANGE_64, "COPY_FILE_RANGE_64"),
};

const Opcode *Find(uint32_t number) {
  for (const Opcode &opcode : kOpcodes) {
    if (opcode.number() == number) return &opcode;
  }
  return nullptr;
}

// The u32 at `offset` of `bytes`, which has it.
uint32_t U32At(std::string_view bytes, size_t offset) {
  return Load<uint32_t>(std::span<const char>(bytes).subspan(offset));
}

size_t CountNuls(std::string_view bytes) {
  return static_cast<size_t>(absl::c_count(bytes, '\0'));
}

std::string Unclassified(std::string_view name, size_t body_size) {
  return absl::StrCat(name, " len=", body_size, " unclassified");
}

// WRITE, IOCTL and BATCH_FORGET: `fixed` bytes of struct, then exactly
// `counted` bytes, which a field of the struct says.
std::string CountedKey(const Opcode &opcode, std::string_view body,
                       size_t counted, std::string_view relation) {
  if (body.size() < opcode.fixed() || body.size() - opcode.fixed() != counted) {
    return Unclassified(opcode.name(), body.size());
  }
  return absl::StrCat(opcode.name(), " fixed=", opcode.fixed(),
                      " rest == ", relation);
}

// SETXATTR: the struct is the compatible eight bytes until the server is
// granted FUSE_SETXATTR_EXT, the whole sixteen after; then a name, then as
// many bytes as fuse_setxattr_in.size says.
std::string SetxattrKey(const Opcode &opcode, std::string_view body) {
  for (size_t fixed :
       {size_t{FUSE_COMPAT_SETXATTR_IN_SIZE}, sizeof(fuse_setxattr_in)}) {
    if (body.size() < fixed) continue;
    size_t nul = body.find('\0', fixed);
    if (nul == std::string_view::npos) continue;
    if (body.size() - (nul + 1) !=
        U32At(body, offsetof(fuse_setxattr_in, size))) {
      continue;
    }
    return absl::StrCat(opcode.name(), " fixed=", fixed,
                        " cstr=1 rest == fuse_setxattr_in.size");
  }
  return Unclassified(opcode.name(), body.size());
}

std::string CountedBodyKey(const Opcode &opcode, std::string_view body) {
  constexpr std::string_view kWrite = "fuse_write_in.size";
  constexpr std::string_view kIoctl = "fuse_ioctl_in.in_size";
  if (body.size() < opcode.fixed()) {
    return Unclassified(opcode.name(), body.size());
  }
  switch (opcode.number()) {
    case FUSE_WRITE:
      return CountedKey(opcode, body,
                        U32At(body, offsetof(fuse_write_in, size)), kWrite);
    case FUSE_IOCTL:
      return CountedKey(opcode, body,
                        U32At(body, offsetof(fuse_ioctl_in, in_size)), kIoctl);
    case FUSE_BATCH_FORGET:
      return CountedKey(
          opcode, body,
          size_t{U32At(body, offsetof(fuse_batch_forget_in, count))} *
              sizeof(fuse_forget_one),
          absl::StrCat("fuse_batch_forget_in.count*", sizeof(fuse_forget_one)));
    default:
      return SetxattrKey(opcode, body);
  }
}

// `fixed` bytes of struct, then `strings` NUL-terminated strings and nothing
// else: each NUL ends one.
std::string StringsKey(const Opcode &opcode, std::string_view body) {
  if (body.size() < opcode.fixed()) {
    return Unclassified(opcode.name(), body.size());
  }
  std::string_view strings = body.substr(opcode.fixed());
  if (strings.empty() || strings.back() != '\0' ||
      CountNuls(strings) != opcode.strings()) {
    return Unclassified(opcode.name(), body.size());
  }
  return absl::StrCat(opcode.name(), " fixed=", opcode.fixed(),
                      " cstr=", opcode.strings());
}

}  // namespace

std::string ShapeKey(std::string_view message) {
  if (message.size() < sizeof(fuse_in_header)) return "unclassified";
  fuse_in_header header = Load<fuse_in_header>(std::span<const char>(message));
  const Opcode *opcode = Find(header.opcode);
  std::string name = opcode != nullptr ? std::string(opcode->name())
                                       : absl::StrCat("OPCODE-", header.opcode);
  if (header.len != message.size()) {
    return absl::StrCat(name, " header.len!=read unclassified");
  }
  std::string_view body = message.substr(sizeof(header));
  if (opcode == nullptr) return Unclassified(name, body.size());
  switch (opcode->body()) {
    case Body::kFixed:
      return absl::StrCat(name, " len=", body.size());
    case Body::kStrings:
      return StringsKey(*opcode, body);
    case Body::kCounted:
      return CountedBodyKey(*opcode, body);
    case Body::kUnclassified:
      break;
  }
  return Unclassified(name, body.size());
}

namespace {

constexpr std::string_view kKernelLine = "kernel ";

// Where the parse of a table is: the block it is in, and the last key of it.
class TableParser {
 public:
  absl::Status Line(std::string_view line) {
    if (line.empty() || line.front() == '#') return absl::OkStatus();
    if (absl::StartsWith(line, kKernelLine)) {
      return Kernel(std::string(line.substr(kKernelLine.size())));
    }
    return Key(std::string(line));
  }

  ShapeTable Take() { return std::move(table_); }

 private:
  absl::Status Kernel(std::string next) {
    if (in_block_ && next == release_) {
      return absl::InvalidArgumentError(
          absl::StrCat("kernel ", next, " twice"));
    }
    if (in_block_ && next < release_) {
      return absl::InvalidArgumentError(
          absl::StrCat("kernel ", next, " is not in sorted order"));
    }
    release_ = std::move(next);
    table_.try_emplace(release_);
    in_block_ = true;
    previous_key_.clear();
    return absl::OkStatus();
  }

  absl::Status Key(std::string key) {
    if (!in_block_) {
      return absl::InvalidArgumentError(
          absl::StrCat("a key before the first kernel line: ", key));
    }
    if (!previous_key_.empty() && key == previous_key_) {
      return absl::InvalidArgumentError(
          absl::StrCat("the key `", key, "` of kernel ", release_, " twice"));
    }
    if (key < previous_key_) {
      return absl::InvalidArgumentError(
          absl::StrCat("the key `", key, "` of kernel ", release_,
                       " is not in sorted order"));
    }
    table_[release_].insert(key);
    previous_key_ = std::move(key);
    return absl::OkStatus();
  }

  ShapeTable table_;
  bool in_block_ = false;
  std::string release_;
  std::string previous_key_;
};

}  // namespace

absl::StatusOr<ShapeTable> ParseShapeTable(std::string_view text) {
  TableParser parser;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    absl::Status status = parser.Line(line);
    if (!status.ok()) return status;
  }
  return parser.Take();
}

std::string MissingReleases(const ShapeTable &table) {
  std::vector<std::string_view> missing;
  for (std::string_view release : kPinnedReleases) {
    if (!table.contains(release)) missing.push_back(release);
  }
  return absl::StrJoin(missing, " ");
}

std::string UnpinnedReleases(const ShapeTable &table) {
  std::vector<std::string> unpinned;
  for (const auto &[release, keys] : table) {
    if (!absl::c_linear_search(kPinnedReleases, release)) {
      unpinned.push_back(release);
    }
  }
  return absl::StrJoin(unpinned, " ");
}

std::string_view Verdict(bool a_test_failed, int tests_run, int tests_total,
                         std::string_view init_problem) {
  if (a_test_failed || !init_problem.empty()) return kVerdictFailed;
  if (tests_run != tests_total) return kVerdictPartial;
  return kVerdictPassed;
}

namespace {

// The table's own `#` lines, up to its first line that is not one.
std::string HeaderOf(std::string_view table) {
  std::string header;
  for (std::string_view line : absl::StrSplit(table, '\n')) {
    if (line.empty() || line.front() != '#') break;
    absl::StrAppend(&header, line, "\n");
  }
  return header;
}

}  // namespace

absl::StatusOr<std::string> RegeneratedTable(
    const std::vector<std::string> &logs, std::string_view old_table) {
  ShapeTable table;
  for (const std::string &log : logs) {
    absl::StatusOr<ShapeTable> blocks = ExtractBlocks(log);
    if (!blocks.ok()) return blocks.status();
    for (auto &[release, keys] : *blocks) {
      auto [at, inserted] = table.try_emplace(release, keys);
      if (!inserted && at->second != keys) {
        return absl::InvalidArgumentError(
            absl::StrCat("two logs have different blocks of kernel ", release));
      }
    }
  }
  std::string unpinned = UnpinnedReleases(table);
  if (!unpinned.empty()) {
    return absl::FailedPreconditionError(absl::StrCat(
        "the logs have a block for a kernel that is not pinned: ", unpinned,
        " (kPinnedReleases in fusewire/testonly/observed.h)"));
  }
  std::string missing = MissingReleases(table);
  if (!missing.empty()) {
    return absl::NotFoundError(
        absl::StrCat("the logs have no block for the pinned kernels: ", missing,
                     "; a kernel was bumped, so kPinnedReleases in "
                     "fusewire/testonly/observed.h comes first"));
  }
  return RenderTable(HeaderOf(old_table), table);
}

std::string InitReplyProblem(uint32_t minor, uint64_t granted_flags) {
  constexpr uint64_t kExtensions =
      uint64_t{FUSE_SETXATTR_EXT} | FUSE_SECURITY_CTX | FUSE_CREATE_SUPP_GROUP;
  constexpr std::string_view kInvalid = "the shape keys are not valid: ";
  if (minor == kNoInitReply) {
    return absl::StrCat(kInvalid, "no INIT reply of the server was recorded");
  }
  if (minor < kFirstFullStructsMinor) {
    return absl::StrCat(kInvalid, "the server replied protocol minor ", minor,
                        ", below ", kFirstFullStructsMinor,
                        ", so the kernel sends the compatible structs");
  }
  if ((granted_flags & kExtensions) != 0) {
    return absl::StrCat(kInvalid,
                        "the server granted a request extension (flags 0x",
                        absl::Hex(granted_flags & kExtensions), ")");
  }
  return "";
}

namespace {

// The blocks of a log, one line at a time.
class BlockReader {
 public:
  absl::Status Line(std::string_view line) {
    line = absl::StripAsciiWhitespace(line);
    // A console prefixes its lines with a time in brackets.
    if (!line.empty() && line.front() == '[') {
      size_t close = line.find("] ");
      if (close != std::string_view::npos) line = line.substr(close + 2);
    }
    if (absl::StartsWith(line, kBlockBegin)) {
      return Begin(line.substr(kBlockBegin.size()));
    }
    if (absl::StartsWith(line, kBlockEnd)) return End();
    if (open_ && !line.empty()) keys_.insert(std::string(line));
    return absl::OkStatus();
  }

  absl::StatusOr<ShapeTable> Finish() {
    if (open_) return NoEnd();
    if (table_.empty()) {
      return absl::NotFoundError("no block of observed shapes in the log");
    }
    return std::move(table_);
  }

 private:
  absl::Status NoEnd() const {
    return absl::InvalidArgumentError(
        absl::StrCat("the block of kernel ", release_, " has no END line"));
  }

  absl::Status Begin(std::string_view rest) {
    if (open_) return NoEnd();
    std::vector<std::string_view> words =
        absl::StrSplit(rest, ' ', absl::SkipWhitespace());
    if (words.size() != 2) {
      return absl::InvalidArgumentError(
          absl::StrCat("a BEGIN line wants a release and a verdict: ", rest));
    }
    release_ = std::string(words[0]);
    if (words[1] != kVerdictPassed) {
      return absl::FailedPreconditionError(absl::StrCat(
          "the run of kernel ", release_, " ", words[1],
          ": its block may be smaller than what the kernel sends"));
    }
    open_ = true;
    keys_.clear();
    return absl::OkStatus();
  }

  absl::Status End() {
    if (!open_) return absl::OkStatus();
    open_ = false;
    auto [at, inserted] = table_.try_emplace(release_, keys_);
    if (!inserted && at->second != keys_) {
      return absl::InvalidArgumentError(
          absl::StrCat("two blocks of kernel ", release_,
                       " differ: the log is of runs of "
                       "different trees"));
    }
    return absl::OkStatus();
  }

  ShapeTable table_;
  ShapeSet keys_;
  std::string release_;
  bool open_ = false;
};

}  // namespace

absl::StatusOr<ShapeTable> ExtractBlocks(std::string_view log) {
  BlockReader reader;
  for (std::string_view line : absl::StrSplit(log, '\n')) {
    absl::Status status = reader.Line(line);
    if (!status.ok()) return status;
  }
  return reader.Finish();
}

std::string RenderBlock(std::string_view release, const ShapeSet &keys) {
  std::string text = absl::StrCat(kKernelLine, release, "\n");
  for (const std::string &key : keys) absl::StrAppend(&text, key, "\n");
  return text;
}

std::string RenderTable(std::string_view header, const ShapeTable &table) {
  std::string text(header);
  for (const auto &[release, keys] : table) {
    absl::StrAppend(&text, RenderBlock(release, keys));
  }
  return text;
}

std::string CompareToTable(std::string_view release, const ShapeSet &observed,
                           const ShapeTable &table) {
  std::string fix = absl::StrCat("fix: regenerate with: ", kRegenerateCommand);
  auto block = table.find(release);
  if (block == table.end()) {
    return absl::StrCat("kernel ", release,
                        " has no block in observed_shapes.txt; ", fix);
  }
  std::string diff;
  for (const std::string &key : block->second) {
    if (!observed.contains(key)) {
      absl::StrAppend(&diff, "- ", key, "  (in the table, not sent)\n");
    }
  }
  for (const std::string &key : observed) {
    if (!block->second.contains(key)) {
      absl::StrAppend(&diff, "+ ", key, "  (sent, not in the table)\n");
    }
  }
  if (diff.empty()) return "";
  return absl::StrCat("kernel ", release,
                      " sent other shapes than observed_shapes.txt says:\n",
                      diff, fix, "\n");
}

std::string KernelDifferences(const ShapeTable &table) {
  absl::btree_map<std::string, std::vector<std::string>> senders;
  for (const auto &[release, keys] : table) {
    for (const std::string &key : keys) senders[key].push_back(release);
  }
  std::string text;
  for (const auto &[key, releases] : senders) {
    if (releases.size() < table.size()) {
      absl::StrAppend(&text, key, ": ", absl::StrJoin(releases, " "), "\n");
    }
  }
  return text;
}

}  // namespace dcfs
