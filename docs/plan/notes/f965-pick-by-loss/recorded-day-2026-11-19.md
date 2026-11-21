# F965: dispatches by pool on 2026-11-19 (UTC)

The F965 worker (GPT-6.1 Sol through foreman, the first commits of
branch `f965-zero-window-end2`) counted the dispatch ledger's rows of
2026-11-19 UTC by the pool each row was attributed to then. The question
was how many mechanical dispatches drew a paced pool while a zero-window
slot was free. The table is the worker's report, not a capture: its
query was not recorded. Its rows total 481, every row of that day, the
orchestrator's 14 among them; the ledger's own counts are captured in
`captures/recorded-day-2026-11-19-counts.log`:

```capture=docs/plan/notes/f965-pick-by-loss/captures/recorded-day-2026-11-19-counts.log
rows:
481
```

```capture=docs/plan/notes/f965-pick-by-loss/captures/recorded-day-2026-11-19-counts.log
by task class:
    467 (none)
     14 orchestrator
```

| Original pool attribution | Recorded dispatches |
|---|---:|
| Claude week | 413 |
| Gemini week | 10 |
| agy Claude/GPT week | 1 |
| Unpooled: MiniMax | 17 |
| Unpooled: OpenCode | 19 |
| Unpooled: OpenAI | 9 |
| Unpooled: yubaba | 8 |
| Unpooled: nvidia | 3 |
| Unpooled: Cloudflare | 1 |

That count is unknown, not zero. None of the 467 rows of agents other
than the orchestrator (481 less its 14) records a task class, so the
mechanical dispatches cannot be told apart. The ledger keeps no
occupancy intervals, so which zero-window slots were free is unknown,
and the candidates' facts and admission's state at each pick are not
kept, so the day cannot be replayed before and after the fix. The OpenAI
rows were unpooled then; this branch maps them to the ChatGPT Plus week.
