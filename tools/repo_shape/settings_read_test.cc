// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/settings_read.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::UnorderedElementsAre;

// What `text` reads, as "LINE SETTING".
std::vector<std::string> ReadsOf(std::string_view path, std::string_view text,
                                 bool hands_on_environment = false) {
  std::vector<std::string> reads;
  for (const SettingRead &read : SettingsReadBy(
           {.path = std::string(path), .text = text}, hands_on_environment)) {
    reads.push_back(absl::StrCat(read.line, " ", read.setting));
  }
  return reads;
}

TEST(SettingsReadBy, FindsAnAbslFlag) {
  EXPECT_THAT(
      ReadsOf("dcfs/a.cc", "ABSL_FLAG(double, knob, 5, \"A knob.\");\n"),
      ElementsAre("1 flag knob"));
  EXPECT_THAT(ReadsOf("x/a.cc",
                      "ABSL_FLAG(std::vector<std::string>, knob, {},\n"
                      "          \"A knob.\");\n"),
              ElementsAre("1 flag knob"));
}

// Abseil's own flags are globals that its parser sets.
TEST(SettingsReadBy, FindsAFlagsGlobal) {
  EXPECT_THAT(ReadsOf("x/a.cc", "namespace x {\nbool FLAGS_help = false;\n}\n"),
              ElementsAre("2 flag help"));
  for (std::string_view line :
       {"static bool FLAGS_knob = false;\n", "const bool FLAGS_knob{false};\n",
        "std::optional<int> FLAGS_knob;\n",
        "ABSL_CONST_INIT bool FLAGS_knob = false;\n"}) {
    EXPECT_THAT(ReadsOf("x/a.cc", line), ElementsAre("1 flag knob")) << line;
  }
}

TEST(SettingsReadBy, PassesOverAStatementThatUsesAFlagsGlobal) {
  EXPECT_THAT(ReadsOf("x/a.cc",
                      "  return FLAGS_x;\n  std::cerr << FLAGS_w;\n"
                      "  ok = a < FLAGS_v;\n  delete FLAGS_y;\n"
                      "  throw FLAGS_z;\n"),
              IsEmpty());
}

TEST(SettingsReadBy, FindsAGetenvByItsLiteral) {
  for (std::string_view call :
       {"std::getenv(\"KNOB\")", "secure_getenv(\"KNOB\")",
        "::getenv( \"KNOB\" )", "thread_safe_getenv(\"KNOB\")",
        "__secure_getenv(\"KNOB\")", "osGetenv(\"KNOB\")", "GetEnv(\"KNOB\")",
        "GetEnvVar(\"KNOB\", value)", "GetFromEnv(\"KNOB\", 0)"}) {
    EXPECT_THAT(
        ReadsOf("x/a.c", absl::StrCat("int f() {\n  g(", call, ");\n}")),
        ElementsAre("2 env KNOB"))
        << call;
  }
  EXPECT_THAT(ReadsOf("x/a.cc", "GetEnvelope(\"x\");\nParseFromEnvelope(e);\n"),
              IsEmpty());
}

TEST(SettingsReadBy, FindsAGetenvByADefinedName) {
  EXPECT_THAT(ReadsOf("lib/mount.c",
                      "#define DEVICE_ENV\t\"FUSE_DEVICE\"\n"
                      "#define OTHER 1\n"
                      "const char *d = getenv(DEVICE_ENV);\n"
                      "const char *o = getenv(OTHER);\n"),
              ElementsAre("3 env FUSE_DEVICE", "4 env * lib/mount.c"));
}

TEST(SettingsReadBy, FindsACallOfAMacroForGetenv) {
  EXPECT_THAT(ReadsOf("x/a.cc",
                      "#define READ GetEnvVar\n"
                      "#define OTHER(name) f(name)\n"
                      "READ(\"KNOB\");\nOTHER(\"NONE\");\n"),
              ElementsAre("3 env KNOB"));
  for (std::string_view define :
       {"#define READ(name) ::getenv(name)\n",
        "#define READ(name) \\\n std::getenv(name)\n"}) {
    EXPECT_THAT(ReadsOf("x/a.cc", absl::StrCat(define, "READ(\"KNOB\");\n")),
                ::testing::Contains(::testing::EndsWith(" env KNOB")))
        << define;
  }
}

TEST(SettingsReadBy, FindsAReadOfAComputedName) {
  for (std::string_view text :
       {"char *v = getenv(name);\n", "char *v = getenv(key.c_str());\n",
        "for (char **e = environ; *e; ++e) {}\n",
        "for (char **e = __environ; *e; ++e) {}\n",
        "for (char **e = _environ; *e; ++e) {}\n",
        "x = {\"getenv\", (SYSCALL)getenv, 0};\n", "auto f = &getenv;\n",
        "open(\"/proc/self/environ\", O_RDONLY);\n",
        "open(\"/proc/thread-self/environ\", 0);\n",
        "open(\"/proc/1/environ\", 0);\n",
        "int main(int argc, char **argv, char **envp) {}\n",
        "int main(int, char *[], char *env[]) { return 0; }\n",
        "int main(int argc,\n    char **argv,\n    char **envp) {\n}\n"}) {
    EXPECT_THAT(ReadsOf("x/a.cc", text), ElementsAre("1 env * x/a.cc")) << text;
  }
}

TEST(SettingsReadBy, PassesOverAMainWithoutAnEnvironment) {
  for (std::string_view text :
       {"int main(int argc, char **argv) { return 0; }\n", "int main() {}\n",
        "int main(int argc, char **argv);\n"}) {
    EXPECT_THAT(ReadsOf("x/a.cc", text), IsEmpty()) << text;
  }
}

TEST(SettingsReadBy, ExcusesOneUseOfEnvironForAChild) {
  constexpr std::string_view kCopy = "for (char **e = environ; *e; ++e) {}\n";
  EXPECT_THAT(ReadsOf("dcfs/a.cc", kCopy, true), IsEmpty());
  for (std::string_view beside :
       {"char **again = environ;\n", "char **again = __environ;\n",
        "char *v = getenv(name);\n", "f(\"/proc/self/environ\");\n",
        "int main(int c, char **v, char **envp) {\n}\n"}) {
    EXPECT_THAT(ReadsOf("dcfs/a.cc", absl::StrCat(kCopy, beside), true),
                ElementsAre("2 env * dcfs/a.cc"))
        << beside;
  }
}

TEST(SettingsReadBy, ExcusesNoOtherNameOfEnviron) {
  for (std::string_view use : {"e = __environ;\n", "e = _environ;\n"}) {
    EXPECT_THAT(ReadsOf("dcfs/a.cc", use, true),
                ElementsAre("1 env * dcfs/a.cc"))
        << use;
  }
}

TEST(SettingsReadBy, PassesOverCommentsLiteralsAndTheFlagMacro) {
  EXPECT_THAT(
      ReadsOf("absl/flags/flag.h",
              "// ABSL_FLAG(int, in_a_comment, 0, \"\");\n"
              "/* getenv(\"IN_A_COMMENT\") */\n"
              "#define ABSL_FLAG(Type, name, default_value, help) \\\n"
              "  ABSL_FLAG_IMPL(Type, name, default_value, help)\n"
              "const char *s = \"getenv(x) ABSL_FLAG(int, s, 0, x)\";\n"),
      IsEmpty());
}

// An option read in the parser, in a function that it calls, and in one that
// this one calls; and one read elsewhere.
constexpr std::string_view kOptionParser =
    R"(absl::Status AddFlag(const NameValue &nv) {
  if (nv.name == "deep") return Refused(nv);
}
absl::Status Scan(Split &split, const NameValue &nv);
absl::Status Scan(Split &split, const NameValue &nv) {
  if (nv.name == "near") {
    split.near = true;
  }
  return AddFlag(nv);
}
void Unrelated(std::string_view name) {
  if (name == "other") Log(name);
}
absl::StatusOr<HelperOptions> SplitHelperOptionsImpl(
    std::span<const std::string> options) {
  if (option == "remount" || option == "allow_other") return Split();
  if (option == "rw") return Split();
  if (option == "ro") return Split();
  if (name == "here") return SplitHelperOptionsImpl({});
  RETURN_IF_ERROR(Scan(split, SplitNameValue(options[0])));
  return split;
}
)";

TEST(SettingsReadBy, FindsTheOptionsOfTheParserAndOfItsParts) {
  EXPECT_THAT(ReadsOf("dcfs/mount_dcfs.cc", kOptionParser),
              UnorderedElementsAre("2 option deep", "6 option near",
                                   "18 option ro", "19 option here"));
}

TEST(SettingsReadBy, FindsTheFlagsOfMountThatAreRequested) {
  EXPECT_THAT(
      ReadsOf("dcfs/mount_dcfs.cc",
              "FlagRequest *GenericFlagRequest(MountFlagRequest &flags,\n"
              "                                std::string_view option) {\n"
              "  if (option == \"nosuid\" || option == \"suid\") return 0;\n"
              "  return nullptr;\n}\n"),
      ElementsAre("3 option nosuid", "3 option suid"));
}

TEST(SettingsReadBy, FindsTheFlagsThatAMountMaySet) {
  EXPECT_THAT(ReadsOf("dcfs/mount_dcfs.cc",
                      "constexpr std::string_view kSettableFlags[] = {\n"
                      "    \"v\",\n    \"vmodule\",\n};\n"),
              ElementsAre("2 option v", "3 option vmodule"));
}

TEST(SettingsReadBy, FindsTheArgumentsOfTheHelpers) {
  EXPECT_THAT(ReadsOf("dcfs/a.cc",
                      "std::function<void(int)> NoteSwitch(char flag) {\n"
                      "  switch (flag) {\n    case 'q':\n      break;\n  }\n}\n"
                      "Args ParseHelperArgsImpl(Span args) {\n"
                      "  for (char flag : args[0]) NoteSwitch(flag);\n}\n"
                      "Args ParseUmountArgs(Span args) {\n"
                      "  if (name == \"--lazy\") lazy = true;\n"
                      "  if (flag == 'l') lazy = true;\n}\n"
                      "Args ParseFsckArgs(Span args) {\n"
                      "  if (arg == \"-V\") {\n  }\n}\n"
                      "Args ParseStatsArgs(Span args) {\n"
                      "  if (arg == \"--format\") {\n  }\n}\n"),
              UnorderedElementsAre(
                  "3 arg mount.dcfs -q", "11 arg umount.fuse.dcfs --lazy",
                  "12 arg umount.fuse.dcfs -l", "15 arg fsck.dcfs -V",
                  "19 arg dcfs --format"));
}

TEST(SettingsReadBy, PassesOverWhatIsNoParserOfOurs) {
  EXPECT_THAT(ReadsOf("lib/c.cc", kOptionParser), IsEmpty());
  EXPECT_THAT(ReadsOf("dcfs/b.cc",
                      "auto s = SplitHelperOptionsImpl(options);\n"
                      "void f() {\n  if (name == \"x\") g();\n}\n"),
              IsEmpty());
  // A body with no end, and a file that ends after the parameters.
  EXPECT_THAT(ReadsOf("dcfs/b.cc",
                      "void ParseFsckArgs(int x) {\n  if (arg == \"-V\")\n"),
              IsEmpty());
  EXPECT_THAT(ReadsOf("dcfs/b.cc", "void ParseFsckArgs(int x)\n"), IsEmpty());
}

}  // namespace
}  // namespace dcfs
