// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Which licence a source file states at its top, as far as it matters to
// docs/rules/licenses/lgpl-header-layouts.md.
#ifndef DCFS_TOOLS_LICENCE_USE_NOTICE_H_
#define DCFS_TOOLS_LICENCE_USE_NOTICE_H_

#include <string_view>

namespace dcfs {

enum class Notice {
  // No licence of the GPL's family; or a choice of another one; or the
  // kernel's, with the note that a program's use of its headers is no
  // derived work.
  kOther,
  // The GNU C Library's own, which is linked dynamically (section 6b of LGPL
  // 2.1), not used for its layouts alone.
  kGlibc,
  kLgpl,
  // The GPL or the AGPL.
  kGpl,
};

// The notice in the comments of `text` before its first line of code, an
// include guard and `#pragma once` aside. An SPDX line decides; without one,
// the words do.
Notice NoticeAtTop(std::string_view text);

}  // namespace dcfs

#endif  // DCFS_TOOLS_LICENCE_USE_NOTICE_H_
