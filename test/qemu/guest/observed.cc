// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/observed.h"

#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {

std::string ShapeKey(std::string_view) { return ""; }
absl::StatusOr<ShapeTable> ParseShapeTable(std::string_view) {
  return absl::UnimplementedError("not yet");
}
std::string MissingReleases(const ShapeTable &) { return "?"; }
absl::StatusOr<ShapeTable> ExtractBlocks(std::string_view) {
  return absl::UnimplementedError("not yet");
}
std::string RenderBlock(std::string_view, const ShapeSet &) { return ""; }
std::string RenderTable(std::string_view, const ShapeTable &) { return ""; }
std::string CompareToTable(std::string_view, const ShapeSet &,
                           const ShapeTable &) {
  return "?";
}
std::string KernelDifferences(const ShapeTable &) { return ""; }

}  // namespace dcfs
