// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The notices are those of headers that a build of dcfs meets.
#include "tools/licence_use/notice.h"

#include "gtest/gtest.h"

namespace dcfs {
namespace {

TEST(NoticeTest, AnSpdxLineDecides) {
  EXPECT_EQ(NoticeAtTop("/* SPDX-License-Identifier: LGPL-2.1 */\nint x;"),
            Notice::kLgpl);
  EXPECT_EQ(NoticeAtTop("// SPDX-License-Identifier: LGPL-2.1-or-later\n"),
            Notice::kLgpl);
  EXPECT_EQ(NoticeAtTop("// SPDX-License-Identifier: GPL-2.0\n"), Notice::kGpl);
  EXPECT_EQ(NoticeAtTop("// SPDX-License-Identifier: AGPL-3.0-only\n"),
            Notice::kGpl);
  EXPECT_EQ(NoticeAtTop("// SPDX-License-Identifier: Apache-2.0\n"
                        "// This is no LGPL code.\n"),
            Notice::kOther);
}

TEST(NoticeTest, AnSpdxChoiceIsTheFreestAndTwoTogetherTheStrictest) {
  EXPECT_EQ(NoticeAtTop("/* SPDX-License-Identifier: ((GPL-2.0 WITH "
                        "Linux-syscall-note) OR BSD-2-Clause) */"),
            Notice::kOther);
  EXPECT_EQ(NoticeAtTop("// SPDX-License-Identifier: GPL-2.0 OR LGPL-2.1\n"),
            Notice::kLgpl);
  EXPECT_EQ(NoticeAtTop("// SPDX-License-Identifier: MIT AND LGPL-2.1\n"),
            Notice::kLgpl);
}

TEST(NoticeTest, TheKernelsNoteFreesItsHeaders) {
  EXPECT_EQ(NoticeAtTop("/* SPDX-License-Identifier: GPL-2.0+ WITH "
                        "Linux-syscall-note */"),
            Notice::kOther);
}

TEST(NoticeTest, TheWordsAreReadOverTheEndsOfLines) {
  EXPECT_EQ(NoticeAtTop("/*\n * it under the terms of the GNU Lesser General\n"
                        " * Public License as published\n */\n"),
            Notice::kLgpl);
  EXPECT_EQ(NoticeAtTop("// under the GNU Library General Public License\n"),
            Notice::kLgpl);
  EXPECT_EQ(NoticeAtTop("/* the terms of the GNU General Public\n"
                        "   License */"),
            Notice::kGpl);
}

TEST(NoticeTest, GlibcIsNamed) {
  EXPECT_EQ(NoticeAtTop("/* Copyright (C) 1991-2025 Free Software Foundation.\n"
                        "   This file is part of the GNU C Library.\n"
                        "   GNU Lesser General Public License */"),
            Notice::kGlibc);
  // <bits/getopt_posix.h> says only this.
  EXPECT_EQ(NoticeAtTop("/* The GNU C Library is free software; you can\n"
                        "   redistribute it under the terms of the GNU Lesser\n"
                        "   General Public License.  */"),
            Notice::kGlibc);
}

TEST(NoticeTest, ANoticeBelowTheGuardIsAtTheTopAndOneBelowCodeIsNot) {
  EXPECT_EQ(NoticeAtTop("#ifndef A_H\n#define A_H /* once */\n\n"
                        "#pragma once\n/* LGPL */\n"),
            Notice::kLgpl);
  EXPECT_EQ(NoticeAtTop("// a header\n\n// under the LGPL\nint x;\n"),
            Notice::kLgpl);
  EXPECT_EQ(NoticeAtTop("int x;\n// LGPL\n"), Notice::kOther);
  EXPECT_EQ(NoticeAtTop("#define A 1\n// LGPL\n"), Notice::kOther);
  EXPECT_EQ(NoticeAtTop("#include <a.h>\n// LGPL\n"), Notice::kOther);
  EXPECT_EQ(NoticeAtTop("#\n// LGPL\n"), Notice::kOther);
  EXPECT_EQ(NoticeAtTop(""), Notice::kOther);
}

TEST(NoticeTest, AFileThatEndsInsideAPieceIsReadToItsEnd) {
  EXPECT_EQ(NoticeAtTop("// LGPL"), Notice::kLgpl);
  EXPECT_EQ(NoticeAtTop("/* LGPL"), Notice::kLgpl);
  EXPECT_EQ(NoticeAtTop("/* LGPL */\n#define"), Notice::kLgpl);
}

}  // namespace
}  // namespace dcfs
