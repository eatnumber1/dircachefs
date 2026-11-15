# F978: Main's transcript read from a saved offset

Row `docs/plan/followups/F978.tsv`; the behaviour is in
`tools/agents/README.md` (admission, `measure`). The captures are in
`f978-main-transcript-offsets/captures/`, each made by a capture helper
(the command, working directory, exit status and date are in its header).

| Capture | What it shows |
|---|---|
| `offsets-red.txt`, `offsets-green.txt` | the tests of a saved offset fail, then pass |
| `transcript-inversions.log` | how far back a Claude Code transcript's timestamps step, line to line |

`transcript-inversions.log` measured the Claude Code transcripts of the
session that wrote this change (Erlang's, three files), not Main's: the
largest step back is 262.36 s, which the bisection's hour of slack covers.
The script it ran, kept here since the capture names a scratch path:

```python
"""F978: the largest backward step of the timestamps, line to line, in each
Claude Code transcript given (message 482, item 3). Prints per file: lines
with a timestamp, inversions, the largest step back in seconds."""
import datetime
import json
import sys

worst_all = 0.0
for path in sys.argv[1:]:
    last = None
    count = inversions = 0
    worst = 0.0
    with open(path, "rb") as stream:
        for line in stream:
            try:
                event = json.loads(line)
            except ValueError:
                continue
            stamp = event.get("timestamp") if isinstance(event, dict) else None
            if not isinstance(stamp, str):
                continue
            when = datetime.datetime.fromisoformat(stamp.replace("Z", "+00:00"))
            count += 1
            if last is not None and when < last:
                inversions += 1
                worst = max(worst, (last - when).total_seconds())
            last = max(last, when) if last is not None else when
    worst_all = max(worst_all, worst)
    print("%s lines=%d inversions=%d worst_back_s=%.3f"
          % (path.rsplit("/", 1)[-1], count, inversions, worst))
print("worst over all files: %.3f s" % worst_all)
```
