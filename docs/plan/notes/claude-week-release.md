# Two Claude week charges released by hand (2026-11-23)

On 2026-11-23 admission accounted 94.41% of the Claude week, a meter of
82% and 12.41 points reserved. Two of the three reservations held there
were leaks: completed jobs whose charge named a window ending
2027-11-20T08:00:00Z, which no meter reading will ever cover. This note
records their release by hand.

## Cause

The Claude week reading at 2026-11-20T08:01:01Z, just after the week's
reset, named its next reset a year away, the stale panel of row F1149
(its year rolled forward by `tools/agents/dashboard_lanes.py`); the
readings before and after it name 2026-11-20 and 2026-11-27:

```capture=docs/plan/notes/claude-week-release/captures/bad_reading.log
{"pool": "Claude week", "resets": "2026-11-20T08:00:00Z", "used_pct": 90, "when": "2026-11-20T07:56:58Z"}
{"pool": "Claude week", "resets": "2027-11-20T08:00:00Z", "used_pct": 91, "when": "2026-11-20T08:01:01Z"}
{"pool": "Claude week", "resets": "2026-11-27T08:00:00Z", "used_pct": 2, "when": "2026-11-20T11:18:41Z"}
```

The two reservations made in the twenty minutes after it, owned by
hopper and hamming, took its window. A completed charge is released by a
same-window reading that covers its lag bound
(`tools/agents/admission_reservations.py:Ledger.reconcile`), so both
would be held until 2027-11-20, while their jobs ran inside the week the
meter now counts: 8.05 points counted twice. Row F1149, landed, refuses
such a reading now; it does not release a charge already made from one.
`admission.py reservation-failed` cannot release them either:
`Ledger.fail` removes only an uncompleted reservation. Neither was a leak
of row F1226's cause (a refusal after the check), which leaves an
uncompleted reservation; the ledger held no uncompleted reservation:
each of the four in `captures/ledger_before_summary.log`, below, has a
`completed_at`.

## The release

russ's words, relayed by Main on 2026-11-22 and recorded in row F1149:
"Hand release now. No code fix unless it reoccurs". No row is filed for
a fix: a far-future window charge appearing again is the trigger to tell
Main (Main's, 2026-11-22, row F1149, not russ's words).

The two entries were removed in one
`admission_reservations.transaction`, under the ledger's lock, by a
one-off script kept outside the repository, which refuses unless each
key is a completed reservation whose only charge is on the Claude week
with that window end. The fence below is its source text, not a
capture: check it against the sha256 recorded in `captures/scripts.log`,
which also records its last change, 07:54:02Z, before its run:

```python
"""Remove exactly two completed Claude week reservations, under the lock.

usage: python3 -I release.py LANE LEDGER KEY...
Refuses unless each key is a completed reservation whose only charge is
on "Claude week" with window_end 2027-11-20T08:00:00Z.
"""
import sys

LANE, LEDGER, KEYS = sys.argv[1], sys.argv[2], sys.argv[3:]
sys.path.insert(0, LANE + "/tools/agents")
import admission_reservations  # noqa: E402

with admission_reservations.transaction(LEDGER) as ledger:
    held = ledger.body["reservations"]
    for key in KEYS:
        entry = held[key]
        if (not entry.get("completed_at") or set(entry["charges"])
                != {"Claude week"}
                or entry["charges"]["Claude week"]["window_end"]
                != "2027-11-20T08:00:00Z"):
            raise SystemExit("refused: %s is not the leak described" % key)
    for key in KEYS:
        points = held[key]["charges"]["Claude week"]["points"]
        del held[key]
        print("removed %s (%s, %r points)" % (key, "Claude week", points))
    print("left: %s" % sorted(held))
```

Its run:

```capture=docs/plan/notes/claude-week-release/captures/release.log
removed ab89dec97b1a01d4822639223df6fd44 (Claude week, 4.024336543604188 points)
removed 6e27716ff729e3257cc37d03e7c5f9c5 (Claude week, 4.024336543604188 points)
left: ['184fd87a922f22ca0a172fef1c01a4f7', 'f2dc5157b4d452c52548690b6a0f2b43']
```

The ledger and `admission.py reservation-report` were captured before
and after, whole, in `~/.cache/dcfs/claude-week-release-2026-11-23/`
(each about 3.5 MB, the breach records nearly all of it), outside the
repository. The captures committed here summarize each with the script
below, which prints the whole capture's own header lines, the sha256 of
its body, the size of each key and every reservation whole (source text,
not a capture: check it against its sha256 in `captures/scripts.log`):

```python
"""Summarize a capture of the reservation ledger or of reservation-report.

usage: python3 -I summary.py CAPTURE
Prints the capture's own header lines, the sha256 of its body (after its
'---' line), the size of each top-level key, every reservation whole, and
the Claude week's meter and accounted points where present.
"""
import hashlib
import json
import sys

header, text = open(sys.argv[1], encoding="utf-8").read().split("\n---\n", 1)
for line in header.splitlines():
    print("capture " + line)
body = json.loads(text)
print("body sha256: " + hashlib.sha256(text.encode()).hexdigest())
for key, value in sorted(body.items()):
    print("%s: %d bytes of JSON" % (key, len(json.dumps(value))))
for key, entry in sorted(body["reservations"].items()):
    print("reservation %s: %s" % (key, json.dumps(entry, sort_keys=True)))
if "accounted_points" in body:
    print("Claude week accounted: %s" % body["accounted_points"]["Claude week"])
    print("Claude week meter: %s" % body["meters"]["Claude week"]["used_pct"])
```

and compare them, before and after, with this one (source text, checked
the same way):

```python
"""Compare two captures of the ledger (or of reservation-report) with KEYs
removed from the first's reservations.

usage: python3 -I compare.py BEFORE AFTER KEY...
For each top-level key prints the sha256 of its canonical JSON before and
after and whether they are equal. A report's breaches carry
fields stamped at the report's own time, current_age_seconds always and
seen on an event whose reservation is held (Ledger.reconcile, which the
report runs in memory), so where they differ they are compared again
without those two, and how many of each differ is printed.
accounted_points is printed whole, before and after. Exits 1 if anything
else differs.
"""
import hashlib
import json
import sys


def body(path):
    return json.loads(open(path, encoding="utf-8").read().split(
        "\n---\n", 1)[1])


def digest(value):
    return hashlib.sha256(json.dumps(
        value, sort_keys=True).encode()).hexdigest()


before, after = body(sys.argv[1]), body(sys.argv[2])
for key in sys.argv[3:]:
    del before["reservations"][key]
bad = 0
for key in sorted(set(before) | set(after)):
    old, new = before.get(key), after.get(key)
    same = digest(old) == digest(new)
    print("%s: %s %s %s" % (key, digest(old)[:16], digest(new)[:16],
                            "equal" if same else "differs"))
    if same:
        continue
    if key == "accounted_points":
        print("  before: %s" % json.dumps(old, sort_keys=True))
        print("  after:  %s" % json.dumps(new, sort_keys=True))
    elif key == "breaches" and isinstance(old, list) and len(old) == len(new):
        stamped = ("current_age_seconds", "seen")
        for field in stamped:
            print("  %s differs on %d of %d breaches" % (
                field, sum(a.get(field) != b.get(field)
                           for a, b in zip(old, new)), len(old)))
        strip = [[{k: v for k, v in e.items() if k not in stamped}
                  for e in side] for side in (old, new)]
        same = digest(strip[0]) == digest(strip[1])
        print("  without them: %s" % ("equal" if same else "differs"))
        bad += not same
    else:
        bad += 1
print("differences beyond the removed keys: %d" % bad)
sys.exit(1 if bad else 0)
```

The release script as it ran (its last change is before its run), and
the summary and comparison scripts as hashed at 08:00:54Z:

```capture=docs/plan/notes/claude-week-release/captures/scripts.log
d24aac33bf2a6fd95a3d8a9c2fc7934a53b73c20d04a30e47403148729e13208  /tmp/erlang_release/release.py
b804081d397b2e38ecfc6b1e60d233718a3f70a978a78e13b78363f6f287a255  /tmp/erlang_release2/summary.py
87293946f55d527b8bf82763ebedfd9bdf3b5e2ed0dfd9bd8afcb385cd1287d3  /tmp/erlang_release2/compare.py
2026-11-23 07:54:02.078323285 +0000 /tmp/erlang_release/release.py
```

The ledger, the report, the release, the ledger and the report were
captured one after another, in that order, each dated by its capture
wrapper when its command had ended, so the two after the release are
dated in its second. The ledger before held the two:

```capture=docs/plan/notes/claude-week-release/captures/ledger_before_summary.log
capture command: cat /home/russ/.cache/dcfs/admission_reservations.json
capture cwd: /home/russ/Sources/dircachefs/lanes/lane-180
capture code: c818dea7d, tree c86e5ac9bd15
capture exit: 0
capture date: 2026-11-23T07:54:09Z
```

```capture=docs/plan/notes/claude-week-release/captures/ledger_before_summary.log
reservation 184fd87a922f22ca0a172fef1c01a4f7: {"charges": {"ChatGPT Plus week": {"points": 3.2040106112901845, "window_end": "2026-11-25T18:55:02Z"}}, "completed_at": "2026-11-18T18:58:15.562759+00:00", "cost_sources": {"ChatGPT Plus five-hour": {"job_kind": "turn/cold", "kind": "measured maximum", "observed_at": "2026-11-13T21:04:27.995000+00:00", "points": 20.507589984350545, "pool": "ChatGPT Plus five-hour", "read_at": "2026-11-18T18:55:38+00:00", "service_seconds": 990.4539999961853, "source": "foreman-23 turn at 2026-11-13T20:47:57.541000+00:00; 4.27915e-06 points a read over 4 intervals"}, "ChatGPT Plus week": {"job_kind": "turn/cold", "kind": "measured maximum", "observed_at": "2026-11-13T21:04:27.995000+00:00", "points": 3.2040106112901845, "pool": "ChatGPT Plus week", "read_at": "2026-11-18T18:55:38+00:00", "service_seconds": 990.4539999961853, "source": "foreman-23 turn at 2026-11-13T20:47:57.541000+00:00; 6.68554e-07 points a read over 8 intervals"}}, "created_at": "2026-11-18T18:55:47.757992+00:00", "owner": "kleinrock", "provider": "openai"}
reservation 6e27716ff729e3257cc37d03e7c5f9c5: {"charges": {"Claude week": {"points": 4.024336543604188, "window_end": "2027-11-20T08:00:00Z"}}, "completed_at": "2026-11-20T08:15:04.279558+00:00", "cost_sources": {"Claude week": {"job_kind": "turn/cold", "kind": "measured maximum", "observed_at": "2026-11-15T07:01:40.656000+00:00", "points": 4.024336543604188, "pool": "Claude week", "read_at": "2026-11-20T08:14:14+00:00", "service_seconds": 34651.080000162125, "source": "foreman-20 turn at 2026-11-15T05:02:22.181000+00:00; 5.06456e-08 points a read over 952 intervals"}}, "created_at": "2026-11-20T08:14:40.061697+00:00", "owner": "hamming", "provider": "claude"}
reservation ab89dec97b1a01d4822639223df6fd44: {"charges": {"Claude week": {"points": 4.024336543604188, "window_end": "2027-11-20T08:00:00Z"}}, "completed_at": "2026-11-20T08:31:20.582667+00:00", "cost_sources": {"Claude week": {"job_kind": "turn/cold", "kind": "measured maximum", "observed_at": "2026-11-15T07:01:40.656000+00:00", "points": 4.024336543604188, "pool": "Claude week", "read_at": "2026-11-20T08:07:36+00:00", "service_seconds": 34651.080000162125, "source": "foreman-20 turn at 2026-11-15T05:02:22.181000+00:00; 5.06456e-08 points a read over 952 intervals"}}, "created_at": "2026-11-20T08:07:56.843371+00:00", "owner": "hopper", "provider": "claude"}
reservation f2dc5157b4d452c52548690b6a0f2b43: {"charges": {"Claude week": {"points": 4.363793080680318, "window_end": "2026-11-27T08:00:00Z"}}, "completed_at": "2026-11-23T07:40:58.645141+00:00", "cost_sources": {"Claude week": {"job_kind": "turn/cold", "kind": "measured maximum", "observed_at": "2026-11-16T14:06:40.563000+00:00", "points": 4.363793080680318, "pool": "Claude week", "read_at": "2026-11-23T07:39:14+00:00", "service_seconds": 34651.080000162125, "source": "foreman-14 turn at 2026-11-16T08:48:21.077000+00:00; 6.07069e-08 points a read over 1410 intervals"}}, "created_at": "2026-11-23T07:40:34.131124+00:00", "owner": "hamming", "provider": "claude"}
```

and admission accounted, by a report read a second later:

```capture=docs/plan/notes/claude-week-release/captures/report_before_summary.log
capture command: python3 -I tools/agents/admission.py reservation-report
capture cwd: /home/russ/Sources/dircachefs/lanes/lane-180
capture code: c818dea7d, tree c86e5ac9bd15
capture exit: 0
capture date: 2026-11-23T07:54:10Z
```

```capture=docs/plan/notes/claude-week-release/captures/report_before_summary.log
Claude week accounted: 94.4124661678887
Claude week meter: 82
```

After the release the ledger holds neither:

```capture=docs/plan/notes/claude-week-release/captures/ledger_after_summary.log
capture command: cat /home/russ/.cache/dcfs/admission_reservations.json
capture cwd: /home/russ/Sources/dircachefs/lanes/lane-180
capture code: c818dea7d, tree c86e5ac9bd15
capture exit: 0
capture date: 2026-11-23T07:54:11Z
```

```capture=docs/plan/notes/claude-week-release/captures/ledger_after_summary.log
reservation 184fd87a922f22ca0a172fef1c01a4f7: {"charges": {"ChatGPT Plus week": {"points": 3.2040106112901845, "window_end": "2026-11-25T18:55:02Z"}}, "completed_at": "2026-11-18T18:58:15.562759+00:00", "cost_sources": {"ChatGPT Plus five-hour": {"job_kind": "turn/cold", "kind": "measured maximum", "observed_at": "2026-11-13T21:04:27.995000+00:00", "points": 20.507589984350545, "pool": "ChatGPT Plus five-hour", "read_at": "2026-11-18T18:55:38+00:00", "service_seconds": 990.4539999961853, "source": "foreman-23 turn at 2026-11-13T20:47:57.541000+00:00; 4.27915e-06 points a read over 4 intervals"}, "ChatGPT Plus week": {"job_kind": "turn/cold", "kind": "measured maximum", "observed_at": "2026-11-13T21:04:27.995000+00:00", "points": 3.2040106112901845, "pool": "ChatGPT Plus week", "read_at": "2026-11-18T18:55:38+00:00", "service_seconds": 990.4539999961853, "source": "foreman-23 turn at 2026-11-13T20:47:57.541000+00:00; 6.68554e-07 points a read over 8 intervals"}}, "created_at": "2026-11-18T18:55:47.757992+00:00", "owner": "kleinrock", "provider": "openai"}
reservation f2dc5157b4d452c52548690b6a0f2b43: {"charges": {"Claude week": {"points": 4.363793080680318, "window_end": "2026-11-27T08:00:00Z"}}, "completed_at": "2026-11-23T07:40:58.645141+00:00", "cost_sources": {"Claude week": {"job_kind": "turn/cold", "kind": "measured maximum", "observed_at": "2026-11-16T14:06:40.563000+00:00", "points": 4.363793080680318, "pool": "Claude week", "read_at": "2026-11-23T07:39:14+00:00", "service_seconds": 34651.080000162125, "source": "foreman-14 turn at 2026-11-16T08:48:21.077000+00:00; 6.07069e-08 points a read over 1410 intervals"}}, "created_at": "2026-11-23T07:40:34.131124+00:00", "owner": "hamming", "provider": "claude"}
```

```capture=docs/plan/notes/claude-week-release/captures/report_after_summary.log
capture command: python3 -I tools/agents/admission.py reservation-report
capture cwd: /home/russ/Sources/dircachefs/lanes/lane-180
capture code: c818dea7d, tree c86e5ac9bd15
capture exit: 0
capture date: 2026-11-23T07:54:11Z
```

```capture=docs/plan/notes/claude-week-release/captures/report_after_summary.log
Claude week accounted: 86.36379308068032
Claude week meter: 82
```

With the two keys removed from the ledger before, every key of the
ledger is the same after:

```capture=docs/plan/notes/claude-week-release/captures/compare_ledger.log
breaches: 15254779a403bfc9 15254779a403bfc9 equal
meters: aef0e863353c2718 aef0e863353c2718 equal
reservations: 2d0b4a4522c0ba1a 2d0b4a4522c0ba1a equal
version: 6b86b273ff34fce1 6b86b273ff34fce1 equal
differences beyond the removed keys: 0
```

The report's breaches differ only in `current_age_seconds` and `seen`;
without those two fields they are equal:

```capture=docs/plan/notes/claude-week-release/captures/compare_report.log
breaches: 6f89d6ed7b95a931 f5854220aec8c84d differs
  current_age_seconds differs on 8212 of 8212 breaches
  seen differs on 5 of 8212 breaches
  without them: equal
meters: aef0e863353c2718 aef0e863353c2718 equal
provider_coverage: 06f0ce347185bdee 06f0ce347185bdee equal
reservations: 2d0b4a4522c0ba1a 2d0b4a4522c0ba1a equal
version: 6b86b273ff34fce1 6b86b273ff34fce1 equal
differences beyond the removed keys: 0
```

The Claude week accounts 86.36%: the meter's 82% and the 4.36 points of
f2dc5157b4d452c52548690b6a0f2b43, a job completed at 07:40:58Z (its
`completed_at` above). The latest Claude week reading before the release
was at 07:38:44Z:

```capture=docs/plan/notes/claude-week-release/captures/latest_reading.log
{"pool": "Claude week", "resets": "2026-11-27T08:00:00Z", "used_pct": 82, "when": "2026-11-23T07:38:44Z"}
```

so the first reading that covers it releases it.
