// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The catalogue that helpers_catalogue (catalogue.bzl) makes and links.
#ifndef DCFS_TOOLS_HELPERS_CATALOGUE_H_
#define DCFS_TOOLS_HELPERS_CATALOGUE_H_

#include <span>
#include <string_view>

namespace dcfs {

// The helpers, each a line for ParseHelper (helper.h), ordered by header and
// line.
std::span<const std::string_view> CatalogueLines();

}  // namespace dcfs

#endif  // DCFS_TOOLS_HELPERS_CATALOGUE_H_
