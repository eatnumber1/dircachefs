# The cache lives one hour: what a gap costs a Claude turn (2026-11-09)

By foreman-20 (Erlang), at Main's request (msg 224). The question came from
russ, 2026-11-09: "Considering each model-source caches its context, is pacing
per-message wise? Going really slowly will just mean less cache hits." The
script was `cache-gaps-2026-11-09.py` beside this note, deleted on 2026-12-27
with the rest of the Python; commit 8fbce5727 has it.

## What the provider documents

From the prompt-caching page, read 2026-11-09 (it redirects from
docs.claude.com to
<https://platform.claude.com/docs/en/build-with-claude/prompt-caching>):

- "By default, the cache has a 5-minute lifetime."
- "Anthropic also offers a 1-hour cache duration at additional cost", asked
  for with `{"cache_control": {"type": "ephemeral", "ttl": "1h"}}`, "at 2x the
  base input token price".
- "The cache is refreshed for no additional cost each time the cached content
  is used."
- Cache reads are 0.1 times the base input price (0.05 for some models, per
  the page's table footnote).

## What the transcripts show

1,186 transcripts of `~/.claude/projects/*lanes*`, 88,441 assistant messages.
The write share is cache creation over creation plus read, by the idle gap
before the message:

| gap | messages | write share |
|---|---|---|
| under 1 min | 77,988 | 1.2% |
| 1 to 5 min | 5,465 | 1.9% |
| 5 to 15 min | 3,497 | 1.4% |
| 15 to 60 min | 1,033 | 2.0% |
| 1 to 4 h | 377 | 92.6% |
| 4 to 12 h | 55 | 93.5% |
| over 12 h | 26 | 91.6% |

There is no step at five minutes: the turns request the one-hour entry. The
step is at one hour, and the bins hold the docs to it (no bin between 15 and
60 minutes shows a miss; the next one is all misses). Of the 458 gaps over an
hour, 3 were cheap, all at 1.0 h.

## Saltzer's sample

A turn of foreman-24 that wrote 4,066 tokens and read 294,519 looked like a
resume after 24 hours of deferral with the cache intact. It was the warm tail
of a burst. In that session's transcript (lane-32, bb3aacd5) the first message
after 14.7 h wrote 68,983 tokens and read 12,946, and after 9.1 h wrote 70,230
and read 12,946. The 12,946 read is the system prompt and tools, which every
session shares and keeps warm. The next messages of the burst read ~83,000 to
100,000. `STATE.turns.jsonl` keeps only the result line of each turn, so the
cold first call of a burst is not in it.

## What a cold resume costs

Messages after a gap over an hour wrote 91.6 M tokens in 458 resumes, 200,000
each on average. Priced at 2 for a write and 0.1 for a read (input-token
equivalents), that is 184 M of 2.1 B measured, about 9%, and one resume is
worth about 20 warm messages (0.4 M against 0.02 M).

## What follows: the lease

Spreading a coordinator's turns evenly over a slow pool makes each one a cold
resume. `foreman_session.py` therefore gives a turn admitted after a cold gap
a lease of `LEASE_SECONDS` (55 minutes: the documented hour, less a margin of
five minutes, because the cache cannot signal its expiry); turns inside it
ask admission `--turn warm`, which skips the burn check and never the ceiling
or the pace line, and a turn after it asks `--turn cold` and is costed at no
less than `COLD_RESUME_TOKENS` (70,000, about the
smallest cold resume measured: 68,983 and 70,230 tokens on foreman 24).
The lease is fixed: a warm turn does not extend it, though the cache is
refreshed on each use, so a busy coordinator is asked cold once an hour
where the cache is still warm (it costs it a burn check, not a refusal it
would not have had). The lease is written when the cold turn is admitted,
before it runs: a turn that never reaches the model leaves up to 55 minutes
of warm asks against a cache nobody wrote.
A coordinator is then admitted for a burst of turns and deferred for longer.

Not measured: foreman turns apart from interactive sessions (the sample is
every lane's transcripts), and a finer cut of the one-hour step (the 3 cheap
gaps over an hour were all 1.0 h; no bin is finer).
