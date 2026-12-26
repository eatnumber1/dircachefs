// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/sqlite_proof/snapshot_text.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "re2/re2.h"
#include "tools/sqlite_proof/module_text.h"

namespace dcfs {
namespace {

constexpr size_t kWord = 8;
// Fewer zeros than this are written out.
constexpr size_t kLongZeros = 32;

// The kinds of a row of @proof_table (native_half.cc, ModuleRow).
constexpr int kConstant = 0;
constexpr int kVariable = 1;
constexpr int kFunction = 2;

// --- The module's globals ---------------------------------------------

// The definition of a global: `before`, `type`, its first value, `after`.
struct Global {
  std::string_view line;
  std::string_view name;
  bool variable = false;
  std::string_view before;
  std::string_view type;
  std::string_view after;
};

// The end of the type that starts `text`: `[6 x i8]`, `%"a::b"`, `ptr`.
absl::StatusOr<size_t> EndOfType(std::string_view text) {
  if (text.starts_with("%\"")) return text.find('"', 2) + 1;
  if (!text.starts_with('[') && !text.starts_with('{') &&
      !text.starts_with('<')) {
    return std::min(text.find(' '), text.size());
  }
  ASSIGN_OR_RETURN(size_t close, ClosingBracket(text, 0));
  return close + 1;
}

// What `line` defines; nullopt if that is no global with a value here, or one
// of each thread, whose address no table can hold.
absl::StatusOr<std::optional<Global>> ParseGlobal(std::string_view line) {
  static const absl::NoDestructor<RE2> kGlobal(
      R"re(^((@"[^"]*"|@[\w.$\-]+) = (?:[^"]* )?(global|constant) ))re");
  Global global;
  std::string_view kind;
  if (!line.starts_with('@') ||
      !RE2::PartialMatch(line, *kGlobal, &global.before, &global.name, &kind) ||
      absl::StrContains(global.before, " external ") ||
      absl::StrContains(global.before, " thread_local ") ||
      global.name.starts_with("@llvm.")) {
    return std::nullopt;
  }
  global.line = line;
  global.variable = kind == "global";
  std::string_view rest = line.substr(global.before.size());
  ASSIGN_OR_RETURN(size_t type, EndOfType(rest));
  global.type = rest.substr(0, type);
  // A section or a comdat before the alignment is nothing to crux.
  global.after = rest.substr(std::min(rest.rfind(", align "), rest.size()));
  return global;
}

// --- The heap's functions ---------------------------------------------

// Every mention of the C library's allocator, a call or an address kept for
// one, is of heap.cc's; heap.cc's own is of `own`, which may be the library's.
absl::Status UseOurHeap(std::vector<std::string> &function,
                        std::string_view own) {
  static const absl::NoDestructor<RE2> kAllocator(
      R"re(@(malloc|free|realloc|calloc)\b([^\w.$]))re");
  bool ours = FunctionName(function[0]).starts_with("@proof_heap_");
  std::string to = absl::StrCat("@", ours ? own : "proof_heap_", R"(\1\2)");
  for (std::string &line : function) {
    if (absl::StrContains(line, "alloc") || absl::StrContains(line, "@free")) {
      RE2::GlobalReplace(&line, *kAllocator, to);
    }
  }
  return absl::OkStatus();
}

// --- The table of the native half --------------------------------------

class Table {
 public:
  void Add(std::string_view name, std::string_view size, int kind) {
    std::string text = absl::StrCat("@proof.name", rows_);
    absl::StrAppend(&names_, text, " = private constant [", name.size() + 1,
                    " x i8] c\"", absl::StrReplaceAll(name, {{"\"", "\\22"}}),
                    "\\00\"\n");
    absl::StrAppend(&values_, rows_ == 0 ? "" : ",\n", kRow, " { ptr ", name,
                    ", i64 ", size, ", ptr ", text, ", i64 ", kind, " }");
    ++rows_;
  }
  std::string Text() const {
    return absl::StrCat(names_, "@proof_table = constant [", rows_, " x ", kRow,
                        "] [", values_, "]\n@proof_table_size = constant i64 ",
                        rows_, "\n");
  }

 private:
  static constexpr std::string_view kRow = "{ ptr, i64, ptr, i64 }";
  size_t rows_ = 0;
  std::string names_;
  std::string values_;
};

// --- The dumps ----------------------------------------------------------

// One object of the dumps: a global's new type and value.
struct Object {
  bool on_heap = false;
  std::string name;
  std::string type_and_value;
};

// Builds a packed struct, field by field.
class PackedValue {
 public:
  void Zeros(size_t bytes) {
    FlushUndefined();
    zeros_ += bytes;
  }
  void Undefined(size_t bytes) {
    FlushZeros();
    undefined_ += bytes;
  }
  void Add(std::string_view type, std::string_view value) {
    Flush();
    Append(type, value);
  }
  std::string TypeAndValue() {
    Flush();
    return absl::StrCat("<{ ", types_, " }> <{ ", values_, " }>");
  }

 private:
  void Append(std::string_view type, std::string_view value) {
    std::string_view comma = types_.empty() ? "" : ", ";
    absl::StrAppend(&types_, comma, type);
    absl::StrAppend(&values_, comma, type, " ", value);
  }
  void AppendBytes(size_t bytes, std::string_view value) {
    Append(absl::StrCat("[", bytes, " x i8]"), value);
  }
  void FlushZeros() {
    if (zeros_ >= kLongZeros) {
      AppendBytes(zeros_, "zeroinitializer");
      zeros_ = 0;
    }
    for (; zeros_ >= kWord; zeros_ -= kWord) Append("i64", "0");
    for (; zeros_ != 0; --zeros_) Append("i8", "0");
  }
  void FlushUndefined() {
    if (undefined_ != 0) AppendBytes(undefined_, "undef");
    undefined_ = 0;
  }
  // One of the two at most is not empty.
  void Flush() {
    FlushZeros();
    FlushUndefined();
  }

  size_t zeros_ = 0;
  size_t undefined_ = 0;
  std::string types_;
  std::string values_;
};

// Reads the dumps side by side, a line of each at a time (native_half.cc says
// what a line is).
class Dumps {
 public:
  static absl::StatusOr<Dumps> Open(std::span<const std::string> texts) {
    Dumps dumps;
    for (std::string_view text : texts) {
      dumps.lines_.push_back(
          absl::StrSplit(absl::StripSuffix(text, "\n"), '\n'));
      if (dumps.lines_.back().size() != dumps.lines_.front().size()) {
        return InvalidArgumentErrorBuilder() << "dumps of different lengths";
      }
    }
    if (texts.empty()) return InvalidArgumentErrorBuilder() << "no dump";
    return dumps;
  }

  bool Done() const { return at_ == lines_[0].size(); }

  absl::StatusOr<Object> Next() {
    static const absl::NoDestructor<RE2> kHeader(R"(([GH]) (\S+) (\d+))");
    std::string_view kind;
    std::string_view name;
    size_t size = 0;
    if (!Agree() ||
        !RE2::FullMatch(lines_[0][at_], *kHeader, &kind, &name, &size)) {
      return InvalidArgumentErrorBuilder()
             << "the dumps have other objects at line " << at_ << ": "
             << lines_[0][at_];
    }
    ++at_;
    PackedValue value;
    for (size_t left = size; left != 0; left -= std::min(left, kWord)) {
      if (Done()) return InvalidArgumentErrorBuilder() << "a short dump";
      RETURN_IF_ERROR(AddWord(std::min(left, kWord), value));
      ++at_;
    }
    return Object{.on_heap = kind == "H",
                  .name = std::string(name),
                  .type_and_value = value.TypeAndValue()};
  }

 private:
  Dumps() = default;

  bool Agree() const {
    return absl::c_all_of(lines_, [&](const auto &lines) {
      return lines[at_] == lines_[0][at_];
    });
  }

  // What a run says of a word: its bytes, and where they are the address of
  // something, what of.
  struct Word {
    uint64_t value = 0;
    std::string_view name;  // or empty
    std::string_view offset;
  };
  static absl::StatusOr<Word> ParseWord(std::string_view line) {
    static const absl::NoDestructor<RE2> kWordLine(
        R"((?:r|p (\S+) (\d+)) ([0-9a-f]+))");
    Word word;
    std::string_view value;
    if (!RE2::FullMatch(line, *kWordLine, &word.name, &word.offset, &value) ||
        !absl::SimpleHexAtoi(value, &word.value)) {
      return InvalidArgumentErrorBuilder() << "no word of a dump: " << line;
    }
    return word;
  }

  // `bytes` of the object: an address, a number, or, of each byte in which the
  // runs differ, that it is undefined.
  absl::Status AddWord(size_t bytes, PackedValue &value) const {
    ASSIGN_OR_RETURN(Word word, ParseWord(lines_[0][at_]));
    uint64_t differs = 0;
    for (const std::vector<std::string_view> &lines : lines_) {
      ASSIGN_OR_RETURN(Word other, ParseWord(lines[at_]));
      differs |= word.value ^ other.value;
      if (word.name != other.name || word.offset != other.offset) {
        word.name = {};
      }
    }
    if (!word.name.empty()) {
      value.Add("ptr", absl::StrCat("getelementptr (i8, ptr ", word.name,
                                    ", i64 ", word.offset, ")"));
      return absl::OkStatus();
    }
    if (bytes == kWord && differs == 0 && word.value != 0) {
      value.Add("i64", absl::StrCat(static_cast<int64_t>(word.value)));
      return absl::OkStatus();
    }
    constexpr uint64_t kByte = 0xff;
    constexpr size_t kBits = 8;
    for (size_t i = 0; i < bytes; ++i) {
      uint64_t byte = word.value >> (kBits * i) & kByte;
      if ((differs >> (kBits * i) & kByte) != 0) {
        value.Undefined(1);
      } else if (byte == 0) {
        value.Zeros(1);
      } else {
        value.Add("i8", absl::StrCat(static_cast<int8_t>(byte)));
      }
    }
    return absl::OkStatus();
  }

  std::vector<std::vector<std::string_view>> lines_;
  size_t at_ = 0;
};

using Globals = absl::btree_map<std::string_view, Global>;

// Each global that `module` gives a value, by its name.
absl::StatusOr<Globals> GlobalsOf(std::string_view module) {
  Globals globals;
  for (std::string_view line : absl::StrSplit(module, '\n')) {
    ASSIGN_OR_RETURN(std::optional<Global> global, ParseGlobal(line));
    if (global.has_value()) globals.emplace(global->name, *global);
  }
  return globals;
}

absl::Status CheckSameGlobals(const Globals &of_module,
                              const Globals &of_setup) {
  for (const auto &[name, global] : of_setup) {
    auto same = of_module.find(name);
    if (same != of_module.end() && same->second.line != global.line) {
      return InvalidArgumentErrorBuilder()
             << "not the same in the setup's module: " << name;
    }
  }
  return absl::OkStatus();
}

// The values the dumps give: of globals by name, and the text of the heap's.
struct Memory {
  absl::btree_map<std::string, std::string> globals;
  std::string heap;
};

absl::StatusOr<Memory> ReadMemory(std::span<const std::string> dumps) {
  Memory memory;
  ASSIGN_OR_RETURN(Dumps reader, Dumps::Open(dumps));
  while (!reader.Done()) {
    ASSIGN_OR_RETURN(Object object, reader.Next());
    if (object.on_heap) {
      absl::StrAppend(&memory.heap, object.name, " = global ",
                      object.type_and_value, ", align 16\n");
    } else {
      memory.globals.emplace(object.name, object.type_and_value);
    }
  }
  return memory;
}

// `line`; if it defines one of `globals` for which `memory` has a value, with
// that, which is then taken out of `memory`.
std::string Started(std::string_view line, const Globals &globals,
                    Memory &memory) {
  std::string_view name = line.substr(0, line.find(" = "));
  auto value = memory.globals.find(name);
  auto global = globals.find(name);
  if (value == memory.globals.end() || global == globals.end()) {
    return std::string(line);
  }
  std::string_view after = global->second.after;
  std::string started = absl::StrCat(global->second.before, value->second,
                                     after.empty() ? ", align 16" : after);
  memory.globals.erase(value);
  return started;
}

// The calls of OLD made ones of NEW, for one OLD=NEW. The linker ends the name
// of a local function that it has twice with a number.
class Replacement {
 public:
  explicit Replacement(std::pair<std::string_view, std::string_view> names)
      : old_(names.first),
        call_(absl::StrCat("@", RE2::QuoteMeta(old_), R"((?:\.\d+)?\()")),
        ours_(absl::StrCat("@", names.second, "(")) {}

  void Apply(std::string &line) {
    if (line.starts_with("define ") || !absl::StrContains(line, old_)) return;
    calls_ += RE2::GlobalReplace(&line, call_, ours_);
  }
  // A name that has changed would leave the real one there, unseen.
  absl::Status Used() const {
    if (calls_ != 0) return absl::OkStatus();
    return InvalidArgumentErrorBuilder() << "no call of " << old_;
  }

 private:
  std::string old_;
  RE2 call_;
  std::string ours_;
  int calls_ = 0;
};

}  // namespace

absl::StatusOr<std::string> NativeHalf(std::string_view module) {
  Table table;
  for (std::string_view line : absl::StrSplit(module, '\n')) {
    ASSIGN_OR_RETURN(std::optional<Global> global, ParseGlobal(line));
    if (global.has_value()) {
      table.Add(global->name,
                absl::StrCat("ptrtoint (ptr getelementptr (", global->type,
                             ", ptr null, i32 1) to i64)"),
                global->variable ? kVariable : kConstant);
    } else if (line.starts_with("define ") && FunctionName(line) != "@main") {
      table.Add(FunctionName(line), "1", kFunction);
    }
  }
  ASSIGN_OR_RETURN(
      std::string out,
      RewriteFunctions(module, [](std::vector<std::string> &function) {
        if (FunctionName(function[0]) == "@main") {
          function[0] =
              absl::StrReplaceAll(function[0], {{"@main(", "@proof_main("}});
        }
        return UseOurHeap(function, "proof_native_");
      }));
  return absl::StrCat(out,
                      "declare ptr @proof_native_malloc(i64)\n"
                      "declare void @proof_native_free(ptr)\n",
                      table.Text());
}

absl::StatusOr<std::string> ProofHalf(
    std::string_view module, std::string_view setup,
    std::span<const std::string> dumps,
    std::span<const std::string_view> replacements) {
  ASSIGN_OR_RETURN(Globals globals, GlobalsOf(module));
  ASSIGN_OR_RETURN(Globals of_setup, GlobalsOf(setup));
  RETURN_IF_ERROR(CheckSameGlobals(globals, of_setup));
  ASSIGN_OR_RETURN(Memory memory, ReadMemory(dumps));
  std::vector<std::unique_ptr<Replacement>> replaced;
  for (std::string_view replacement : replacements) {
    replaced.push_back(
        std::make_unique<Replacement>(absl::StrSplit(replacement, '=')));
  }
  std::string started;
  for (std::string_view line :
       absl::StrSplit(absl::StripSuffix(module, "\n"), '\n')) {
    std::string ours = Started(line, globals, memory);
    for (std::unique_ptr<Replacement> &one : replaced) one->Apply(ours);
    absl::StrAppend(&started, ours, "\n");
  }
  for (std::unique_ptr<Replacement> &one : replaced) {
    RETURN_IF_ERROR(one->Used());
  }
  // A global of the native half that this module lacks would be a value lost.
  if (!memory.globals.empty()) {
    return InvalidArgumentErrorBuilder()
           << "the proof's module has no " << memory.globals.begin()->first;
  }
  ASSIGN_OR_RETURN(std::string out,
                   RewriteFunctions(started, [](std::vector<std::string> &f) {
                     return UseOurHeap(f, "");
                   }));
  return absl::StrCat(out, memory.heap);
}

}  // namespace dcfs
