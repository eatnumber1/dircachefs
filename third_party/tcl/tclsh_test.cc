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
#include "bedrock/testonly/case_name.h"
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

struct Script {
  std::string_view name;
  std::string_view script;
  std::string_view output;
};

class TclshScriptTest : public TclshTest,
                        public testing::WithParamInterface<Script> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(TclshScriptTest, PrintsWhatItShould) {
  EXPECT_THAT(Tcl(GetParam().script),
              IsOkAndHolds(FieldsAre(0, GetParam().output)));
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, TclshScriptTest,
    testing::Values(
        Script{"Arithmetic", "puts [expr {1 + 2}]", "3\n"},
        Script{"IsThePinnedVersion", "puts [info patchlevel]", "8.6.18\n"},
        Script{"HasThreads", "puts $tcl_platform(threaded)", "1\n"},
        Script{"HasTheBundledZlib", "puts [zlib crc32 hello]", "907060870\n"},

        // parray comes from the tclIndex of the library: it is no command until
        // auto_load defines it.
        Script{"FindsItsScriptLibrary", "puts [auto_load parray]", "1\n"},

        // From here on, what SQLite's generator scripts (tool/mksqlite3h.tcl
        // and the others) do with Tcl, one test each, so that a crash names the
        // operation.
        Script{"RunsAProgramAndReadsItsOutput", "puts [exec /bin/echo hi]",
               "hi\n"},
        Script{"RunsAProgramWithItsOutputToAFile",
               "exec /bin/echo hi > out; set c [open out rb]; "
               "puts [string trim [read $c]]; close $c; "
               "file delete -force out",
               "hi\n"},
        Script{"ClockAndRandom",
               "puts [expr {[clock millisec] > 0}]; "
               "puts [expr {int(rand()*100000000000) >= 0}]",
               "1\n1\n"},
        Script{"NormalizesAPathAndEntersIt",
               "set d [file normalize /tmp/../tmp]; cd $d; puts [pwd]",
               "/tmp\n"},
        Script{"FormatsAVersion",
               R"(puts [eval format "%d%03d%03d" [split 3.53.4 .]])",
               "3053004\n"}),
    bedrock::CaseName());

TEST_F(TclshTest, HasNoDynamicLoader) {
  ASSERT_OK_AND_ASSIGN(std::string program,
                       ScriptReadFile(ScriptPathFromEnv("TCLSH")));
  EXPECT_THAT(HasInterpreter(program), IsOkAndHolds(false));
}

}  // namespace
}  // namespace dcfs
