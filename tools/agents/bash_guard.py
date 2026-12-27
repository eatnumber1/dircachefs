# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Runs the hook of .claude/settings.json for a session that has the old one.

The old hook starts this file with python3. It goes when every lane has the new
hook (F4110).
"""

import json
import os
import sys

_ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "../..")


def main() -> None:
    """Becomes the hook. Exit code 2 refuses the command."""
    try:
        with open(os.path.join(_ROOT, ".claude/settings.json"), "rb") as file:
            group = json.load(file)["hooks"]["PreToolUse"][0]
        hook = group["hooks"][0]["command"]
        if os.path.basename(__file__) in hook:
            raise ValueError("the hook of the main checkout is the old one")
        os.execv("/bin/sh", ["sh", "-c", hook])
    except Exception as error:  # Whatever it is, no rule would be in force.
        sys.exit(_refusal(error))


def _refusal(error: Exception) -> int:
    print(f"bash_guard: refused, since the hook failed: {error!r}",
          file=sys.stderr)
    return 2


if __name__ == "__main__":
    main()
