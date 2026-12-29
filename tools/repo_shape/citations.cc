// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/citations.h"

#include <string>
#include <string_view>

#include "absl/base/no_destructor.h"
#include "absl/container/btree_set.h"
#include "absl/strings/str_cat.h"
#include "re2/re2.h"

namespace dcfs {
namespace {

// The directories of the kernel's tree. QEMU also has block/, net/, crypto/ and
// include/net/.
constexpr std::string_view kSubtree =
    "(?:fs|mm|kernel|include/linux|include/uapi|net|ipc|security|block|arch"
    "|drivers|io_uring|init|crypto|virt|include/trace|include/net"
    "|include/asm-generic)";

// Where a developer keeps the kernel's source.
constexpr std::string_view kHostRoot =
    R"((?:(?:~|\$HOME|/home/[a-z0-9_-]+)/(?:[\w.-]+/)*linux|/usr/src/linux))"
    R"((?:-[0-9][\w.]*)?)";

// A path of any tree, with a line.
constexpr std::string_view kPathAndLine = R"([\w./-]+\.[a-z]+:\d+)";

// A pattern whose first group is a file of the kernel, with `after` behind it.
// A path that goes on from a longer one is none.
std::string KernelPathThen(std::string_view after) {
  return absl::StrCat(
      R"((?:^|[^\w/.-])()", kSubtree, R"(/[A-Za-z0-9_./+-]*[A-Za-z0-9_]\.[ch])",
      R"(|Documentation/[A-Za-z0-9_./+-]*[A-Za-z0-9_]\.rst)\b)", after);
}

// Whether `after`, the text behind a citation of a line of `path`, says that it
// is QEMU's. A version is of the citation before it.
bool IsOfQemu(std::string_view path, std::string_view after) {
  static const absl::NoDestructor<RE2> kShared(
      "^(?:block|net|crypto|include/net)/");
  static const absl::NoDestructor<RE2> kUpToNext(
      absl::StrCat("^(.*?)(?:", kPathAndLine, "|", KernelPathThen(""), ")"));
  static const absl::NoDestructor<RE2> kVersion(
      R"((QEMU\W{0,3})?\bv\d+\.\d+(\.\d+)?)");
  std::string_view own = after;
  RE2::PartialMatch(after, *kUpToNext, &own);
  std::string_view qemu;
  std::string_view patch;
  return RE2::PartialMatch(path, *kShared) &&
         RE2::PartialMatch(own, *kVersion, &qemu, &patch) && !qemu.empty() &&
         !patch.empty();
}

}  // namespace

bool HasBadKernelCitation(std::string_view line, std::string_view next,
                          KernelLines lines) {
  static const absl::NoDestructor<RE2> kInHostTree(
      absl::StrCat(kHostRoot, "/(?:", kSubtree, "|Documentation)/"));
  static const absl::NoDestructor<RE2> kHostTree(
      absl::StrCat(kHostRoot, R"((?:[^\w.-]|$))"));
  static const absl::NoDestructor<RE2> kPath(KernelPathThen(""));
  static const absl::NoDestructor<RE2> kLine(R"(^:\d+)");
  if (RE2::PartialMatch(line, *kInHostTree)) return true;
  bool names_host_tree = RE2::PartialMatch(line, *kHostTree);
  std::string_view rest = line;
  std::string_view path;
  while (RE2::FindAndConsume(&rest, *kPath, &path)) {
    if (names_host_tree) return true;
    if (lines == KernelLines::kRefused && RE2::PartialMatch(rest, *kLine) &&
        !IsOfQemu(path, absl::StrCat(rest, " ", next))) {
      return true;
    }
  }
  return false;
}

absl::btree_set<std::string> KernelFactsCited(std::string_view text) {
  static const absl::NoDestructor<RE2> kFact(
      KernelPathThen(R"((?:\s*:\s*([A-Za-z_]\w*))?)"));
  absl::btree_set<std::string> facts;
  std::string_view path;
  std::string_view function;
  while (RE2::FindAndConsume(&text, *kFact, &path, &function)) {
    facts.insert(absl::StrCat(path, function.empty() ? "" : ":", function));
  }
  return facts;
}

}  // namespace dcfs
