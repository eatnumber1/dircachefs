// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The Tcl built from the pinned source ($TCLSH, third_party/tcl/README.md)
// runs. What SQLite's test fixture needs of it: 8.5 or later, threads, the
// bundled zlib and its script library, which the static binary finds through
// TCL_LIBRARY.
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/strip.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/elf_interpreter.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::FieldsAre;

class TclshTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(directory_, ScriptNewDirectory("tcl"));
  }

  // Runs `script` in a directory of its own.
  absl::StatusOr<ScriptOutcome> Tcl(std::string_view script) const {
    std::string path = absl::StrCat(directory_, "/script.tcl");
    EXPECT_THAT(ScriptWriteFile(path, script), IsOk());
    std::vector<std::pair<std::string, std::string>> environment = {
        {"TCL_LIBRARY", std::string(absl::StripSuffix(
                            ScriptPathFromEnv("TCL_INIT"), "/init.tcl"))}};
    return RunScript(ScriptPathFromEnv("TCLSH"), {},
                     {.stdin_file = path,
                      .directory = directory_,
                      .environment = environment});
  }

  std::string directory_;
};

TEST_F(TclshTest, Arithmetic) {
  EXPECT_THAT(Tcl("puts [expr {1 + 2}]"), IsOkAndHolds(FieldsAre(0, "3\n")));
}

TEST_F(TclshTest, IsThePinnedVersion) {
  EXPECT_THAT(Tcl("puts [info patchlevel]"),
              IsOkAndHolds(FieldsAre(0, "8.6.18\n")));
}

TEST_F(TclshTest, HasThreads) {
  EXPECT_THAT(Tcl("puts $tcl_platform(threaded)"),
              IsOkAndHolds(FieldsAre(0, "1\n")));
}

TEST_F(TclshTest, HasTheBundledZlib) {
  EXPECT_THAT(Tcl("puts [zlib crc32 hello]"),
              IsOkAndHolds(FieldsAre(0, "907060870\n")));
}

TEST_F(TclshTest, FindsItsScriptLibrary) {
  // parray comes from the tclIndex of the library: it is no command until
  // auto_load defines it.
  EXPECT_THAT(Tcl("puts [auto_load parray]"),
              IsOkAndHolds(FieldsAre(0, "1\n")));
}

// What SQLite's generator scripts (tool/mksqlite3h.tcl and the others) do with
// Tcl, one test each, so that a crash names the operation.

TEST_F(TclshTest, RunsAProgramAndReadsItsOutput) {
  EXPECT_THAT(Tcl("puts [exec /bin/echo hi]"),
              IsOkAndHolds(FieldsAre(0, "hi\n")));
}

TEST_F(TclshTest, RunsAProgramWithItsOutputToAFile) {
  EXPECT_THAT(Tcl("exec /bin/echo hi > out; set c [open out rb]; "
                  "puts [string trim [read $c]]; close $c; "
                  "file delete -force out"),
              IsOkAndHolds(FieldsAre(0, "hi\n")));
}

TEST_F(TclshTest, ClockAndRandom) {
  EXPECT_THAT(Tcl("puts [expr {[clock millisec] > 0}]; "
                  "puts [expr {int(rand()*100000000000) >= 0}]"),
              IsOkAndHolds(FieldsAre(0, "1\n1\n")));
}

TEST_F(TclshTest, NormalizesAPathAndEntersIt) {
  EXPECT_THAT(Tcl("set d [file normalize /tmp/../tmp]; cd $d; puts [pwd]"),
              IsOkAndHolds(FieldsAre(0, "/tmp\n")));
}

TEST_F(TclshTest, FormatsAVersion) {
  EXPECT_THAT(Tcl(R"(puts [eval format "%d%03d%03d" [split 3.53.4 .]])"),
              IsOkAndHolds(FieldsAre(0, "3053004\n")));
}

TEST_F(TclshTest, HasNoDynamicLoader) {
  ASSERT_OK_AND_ASSIGN(std::string program,
                       ScriptReadFile(ScriptPathFromEnv("TCLSH")));
  EXPECT_THAT(HasInterpreter(program), IsOkAndHolds(false));
}

}  // namespace
}  // namespace dcfs
