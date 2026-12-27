// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The stubs of docs/rules/google: a rule file for each section of the pinned
// Google style guides, which are law (docs/rules/style/google-is-law.md).
//
// A stub has no text of a guide: it is a title and a link. The table
// docs/rules/google/audience.tsv, written by hand, has a row for each section:
//
//   <guide>#<anchor> TAB <audience>[,<audience>...] TAB <strength>
//       [TAB <check>[,<check>...]]
//
// The checks are those that enforce the whole section, as `mechanized` of a
// rule file names them; a check that covers one clause does not count. A
// section with no row has a stub with no audience, which the repo_shape check
// `stub_audience` reports.

#ifndef DCFS_TOOLS_GOOGLE_STUBS_H_
#define DCFS_TOOLS_GOOGLE_STUBS_H_

#include <string>
#include <string_view>
#include <vector>

#include "tools/rules_gen.h"

namespace dcfs {

inline constexpr std::string_view kStubDirectory = "docs/rules/google";
inline constexpr std::string_view kStubTable = "docs/rules/google/audience.tsv";

struct GoogleStubs {
  FileTexts stubs;
  std::vector<std::string> problems;  // each as `PATH: what is wrong`
};

// The stubs of the sections of `guides`, the texts of kPinnedGuides by their
// file names. `table` is the text of the table.
GoogleStubs MakeGoogleStubs(const FileTexts &guides, std::string_view table);

// Each of `stubs` that is not so in `files`, the tree of ReadRuleTree, and each
// stub there that is for no section.
std::vector<StalePage> StaleGoogleStubs(const FileTexts &stubs,
                                        const FileTexts &files);

}  // namespace dcfs

#endif  // DCFS_TOOLS_GOOGLE_STUBS_H_
