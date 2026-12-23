// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/fuse_extract/analysis_fixture.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "tools/fuse_extract/analysis.h"

namespace dcfs {

std::string Derived(std::string_view site, std::string_view via,
                    std::string_view op, std::string_view in,
                    std::string_view out, std::string_view guard,
                    std::string_view flags, std::string_view compat) {
  return absl::StrCat("k fs/fuse/fixture.c:", site, " derived | via=", via,
                      " | op=", op, " | in=", in, " | out=", out, " | ", flags,
                      " | compat=", compat, " | guard=", guard);
}

std::string WhollyRefused(std::string_view site, std::string_view via,
                          std::string_view op, std::string_view in,
                          std::string_view out, std::string_view guard,
                          std::string_view flags) {
  std::string shape = Derived(site, via, op, in, out, guard, flags);
  std::string_view head = "derived | ";
  return absl::StrCat(
      "k fs/fuse/fixture.c:", site, " not derived: site not wholly derived | ",
      std::string_view(shape).substr(shape.find(head) + head.size()));
}

std::string Refused(std::string_view site, std::string_view why,
                    std::string_view op) {
  return absl::StrCat("k fs/fuse/fixture.c:", site, " not derived: ", why,
                      op.empty() ? "" : absl::StrCat(" | op=", op));
}

SliceOptions KernelStages() {
  return {.stages = {"fuse_adjust_compat"},
          .synchronous = {"__fuse_simple_request"}};
}

std::vector<std::string> RowsOfFiles(std::vector<SourceFile> files) {
  for (SourceFile &file : files) {
    file.code = absl::StrCat(kPrelude, file.code);
  }
  return RowsOfSources(files, KernelStages()).value();
}

std::vector<std::string> RowsOf(std::string_view code) {
  return RowsOfFiles(
      {{.name = "fs/fuse/fixture.c", .code = std::string(code)}});
}

}  // namespace dcfs
