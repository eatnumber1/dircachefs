// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A function that runs in cov_fixture.cc and that the report leaves out, since
// its file is in a testonly/ directory.
#ifndef TEST_QEMU_TESTDATA_TESTONLY_COV_LEFT_OUT_H_
#define TEST_QEMU_TESTDATA_TESTONLY_COV_LEFT_OUT_H_

inline int LeftOut(int x) { return x * 2; }

#endif  // TEST_QEMU_TESTDATA_TESTONLY_COV_LEFT_OUT_H_
