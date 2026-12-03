# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""bash_guard under attack (plan step F798): a PreToolUse hook that crashes
exits 1, which Claude Code does not treat as a block, so the guard fails
open. No hook input, however malformed, may raise (gate_adversary.py)."""

import unittest

import bash_guard
import gate_adversary

ODD_COMMANDS = [
    ("lone single quote", "'"),
    ("lone double quote", '"'),
    ("unclosed command substitution", "echo $("),
    ("lone backtick", "`"),
    ("trailing backslash", "ls \\"),
    ("NUL byte", "ls \x00 -l"),
    ("only separators", "&& || ; |"),
    ("empty pipeline segment", "ls | | cat"),
    ("unclosed here-document", "cat <<EOF\nx"),
    ("unclosed subshell", "(ls"),
    ("bare redirection", ">"),
    ("lone assignment", "FOO="),
    ("wrapper with no command", "env"),
    ("shell -c with no script", "bash -c"),
    ("eval with nothing", "eval"),
    ("python with no script", "python3 -"),
    ("python -m with no module", "python3 -m"),
    ("very long word", "a" * 200_000),
    ("deeply nested eval", "eval " * 200 + "ls"),
    ("non-ASCII", "ls \u202e\u00e9\U0001f600"),
    ("newlines", "\n\n\n"),
]


class HookInputTest(unittest.TestCase):

    def decide(self, hook):
        return bash_guard.decide(hook, "/home/test/dircachefs", "/home/test",
                                 lambda path: False)

    def test_no_odd_command_raises(self):
        box = {"command": "ls"}

        def gate():
            self.decide({"tool_name": "Bash",
                         "tool_input": {"command": box["command"]}})
            return True

        mutations = [(name, lambda c=text: box.update(command=c))
                     for name, text in ODD_COMMANDS]
        gate_adversary.assert_fails_closed(
            self, gate, lambda: box.update(command="ls"), mutations,
            # Admitting (allowing) an odd command is fine; crashing is not.
            recognised=[name for name, _ in ODD_COMMANDS])

    def test_no_odd_value_in_any_field_raises(self):
        box = {"hook": {}}

        def gate():
            self.decide(box["hook"])
            return True

        fields = ("tool_name", "tool_input", "command", "cwd")
        mutations = []
        for field in fields:
            for name, value in gate_adversary.edge_values():
                hook = {"tool_name": "Bash", "tool_input": {"command": "ls"},
                        "cwd": "/home/test"}
                if field == "command":
                    hook["tool_input"] = {"command": value}
                else:
                    hook[field] = value
                mutations.append(("%s = %s" % (field, name),
                                  lambda h=hook: box.update(hook=h)))
        gate_adversary.assert_fails_closed(
            self, gate,
            lambda: box.update(hook={"tool_name": "Bash",
                                     "tool_input": {"command": "ls"}}),
            mutations, recognised=[name for name, _ in mutations])


if __name__ == "__main__":
    unittest.main()
