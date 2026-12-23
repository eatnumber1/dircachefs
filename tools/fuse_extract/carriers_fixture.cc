// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/fuse_extract/carriers_fixture.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/substitute.h"
#include "tools/fuse_extract/analysis_fixture.h"

namespace dcfs {

std::vector<std::string> CarrierRows(std::string_view code) {
  return RowsOf(absl::StrCat(kCarriers, code));
}

std::vector<std::string> EscapedFrom(std::string_view function,
                                     std::string_view object,
                                     std::string_view why) {
  return {Refused(function,
                  absl::StrCat("the object `", object, "` escapes: ", why)),
          Refused(absl::StrCat(function, "#1"),
                  absl::StrCat("opcode: the object escapes: ", why))};
}

std::string PagedFlags(bool in, bool out, bool argvar, bool zeroing) {
  return absl::StrCat("flags=in_pages:", in ? 1 : 0, ",out_pages:", out ? 1 : 0,
                      ",out_argvar:", argvar ? 1 : 0,
                      ",is_ext:0,ext_idx:0,noreply:0,page_zeroing:",
                      zeroing ? 1 : 0, ",page_replace:0");
}

std::string ContainerOf(std::string_view pointer, std::string_view type,
                        std::string_view member) {
  return absl::Substitute(
      "({ _Static_assert(__builtin_types_compatible_p(typeof(*($0)), "
      "typeof((($1 *)0)->$2)), \"mismatch\"); "
      "($1 *)((void *)($0) - __builtin_offsetof($1, $2)); })",
      pointer, type, member);
}

std::string HeldRequest(std::string_view function, std::string_view between) {
  return absl::StrCat("long ", function, R"((struct fuse_mount *fm) {
  struct fuse_io_args ia = {};
  ia.ap.args.opcode = FUSE_LOOKUP;
  )",
                      between, R"(
  return fuse_simple_request(fm, &ia.ap.args);
}
)");
}

}  // namespace dcfs
