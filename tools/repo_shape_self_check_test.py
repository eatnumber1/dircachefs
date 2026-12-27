# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Self-check of the repository-shape rules (plan steps 26.1 and 26.13).

ErrorMessageTest checks that every check's messages give a
fix and name a rule anchor that exists in the real docs (step 25.68), and
that the anchors and fixes written in repo_shape.py itself are well formed.
"""

import ast
import os
import re
import subprocess
import sys
import tempfile
import unittest

import repo_shape


def write(root, path, text=""):
    full = os.path.join(root, path)
    os.makedirs(os.path.dirname(full), exist_ok=True)
    with open(full, "w", encoding="utf-8") as f:
        f.write(text)


class PythonParsesTest(unittest.TestCase):
    """python_parses, from the command line."""

    def outcome(self, text):
        with tempfile.TemporaryDirectory() as root:
            write(root, "tools/repo_shape_python_files.txt",
                  "# known\ntools/a.py\n//tools:a_lib\n")
            write(root, "tools/a.py", text)
            done = subprocess.run(
                [sys.executable, "-I", repo_shape.__file__, root],
                capture_output=True, text=True, check=False)
        return done.returncode, done.stdout

    def test_a_file_that_parses_is_clean(self):
        self.assertEqual((0, ""), self.outcome("import lib\n"))

    def test_a_file_that_does_not_parse_is_refused(self):
        code, out = self.outcome("import lib\ndef (:\n")
        self.assertEqual(1, code, out)
        self.assertEqual(
            "tools/a.py: does not parse as Python; fix: make it valid "
            "Python; see docs/rules/style/freeze-python.md\n", out)


SETTINGS_HEADER = "# setting | approver and date | reason\n"
MOUNT_PARSER = '''
absl::StatusOr<HelperOptions> SplitHelperOptionsImpl(
    std::span<const std::string> options) {
  for (const std::string &option : options) {
    if (name == "ro") {
      split.read_only = true;
    } else if (name == "fuse_opt") {
      split.fuse_options.emplace_back(*value);
    }
  }
  return split;
}
'''


class ApprovedSettingsTest(unittest.TestCase):

    def setUp(self):
        self._dir = tempfile.TemporaryDirectory()
        self.addCleanup(self._dir.cleanup)
        self.root = self._dir.name

    def problems(self, files, listed="", banned=None):
        write(self.root, "tools/approved_settings.txt",
              SETTINGS_HEADER + listed)
        if banned is not None:
            write(self.root, "tools/banned_symbols.txt", banned)
        sources = []
        for path, text in files.items():
            write(self.root, "src/" + path, text)
            sources.append((path, os.path.join(self.root, "src", path)))
        return repo_shape.approved_settings(self.root, sources)

    def test_an_unlisted_absl_flag_is_reported(self):
        problems = self.problems({
            "dcfs/a.cc": 'ABSL_FLAG(double, knob, 5, "A knob.");\n'})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("dcfs/a.cc:1: reads the setting `flag knob`",
                      problems[0])
        self.assertIn("docs/rules/design/knobless.md", problems[0])

    def test_a_listed_flag_is_clean(self):
        self.assertEqual([], self.problems(
            {"dcfs/a.cc": "ABSL_FLAG(std::vector<std::string>, knob, {},\n"
                          '          "A knob.");\n'},
            "flag knob | russ, 2026-12-10 | why\n"))

    def test_an_unlisted_getenv_is_reported(self):
        for call in ('std::getenv("KNOB")', 'secure_getenv("KNOB")',
                     '::getenv( "KNOB" )'):
            with self.subTest(call=call):
                problems = self.problems(
                    {"x/a.c": "int f() {\n  return %s != 0;\n}\n" % call})
                self.assertEqual(1, len(problems), problems)
                self.assertIn("x/a.c:2: reads the setting `env KNOB`",
                              problems[0])

    def test_a_getenv_of_a_defined_name_is_reported_by_the_name(self):
        problems = self.problems({"lib/mount.c":
                                  '#define DEVICE_ENV\t"FUSE_KERN_DEVICE"\n'
                                  "const char *d = getenv(DEVICE_ENV);\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("lib/mount.c:2: reads the setting `env FUSE_KERN_DEVICE`",
                      problems[0])

    # russ, 2026-12-22: "pass-through is permitted": a source whose object has
    # an `environ` line in tools/banned_symbols.txt with the pass-through
    # reason may name `environ` once, to hand the environment to a child.
    PASS_THROUGH_LINE = (
        "allow dcfs/_objs/a/* environ | pass-through to a child's exec "
        "(russ, 2026-12-22): copied for a child's environment\n")
    COPY = ("void f() {\n"
            "  for (char **e = environ; *e != nullptr; ++e) Use(*e);\n"
            "}\n")

    def test_an_environ_handed_to_a_child_is_excused_by_its_allow_line(self):
        self.assertEqual([], self.problems({"dcfs/a.cc": self.COPY},
                                           banned=self.PASS_THROUGH_LINE))

    def test_an_environ_without_the_allow_line_is_refused(self):
        for banned in (None, "", "# nothing\n"):
            with self.subTest(banned=banned):
                problems = self.problems({"dcfs/a.cc": self.COPY},
                                         banned=banned)
                self.assertTrue(any("whose name is computed" in p
                                    for p in problems), problems)

    def test_an_allow_line_for_another_object_does_not_excuse_it(self):
        problems = self.problems(
            {"dcfs/a.cc": self.COPY},
            banned=self.PASS_THROUGH_LINE.replace("/a/", "/b/"))
        self.assertTrue(any("whose name is computed" in p for p in problems),
                        problems)

    def test_an_allow_line_with_another_reason_does_not_excuse_it(self):
        problems = self.problems(
            {"dcfs/a.cc": self.COPY},
            banned="allow dcfs/_objs/a/* environ | rows: env TZ -- why\n")
        self.assertTrue(any("whose name is computed" in p for p in problems),
                        problems)

    def test_only_the_word_environ_is_excused(self):
        for read in ("__environ", "_environ"):
            with self.subTest(read=read):
                problems = self.problems(
                    {"dcfs/a.cc": self.COPY.replace("environ", read)},
                    banned=self.PASS_THROUGH_LINE)
                self.assertTrue(any("whose name is computed" in p
                                    for p in problems), problems)

    def test_another_read_beside_it_is_still_refused(self):
        for beside in ("char *v = getenv(name);\n",
                       'const char *p = "/proc/self/environ";\n',
                       "int main(int c, char **v, char **envp) {\n}\n",
                       "char **again = environ;\n"):
            with self.subTest(beside=beside):
                problems = self.problems(
                    {"dcfs/a.cc": self.COPY + beside},
                    banned=self.PASS_THROUGH_LINE)
                self.assertTrue(any("whose name is computed" in p
                                    for p in problems), problems)

    def test_a_second_file_is_not_excused_by_the_first_ones_line(self):
        problems = self.problems({"dcfs/a.cc": self.COPY,
                                  "dcfs/b.cc": self.COPY},
                                 banned=self.PASS_THROUGH_LINE)
        self.assertEqual(1, sum("whose name is computed" in p
                                for p in problems), problems)
        self.assertTrue(any(p.startswith("dcfs/b.cc:") for p in problems),
                        problems)

    def test_a_getenv_of_a_computed_name_is_reported_by_its_file(self):
        problems = self.problems({"x/a.cc": "char *v = getenv(name);\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("reads the setting `env * x/a.cc`", problems[0])

    def test_comments_strings_and_the_macro_itself_are_not_settings(self):
        self.assertEqual([], self.problems({
            "absl/flags/flag.h":
                "// ABSL_FLAG(int, in_a_comment, 0, \"\");\n"
                "/* getenv(\"IN_A_COMMENT\") */\n"
                "#define ABSL_FLAG(Type, name, default_value, help) \\\n"
                "  ABSL_FLAG_IMPL(Type, name, default_value, help)\n"
                "const char *s = \"getenv(x) ABSL_FLAG(int, s, 0, x)\";\n"}))

    def test_a_dcfs_mount_option_is_a_setting(self):
        problems = self.problems({"dcfs/mount_dcfs.cc": MOUNT_PARSER},
                                 "option ro | russ, 2026-12-10 | why\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("dcfs/mount_dcfs.cc:7: reads the setting "
                      "`option fuse_opt`", problems[0])

    def test_a_flag_a_mount_may_set_is_an_option(self):
        problems = self.problems({"dcfs/mount_dcfs.cc":
                                  'constexpr std::string_view '
                                  'kSettableFlags[] = {\n    "v", "vmodule",'
                                  '\n};\n'},
                                 "option v | russ, 2026-12-10 | why\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("dcfs/mount_dcfs.cc:2: reads the setting "
                      "`option vmodule`", problems[0])

    def test_every_option_of_the_parser_is_a_setting_but_mount8s_own(self):
        parser = (
            "absl::StatusOr<HelperOptions> SplitHelperOptionsImpl(\n"
            "    std::span<const std::string> options) {\n"
            "  if (option == \"remount\") return split;\n"
            "  if (option == \"allow_other\") return split;\n"
            "  if (option == \"rw\") return split;\n"
            "  if (option == \"ro\") return split;\n"
            "  if (option == \"sync\") return split;\n"
            "  return split;\n"
            "}\n")
        problems = self.problems({"dcfs/mount_dcfs.cc": parser},
                                 "option ro | russ, 2026-12-21 | why\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("reads the setting `option sync`", problems[0])

    def test_a_row_for_an_option_nothing_reads_is_stale(self):
        problems = self.problems({"dcfs/mount_dcfs.cc": "int x;\n"},
                                 "option nosuid | russ, 2026-12-21 | why\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("lists `option nosuid`, which no shipped source reads",
                      problems[0])

    def test_an_env_row_nothing_reads_is_stale(self):
        problems = self.problems(
            {"dcfs/a.cc": 'const char *v = getenv("READ");\n'},
            "env READ | russ, 2026-12-10 | why\n"
            "env UNREAD | russ, 2026-12-10 | why\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("lists `env UNREAD`, which no shipped source reads",
                      problems[0])

    def test_a_generic_mount_flag_is_an_option_without_the_prefix(self):
        parser = (
            "FlagRequest *GenericFlagRequest(MountFlagRequest &flags,\n"
            "                                std::string_view option) {\n"
            "  if (option == \"nosuid\" || option == \"suid\") return 0;\n"
            "  return nullptr;\n"
            "}\n")
        problems = self.problems({"dcfs/mount_dcfs.cc": parser},
                                 "option nosuid | russ, 2026-12-21 | why\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("dcfs/mount_dcfs.cc:3: reads the setting "
                      "`option suid`", problems[0])

    def test_ro_of_the_option_parser_is_an_option(self):
        parser = (
            "absl::StatusOr<HelperOptions> SplitHelperOptionsImpl(\n"
            "    std::span<const std::string> options) {\n"
            "  if (option == \"ro\") ro_named = true;\n"
            "  if (option == \"remount\") return split;\n"
            "  return split;\n"
            "}\n")
        problems = self.problems({"dcfs/mount_dcfs.cc": parser})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("reads the setting `option ro`", problems[0])

    def test_an_option_read_in_a_function_the_parser_calls_is_a_setting(self):
        # SplitHelperOptionsImpl was one function of 73 until 2026-12-24;
        # its parts read the options now, one call or two away.
        parts = (
            "absl::Status AddFlag(const NameValue &nv) {\n"
            "  if (nv.name == \"deep\") return Refused(nv);\n"
            "}\n"
            "absl::Status Scan(Split &split, const NameValue &nv) {\n"
            "  if (nv.name == \"near\") {\n"
            "    split.near = true;\n"
            "  }\n"
            "  return AddFlag(nv);\n"
            "}\n"
            "void Unrelated(std::string_view name) {\n"
            "  if (name == \"other\") Log(name);\n"
            "}\n"
            "absl::StatusOr<HelperOptions> SplitHelperOptionsImpl(\n"
            "    std::span<const std::string> options) {\n"
            "  if (options.empty()) return Split();\n"
            "  RETURN_IF_ERROR(Scan(split, SplitNameValue(options[0])));\n"
            "  return split;\n"
            "}\n")
        problems = self.problems({"dcfs/mount_dcfs.cc": parts})
        self.assertEqual(
            ["dcfs/mount_dcfs.cc:2: reads the setting `option deep`",
             "dcfs/mount_dcfs.cc:5: reads the setting `option near`"],
            sorted(p.split(",")[0] for p in problems))

    def test_an_argument_read_in_a_function_the_parser_calls_is_one(self):
        problems = self.problems({
            "dcfs/mount_dcfs.cc":
            "std::function<void(int)> NoteSwitch(char flag) {\n"
            "  switch (flag) {\n"
            "    case 'q':\n"
            "      break;\n"
            "  }\n"
            "}\n"
            "Args ParseHelperArgsImpl(Span args) {\n"
            "  for (char flag : args[0]) NoteSwitch(flag);\n"
            "}\n"})
        self.assertEqual(
            ["dcfs/mount_dcfs.cc:3: reads the setting `arg mount.dcfs -q`"],
            [p.split(",")[0] for p in problems])

    def test_a_call_of_the_parser_and_a_file_outside_dcfs_add_no_option(self):
        self.assertEqual([], self.problems({
            "dcfs/b.cc": "auto s = SplitHelperOptionsImpl(options);\n"
                         "void f() {\n  if (name == \"x\") g();\n}\n",
            "lib/c.cc": MOUNT_PARSER}))

    def test_a_row_for_a_setting_no_longer_read_is_reported(self):
        problems = self.problems({"dcfs/a.cc": "int x;\n"},
                                 "env GONE | russ, 2026-12-10 | why\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("tools/approved_settings.txt: lists `env GONE`, which "
                      "no shipped source reads", problems[0])

    def test_a_row_without_approver_or_reason_is_reported(self):
        for row in ("flag knob\n", "flag knob | russ, 2026-12-10\n",
                    "flag knob | | why\n"):
            with self.subTest(row=row):
                problems = self.problems(
                    {"dcfs/a.cc": 'ABSL_FLAG(int, knob, 0, "");\n'}, row)
                self.assertEqual(1, len(problems), problems)
                self.assertIn("three non-empty fields", problems[0])

    def test_a_plain_flags_global_is_a_flag(self):
        # Abseil's usage flags (absl/flags/internal/usage.cc) are globals
        # the parser sets, not ABSL_FLAG definitions.
        problems = self.problems({"absl/flags/internal/usage.cc":
                                  "namespace x {\nbool FLAGS_help = false;\n"
                                  "}\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("usage.cc:2: reads the setting `flag help`",
                      problems[0])

    def test_the_helpers_command_line_flags_are_settings(self):
        problems = self.problems({"dcfs/mount_dcfs.cc":
                                  "Args ParseHelperArgsImpl(Span args) {\n"
                                  "  switch (flag) {\n"
                                  "    case 'f':\n"
                                  "      break;\n"
                                  "  }\n"
                                  "}\n"
                                  "Args ParseUmountArgs(Span args) {\n"
                                  '  if (name == "--lazy") lazy = true;\n'
                                  "  if (flag == 'l') lazy = true;\n"
                                  "}\n",
                                  "dcfs/fsck.cc":
                                  "Args ParseFsckArgs(Span args) {\n"
                                  '  if (arg == "-V") {\n'
                                  "  }\n"
                                  "}\n",
                                  "dcfs/stats.cc":
                                  "Args ParseStatsArgs(Span args) {\n"
                                  '  if (arg == "--format") {\n'
                                  "  }\n"
                                  "}\n"})
        self.assertEqual(
            ["dcfs/stats.cc:2: reads the setting `arg dcfs --format`",
             "dcfs/fsck.cc:2: reads the setting `arg fsck.dcfs -V`",
             "dcfs/mount_dcfs.cc:3: reads the setting `arg mount.dcfs -f`",
             "dcfs/mount_dcfs.cc:8: reads the setting "
             "`arg umount.fuse.dcfs --lazy`",
             "dcfs/mount_dcfs.cc:9: reads the setting "
             "`arg umount.fuse.dcfs -l`"],
            [p.split(",")[0] for p in problems])

    def test_a_computed_getenv_in_dcfs_is_refused_even_when_listed(self):
        problems = self.problems(
            {"dcfs/a.cc": "const char *v = std::getenv(key.c_str());\n"},
            "env * dcfs/a.cc | russ, 2026-12-10 | why\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("dcfs/a.cc:1: reads an environment variable whose "
                      "name is computed", problems[0])

    def test_a_wrappers_call_with_a_literal_name_is_that_name(self):
        problems = self.problems({"absl/flags/parse.cc":
                                  'GetEnvVar("FLAGS_x", value);\n'
                                  'int n = GetFromEnv("ABSL_N", 0);\n'})
        self.assertEqual(
            ["absl/flags/parse.cc:2: reads the setting `env ABSL_N`",
             "absl/flags/parse.cc:1: reads the setting `env FLAGS_x`"],
            [p.split(",")[0] for p in problems])

    def test_environ_and_getenv_by_address_are_computed_reads(self):
        for code in ("for (char **e = environ; *e; ++e) {}\n",
                     '{ "getenv", (SYSCALL)getenv, 0 },\n'):
            with self.subTest(code=code):
                problems = self.problems({"x/a.c": code})
                self.assertEqual(1, len(problems), problems)
                self.assertIn("x/a.c:1: reads the setting `env * x/a.c`",
                              problems[0])

    def test_a_source_of_any_extension_is_read(self):
        # The aspect yields every file of srcs, hdrs and textual_hdrs, so
        # the scan reads them all, not only .cc and .h.
        for name in ("a.cxx", "a.hh", "a.hxx", "a.ipp", "a.tcc", "a.def",
                     "a.S", "a.c++"):
            with self.subTest(name=name):
                problems = self.problems(
                    {"x/" + name: 'const char *v = getenv("KNOB");\n'})
                self.assertEqual(1, len(problems), problems)
                self.assertIn("reads the setting `env KNOB`", problems[0])

    def test_proc_environ_outside_dcfs_is_a_read_of_the_environment(self):
        code = 'auto fd = open("/proc/self/environ", O_RDONLY);\n'
        problems = self.problems({"x/a.cc": code})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("x/a.cc:1: reads the setting `env * x/a.cc`",
                      problems[0])
        self.assertEqual([], self.problems(
            {"x/a.cc": code}, "env * x/a.cc | russ, 2026-12-10 | why\n"))

    def test_mains_third_parameter_is_a_read_of_the_environment(self):
        for code in ("int main(int argc, char **argv, char **envp) {}\n",
                     "int main(int, char *[], char *env[]) { return 0; }\n",
                     "int main(int argc,\n         char **argv,\n"
                     "         char **envp) {\n}\n"):
            with self.subTest(code=code):
                problems = self.problems({"x/a.cc": code})
                self.assertEqual(1, len(problems), problems)
                self.assertIn("reads the setting `env * x/a.cc`",
                              problems[0])
                problems = self.problems(
                    {"dcfs/a.cc": code},
                    "env * dcfs/a.cc | russ, 2026-12-10 | why\n")
                self.assertEqual(1, len(problems), problems)
                self.assertIn("whose name is computed", problems[0])

    def test_a_main_with_fewer_parameters_reads_nothing(self):
        for code in ("int main(int argc, char **argv) { return 0; }\n",
                     "int main() { return 0; }\n",
                     "int main(int argc, char **argv);\n"):
            with self.subTest(code=code):
                self.assertEqual([], self.problems({"x/a.cc": code}))

    def test_a_macro_alias_of_getenv_reads_the_names_it_is_called_with(self):
        for define in ("#define GETENV getenv\n",
                       "#define GETENV(name) ::getenv(name)\n",
                       "#define GETENV(name) \\\n    std::getenv(name)\n"):
            with self.subTest(define=define):
                problems = self.problems(
                    {"x/a.cc": define + 'const char *v = GETENV("KNOB");\n'},
                    "env * x/a.cc | russ, 2026-12-10 | why\n")
                self.assertEqual(1, len(problems), problems)
                self.assertIn("reads the setting `env KNOB`", problems[0])

    def test_a_class_row_needs_no_reader(self):
        row = ('class glibc | russ, 2026-12-22 ("Blanket exception for '
               'glibc knobs.") | glibc and the loader\n')
        self.assertEqual([], self.problems({"x/a.cc": "int x;\n"}, row))

    def test_a_class_row_needs_its_three_fields(self):
        problems = self.problems({"x/a.cc": "int x;\n"},
                                 "class glibc | russ, 2026-12-22 |\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("without three non-empty fields", problems[0])

    def test_a_class_row_listed_twice_is_reported(self):
        row = "class glibc | russ, 2026-12-22 | why\n"
        problems = self.problems({"x/a.cc": "int x;\n"}, row + row)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("lists `class glibc` 2 times", problems[0])

    def test_a_duplicate_row_is_reported(self):
        row = "flag knob | russ, 2026-12-10 | why\n"
        problems = self.problems(
            {"dcfs/a.cc": 'ABSL_FLAG(int, knob, 0, "");\n'}, row + row)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("tools/approved_settings.txt: lists `flag knob` 2 times",
                      problems[0])

    def test_environ_in_dcfs_is_refused(self):
        for code in ("for (char **e = environ; *e; ++e) {}\n",
                     "auto f = &getenv;\n"):
            with self.subTest(code=code):
                problems = self.problems(
                    {"dcfs/a.cc": code},
                    "env * dcfs/a.cc | russ, 2026-12-10 | why\n")
                self.assertEqual(1, len(problems), problems)
                self.assertIn("dcfs/a.cc:1: reads an environment variable "
                              "whose name is computed", problems[0])

    def test_environ_aliases_and_proc_environ_in_dcfs_are_refused(self):
        for code in ("for (char **e = __environ; *e; ++e) {}\n",
                     "for (char **e = _environ; *e; ++e) {}\n",
                     'auto fd = open("/proc/self/environ", O_RDONLY);\n',
                     'auto fd = open("/proc/thread-self/environ", 0);\n',
                     'auto fd = open("/proc/1/environ", O_RDONLY);\n'):
            with self.subTest(code=code):
                problems = self.problems(
                    {"dcfs/a.cc": code},
                    "env * dcfs/a.cc | russ, 2026-12-10 | why\n")
                self.assertEqual(1, len(problems), problems)
                self.assertIn("dcfs/a.cc:1: reads an environment variable "
                              "whose name is computed", problems[0])

    def test_a_flags_global_with_qualifiers_is_a_flag(self):
        for line in ("static bool FLAGS_knob = false;\n",
                     "const bool FLAGS_knob = false;\n",
                     "ABSL_CONST_INIT bool FLAGS_knob = false;\n"):
            with self.subTest(line=line):
                problems = self.problems({"absl/a.cc": line})
                self.assertEqual(1, len(problems), problems)
                self.assertIn("reads the setting `flag knob`", problems[0])

    def test_a_statement_that_uses_a_flags_global_defines_nothing(self):
        self.assertEqual([], self.problems({"absl/a.cc":
                                            "  return FLAGS_x;\n"
                                            "  std::cerr << FLAGS_w;\n"
                                            "  ok = a < FLAGS_v;\n"
                                            "  delete FLAGS_y;\n"
                                            "  throw FLAGS_z;\n"}))

    def test_a_name_that_only_contains_env_is_not_a_read(self):
        self.assertEqual([], self.problems({"x/a.cc":
                                            "Envelope e = GetEnvelope(x);\n"
                                            "ParseFromEnvelope(e);\n"}))

    def test_every_getenv_wrapper_name_is_a_read(self):
        for call in ("thread_safe_getenv", "__secure_getenv", "osGetenv",
                     "GetEnv", "GetEnvVar", "GetFromEnv"):
            with self.subTest(call=call):
                problems = self.problems(
                    {"x/a.cc": 'auto v = %s("KNOB");\n' % call})
                self.assertEqual(1, len(problems), problems)
                self.assertIn("reads the setting `env KNOB`", problems[0])

    def test_the_fixture_library_fails_against_the_real_list(self):
        # The Bazel fixture (tools/approved_settings_fixture.cc), collected
        # by tools/shipped_sources.bzl as the shipped binaries are: its flag
        # and its environment variable are not on the real list.
        sources = repo_shape.shipped_sources(REAL["settings_fixture"])
        self.assertIn("tools/approved_settings_fixture.cc",
                      [display for display, _ in sources])
        problems = repo_shape.approved_settings(REAL["root"], sources)
        unlisted = [p for p in problems if ": reads the setting" in p]
        self.assertEqual(2, len(unlisted), unlisted)
        self.assertIn("`env DCFS_UNAPPROVED_FIXTURE_ENV`", unlisted[0])
        self.assertIn("`flag unapproved_fixture_flag`", unlisted[1])


REAL = {}  # the workspace, from the anchor= argument (as repo_shape_test)


def files(root):
    return [os.path.relpath(os.path.join(d, n), root)
            for d, _, names in os.walk(root) for n in names]


def names_a_rule(path, rule, message):
    """A rule anchor is a rule file, or a marker in a file."""
    text = repo_shape.read(REAL["root"], path)
    if rule:
        assert '<a id="%s"></a>' % rule in text, message
    else:
        assert text.startswith("---\n"), message
        assert re.match(r"docs/rules/[a-z]+/[a-z0-9-]+\.md$", path), message


class ErrorMessageTest(unittest.TestCase):

    def test_every_anchor_literal_in_repo_shape_names_a_rule(self):
        with open(repo_shape.__file__, encoding="utf-8") as f:
            source = f.read()
        anchors = set(re.findall(r"[\w./-]+\.md#rule-[a-z0-9-]+", source))
        anchors |= set(re.findall(r"docs/rules/[a-z]+/[a-z0-9-]+\.md", source))
        self.assertTrue(anchors)
        for anchor in sorted(anchors):
            path, _, rule = anchor.partition("#")
            with self.subTest(anchor=anchor):
                names_a_rule(path, rule, anchor)

    def test_every_problem_call_passes_a_rule_anchor(self):
        with open(repo_shape.__file__, encoding="utf-8") as f:
            tree = ast.parse(f.read())
        calls = [node for node in ast.walk(tree)
                 if isinstance(node, ast.Call) and
                 isinstance(node.func, ast.Name) and
                 node.func.id == "problem"]
        self.assertTrue(calls)
        for call in calls:
            with self.subTest(line=call.lineno):
                self.assertEqual([], call.keywords)
                self.assertEqual(4, len(call.args))

    def test_every_problem_call_passes_a_non_empty_fix(self):
        with open(repo_shape.__file__, encoding="utf-8") as f:
            tree = ast.parse(f.read())
        calls = [node for node in ast.walk(tree)
                 if isinstance(node, ast.Call) and
                 isinstance(node.func, ast.Name) and
                 node.func.id == "problem"]
        self.assertTrue(calls)
        for call in calls:
            with self.subTest(line=call.lineno):
                self.assertGreaterEqual(len(call.args), 3)
                fix = call.args[2]
                if isinstance(fix, ast.Constant):
                    self.assertTrue(fix.value.strip())

    def test_no_check_appends_a_bare_string_to_its_problems(self):
        """A message made outside problem() has no fix clause forced on it:
        what is appended to a problems list is a call (problem() or a twin
        of it), never a string, a format or an f-string."""
        with open(repo_shape.__file__, encoding="utf-8") as f:
            tree = ast.parse(f.read())
        raw = (ast.Constant, ast.BinOp, ast.JoinedStr)
        found = []
        for node in ast.walk(tree):
            if (isinstance(node, ast.Call) and
                    isinstance(node.func, ast.Attribute) and
                    node.func.attr in ("append", "extend") and
                    isinstance(node.func.value, ast.Name) and
                    "problem" in node.func.value.id and node.args):
                added = node.args[-1]
                if isinstance(added, ast.List):
                    found += [e.lineno for e in added.elts
                              if isinstance(e, raw)]
                elif isinstance(added, raw):
                    found.append(added.lineno)
        self.assertEqual([], found)


FDS_LIST = "tools/repo_shape_fds_never_paths.txt"
FDS_HEADER = "# path | function | reason\n"
FDS_RULE = "docs/rules/design/fds-never-paths.md"
# Fixture wrappers, in the shapes of bedrock/syscalls.h and
# bedrock/backing_syscalls.h: a path-only call, *at calls (one of them with
# the path after the directory, as symlinkat), descriptor calls and a call
# that takes a string that is no path.
FDS_SYSCALLS_H = """namespace dcfs::syscalls {
// open(2), with a path.
absl::StatusOr<FileDescriptor> open(std::string_view path, int flags,
                                    mode_t mode = 0);
absl::StatusOr<std::string> mkdtemp(std::string_view pattern);
absl::StatusOr<FileDescriptor> mkstemp(std::string &pattern);
absl::StatusOr<struct stat> fstat(const FileDescriptor &fd);
absl::StatusOr<FileDescriptor> openat(DirFd dirfd, std::string_view pathname,
                                      int flags = 0, mode_t mode = 0);
absl::Status symlinkat(std::string_view target, DirFd newdirfd,
                       std::string_view linkpath);
void syslog(int priority, std::string_view message);
absl::Status mount(const char *source, std::string_view target,
                   const char *fstype, unsigned long flags, const void *data);
}  // namespace dcfs::syscalls
"""
FDS_BACKING_H = """namespace dcfs {
absl::StatusOr<FileDescriptor> BackingOpenat(DirFd dirfd, std::string_view pathname,
                                      int flags = 0, mode_t mode = 0);
absl::Status BackingTruncate(std::string_view path, off_t length);
absl::Status BackingFsync(const FileDescriptor &fd);
absl::StatusOr<int> BackingIoctl(const FileDescriptor &fd, uint64_t request,
                          auto &&...args) {
  return syscalls::ioctl(fd, request, args...);
}
}  // namespace dcfs
"""


class FdsNeverPathsTest(unittest.TestCase):
    """repo_shape.fds_never_paths: a shipped source calls a wrapper of
    bedrock/syscalls.h or bedrock/backing_syscalls.h that resolves a path from
    the current directory or from / only in a function that
    tools/repo_shape_fds_never_paths.txt lists, with its reason; the list
    only shrinks (docs/rules/design/fds-never-paths.md)."""

    def setUp(self):
        self._dir = tempfile.TemporaryDirectory()
        self.addCleanup(self._dir.cleanup)
        self.root = self._dir.name
        write(self.root, "bedrock/syscalls.h", FDS_SYSCALLS_H)
        write(self.root, "bedrock/backing_syscalls.h", FDS_BACKING_H)

    def problems(self, files, listed=""):
        write(self.root, FDS_LIST, FDS_HEADER + listed)
        sources = []
        for path, text in files.items():
            write(self.root, "src/" + path, text)
            sources.append((path, os.path.join(self.root, "src", path)))
        return repo_shape.fds_never_paths(self.root, sources)

    def test_the_path_wrappers_are_read_from_the_headers(self):
        self.assertEqual(
            ({"open", "mkdtemp", "mkstemp", "mount"}, {"openat", "symlinkat"},
             {"BackingTruncate"}, {"BackingOpenat"}),
            repo_shape.path_wrappers(self.root))

    def test_a_header_with_no_path_wrapper_is_reported(self):
        # A parse that finds nothing would pass every source: refused.
        write(self.root, "bedrock/syscalls.h", "namespace dcfs::syscalls {}\n")
        problems = self.problems({})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("bedrock/syscalls.h: declares no wrapper that takes a "
                      "path", problems[0])

    def test_an_unlisted_path_call_is_reported_with_its_function(self):
        problems = self.problems({"dcfs/a.cc":
                                  "namespace dcfs {\n"
                                  "absl::Status Serve(int x) {\n"
                                  "  auto fd = syscalls::open(\"/x\", 0);\n"
                                  "  return fd.status();\n"
                                  "}\n"
                                  "}  // namespace dcfs\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("dcfs/a.cc:3: Serve calls syscalls::open, which "
                      "resolves a path from the current directory or from /",
                      problems[0])
        self.assertIn(FDS_RULE, problems[0])

    def test_a_listed_function_is_clean(self):
        self.assertEqual([], self.problems(
            {"dcfs/a.cc": "void Start() {\n  syscalls::open(p, 0);\n"
                          "  ::bedrock::syscalls::mkdtemp(p);\n}\n"},
            "dcfs/a.cc | Start | startup: opens SOURCE\n"))

    def test_a_path_call_after_the_mount_in_run_daemon_is_reported(self):
        # dcfs/main.cc's list row is PrepareDaemon, the startup before
        # fuse_session_mount: a path call RunDaemon makes after the mount is
        # a finding, though RunDaemon calls PrepareDaemon.
        main = ("namespace dcfs {\nnamespace {\n"
                "absl::Status PrepareDaemon(const Args &args) {\n"
                "  return BackingOpenat(DirFd::Cwd(), args.source, 0)"
                ".status();\n}\n"
                "absl::Status RunDaemon(const Args &args) {\n"
                "  RETURN_IF_ERROR(PrepareDaemon(args));\n"
                "  fuse_session_mount(session, mountpoint);\n"
                "  return syscalls::open(\"/run/x\", 0).status();\n}\n"
                "}  // namespace\n}  // namespace dcfs\n"
                # After the calls, so that they keep their line numbers.
                "#include \"bedrock/backing_syscalls.h\"\n")
        listed = "dcfs/main.cc | PrepareDaemon | startup: opens SOURCE\n"
        problems = self.problems({"dcfs/main.cc": main}, listed)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("dcfs/main.cc:9: RunDaemon calls syscalls::open",
                      problems[0])

    def test_the_row_must_name_the_same_file(self):
        problems = self.problems(
            {"dcfs/b.cc": "void Start() {\n  syscalls::open(p, 0);\n}\n",
             "dcfs/a.cc": "void Start() {\n  syscalls::open(p, 0);\n}\n"},
            "dcfs/a.cc | Start | startup: opens SOURCE\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("dcfs/b.cc:2: Start calls syscalls::open", problems[0])

    def test_an_at_call_from_the_current_directory_is_reported(self):
        # A header's bare calls are read (a_bare_call_in_a_header_is_a_call),
        # with or without the namespace that a caller outside of it writes.
        for call in ("BackingOpenat(DirFd::Cwd(), name, O_RDONLY)",
                     "BackingOpenat(DirFd::kCwd, name, O_RDONLY)",
                     "dcfs::BackingOpenat(DirFd::Cwd(), name, O_RDONLY)",
                     "bedrock::BackingOpenat(DirFd::Cwd(), name, O_RDONLY)",
                     "::bedrock::syscalls::openat(DirFd::Cwd(), name)",
                     "syscalls::openat(DirFd::Cwd(), name)",
                     "syscalls::symlinkat(target, DirFd::Cwd(), name)"):
            with self.subTest(call=call):
                problems = self.problems(
                    {"dcfs/a.h": "void Lookup() {\n  %s;\n}\n" % call})
                self.assertEqual(1, len(problems), problems)
                self.assertIn("dcfs/a.h:2: Lookup calls ", problems[0])

    def test_an_at_call_with_an_absolute_path_is_reported(self):
        for path in ('"/etc/x"', 'absl::StrCat("/proc/", pid, "/stat")',
                     "ProcFdPath(fd)", "ProcFdInfoPath(fd)"):
            with self.subTest(path=path):
                problems = self.problems({"dcfs/a.h":
                                          "void Lookup() {\n"
                                          "  BackingOpenat(dir, %s, 0);\n"
                                          "}\n" % path})
                self.assertEqual(1, len(problems), problems)
                self.assertIn("dcfs/a.h:2: Lookup calls BackingOpenat",
                              problems[0])

    def test_an_at_call_on_a_held_directory_is_clean(self):
        self.assertEqual([], self.problems({"dcfs/a.h":
                                            "void Lookup() {\n"
                                            "  BackingOpenat(dir, name, 0);\n"
                                            "  syscalls::openat(\n"
                                            "      parent, \"child\");\n"
                                            "  BackingFsync(fd);\n"
                                            "  syscalls::fstat(fd);\n"
                                            "  syscalls::syslog(1, \"/x\");\n"
                                            "}\n"}))

    def test_comments_strings_members_and_other_namespaces_are_not_calls(self):
        self.assertEqual([], self.problems({"dcfs/a.cc":
                                            "void F() {\n"
                                            "  // syscalls::open(p, 0)\n"
                                            "  /* BackingTruncate(p, 0) */\n"
                                            "  s = \"syscalls::open(p, 0)\";\n"
                                            "  file.open(p);\n"
                                            "  ptr->open(p);\n"
                                            "  std::open(p);\n"
                                            "  other::syscalls::open(p);\n"
                                            "  BackingTruncate(p, 0);\n"
                                            "}\n"}))

    def test_a_declaration_is_not_a_call(self):
        self.assertEqual([], self.problems({"dcfs/a.h":
                                            "namespace dcfs {\n"
                                            "absl::Status BackingTruncate(\n"
                                            "    std::string_view path, "
                                            "off_t length);\n"
                                            "}\n"}))

    def test_an_include_after_the_calls_still_makes_them_calls(self):
        problems = self.problems({"dcfs/backing.cc":
                                  "namespace dcfs {\n"
                                  "absl::Status TruncateOPath(int fd) {\n"
                                  "  return BackingTruncate(ProcFdPath(fd), 0);\n"
                                  "}\n"
                                  "absl::Status Reopen(int fd) {\n"
                                  "  return BackingOpenat(DirFd::Cwd(), p, 0);\n"
                                  "}\n"
                                  # Where the include stands does not
                                  # matter to the check; here, the calls
                                  # above keep their line numbers.
                                  "#include \"bedrock/backing_syscalls.h\"\n"
                                  "}  // namespace dcfs\n"})
        self.assertEqual(2, len(problems), problems)
        self.assertIn("dcfs/backing.cc:3: TruncateOPath calls BackingTruncate",
                      problems[0])
        self.assertIn("dcfs/backing.cc:6: Reopen calls BackingOpenat", problems[1])

    def test_a_bare_call_in_a_source_that_includes_the_wrappers_is_a_call(self):
        # Flat dcfs, where the wrappers are: the include, not a namespace,
        # says a bare name may be a wrapper's.
        problems = self.problems({"dcfs/clone.cc":
                                  "#include \"bedrock/backing_syscalls.h\"\n"
                                  "namespace dcfs {\n"
                                  "absl::Status Reopen(int fd) {\n"
                                  "  return BackingOpenat(DirFd::Cwd(), p, 0);\n"
                                  "}\n"
                                  "}  // namespace dcfs\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("dcfs/clone.cc:4: Reopen calls BackingOpenat", problems[0])

    def test_a_bare_call_in_a_header_is_a_call(self):
        # misc-include-cleaner does not read a header as a main file, so a
        # header may reach the wrappers through another header: every
        # header's bare calls are read, include or not.
        problems = self.problems({"dcfs/a.h":
                                  "namespace dcfs {\n"
                                  "inline absl::Status Cut(int fd) {\n"
                                  "  return BackingTruncate(ProcFdPath(fd), 0);\n"
                                  "}\n"
                                  "}  // namespace dcfs\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("dcfs/a.h:3: Cut calls BackingTruncate", problems[0])

    def test_a_source_without_the_include_is_not_read_bare(self):
        # A .cc file that calls a wrapper includes its header itself
        # (misc-include-cleaner), so without the include a bare name is some
        # other function's (a fixture's, a helper's).
        self.assertEqual([], self.problems({"dcfs/b.cc":
                                            "namespace dcfs {\n"
                                            "absl::Status Cut(int fd) {\n"
                                            "  return BackingTruncate(p, 0);\n"
                                            "}\n"
                                            "}  // namespace dcfs\n"}))

    def test_the_wrappers_own_definitions_are_not_read(self):
        self.assertEqual([], self.problems({
            "bedrock/backing_syscalls.cc":
                "namespace dcfs {\n"
                "absl::Status BackingTruncate(std::string_view path, off_t n) {\n"
                "  return syscalls::truncate(path, n);\n}\n}\n",
            "bedrock/syscalls.cc":
                "absl::Status open(std::string_view path, int flags) {\n"
                "  return Check(::open(p, flags));\n}\n"}))

    def test_a_method_lambda_and_constructor_take_their_functions_name(self):
        problems = self.problems({"dcfs/a.cc":
                                  "Foo::Foo(int x) : a_{x}, b_(x) {\n"
                                  "  syscalls::open(p, 0);\n"
                                  "}\n"
                                  "absl::StatusOr<struct stat> Foo::Bar() "
                                  "const {\n"
                                  "  auto f = [&]() {\n"
                                  "    if (x) { syscalls::open(p, 0); }\n"
                                  "  };\n"
                                  "}\n"
                                  "class Baz {\n"
                                  " public:\n"
                                  "  void Qux() { syscalls::open(p, 0); }\n"
                                  "};\n"})
        self.assertEqual(
            ["dcfs/a.cc:2: Foo::Foo calls syscalls::open",
             "dcfs/a.cc:6: Foo::Bar calls syscalls::open",
             "dcfs/a.cc:11: Baz::Qux calls syscalls::open"],
            [p.split(", which")[0] for p in problems])

    def test_a_call_outside_any_function_is_reported_as_file_scope(self):
        problems = self.problems({"dcfs/a.cc":
                                  "auto kFd = syscalls::open(p, 0);\n"})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("dcfs/a.cc:1: (file scope) calls syscalls::open",
                      problems[0])

    def test_a_row_whose_function_no_longer_calls_one_is_reported(self):
        problems = self.problems({"dcfs/a.cc": "void Start() {}\n"},
                                 "dcfs/a.cc | Start | startup: why\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("%s: lists dcfs/a.cc | Start, which calls no wrapper "
                      "that resolves a path" % FDS_LIST, problems[0])

    def test_a_row_without_a_reason_is_reported(self):
        for row in ("dcfs/a.cc | Start\n", "dcfs/a.cc | Start | \n",
                    "dcfs/a.cc | | why\n"):
            with self.subTest(row=row):
                problems = self.problems(
                    {"dcfs/a.cc": "void Start() {\n  syscalls::open(p, 0);"
                                  "\n}\n"}, row)
                self.assertTrue(problems)
                self.assertIn("three non-empty fields", problems[0])

    def test_a_duplicate_row_is_reported(self):
        row = "dcfs/a.cc | Start | startup: why\n"
        problems = self.problems(
            {"dcfs/a.cc": "void Start() {\n  syscalls::open(p, 0);\n}\n"},
            row + row)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("lists dcfs/a.cc | Start 2 times", problems[0])

    FINDING_CODE = {"dcfs/a.cc": "void Serve() {\n  syscalls::open(p, 0);\n}\n"}

    def test_a_finding_row_with_its_owner_is_clean(self):
        for owner in ("Product", "Mechanization"):
            with self.subTest(owner=owner):
                self.assertEqual([], self.problems(
                    self.FINDING_CODE,
                    "finding | dcfs/a.cc:Serve | owner: %s | fds-only, "
                    "russ 2026-12-11\n" % owner))

    def test_a_finding_row_needs_a_known_owner_and_a_ruling(self):
        for row in ("finding | dcfs/a.cc:Serve | owner: Someone | why\n",
                    "finding | dcfs/a.cc:Serve | Product | why\n",
                    "finding | dcfs/a.cc:Serve | owner: Product\n",
                    "finding | dcfs/a.cc:Serve | owner: Product | \n",
                    "finding | dcfs/a.cc | owner: Product | why\n"):
            with self.subTest(row=row):
                problems = self.problems(self.FINDING_CODE, row)
                self.assertTrue(problems)
                self.assertIn("finding | PATH:FUNCTION | owner: Product|"
                              "Mechanization | ruling", problems[0])

    def test_a_finding_row_that_matches_no_call_is_refused(self):
        # A fix removes its rows: a finding row left behind fails.
        problems = self.problems(
            {"dcfs/a.cc": "void Serve() {}\n"},
            "finding | dcfs/a.cc:Serve | owner: Product | fds-only, "
            "russ 2026-12-11\n")
        self.assertEqual(1, len(problems), problems)
        self.assertIn("lists dcfs/a.cc | Serve, which calls no wrapper that "
                      "resolves a path", problems[0])

    def test_the_real_list_refuses_a_new_path_call(self):
        # The real headers and list: a function no row names, calling the
        # real wrappers, is reported (the list is no blanket pass).
        sources = []
        path = os.path.join(self.root, "src/dcfs/injected.cc")
        write(self.root, "src/dcfs/injected.cc",
              "void AfterMount() {\n"
              "  syscalls::stat(\"/\");\n"
              "  BackingOpenat(DirFd::Cwd(), \"x\", 0);\n"
              "}\n"
              # After the calls, so that they keep their line numbers.
              "#include \"bedrock/backing_syscalls.h\"\n")
        sources.append(("dcfs/injected.cc", path))
        problems = [p for p in repo_shape.fds_never_paths(REAL["root"],
                                                          sources)
                    if p.startswith("dcfs/injected.cc")]
        self.assertEqual(
            ["dcfs/injected.cc:2: AfterMount calls syscalls::stat",
             "dcfs/injected.cc:3: AfterMount calls BackingOpenat"],
            [p.split(", which")[0] for p in problems])


def main():
    rest = []
    for arg in sys.argv[1:]:
        if arg.startswith("anchor="):
            # Not realpath: the declared files are beside the anchor in the
            # runfiles, and its real path is the checkout.
            REAL["root"] = os.path.dirname(
                os.path.abspath(arg[len("anchor="):]))
        elif arg.startswith("settings_fixture="):
            REAL["settings_fixture"] = arg[len("settings_fixture="):]
        else:
            rest.append(arg)
    unittest.main(argv=[sys.argv[0]] + rest)


if __name__ == "__main__":
    main()
