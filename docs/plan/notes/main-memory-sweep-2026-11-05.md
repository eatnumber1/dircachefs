# Main's private-memory sweep: what is homed, what becomes a rule (F511)

Church, 2026-11-05. russ, 2026-11-05: 'Things like "clean-boot from just the
prompt" applies just the same to this foreman as any other. It applies to you
too.' A Main restarted from a clean clone plus `docs/plan/orchestrator.md`
must behave as the Main with its private memory does, so every feedback ruling
in Main's memory (55 files of type feedback in the memory directory of Main's
Claude project, the one for `~/Sources/dircachefs`) that binds Main or any
agent becomes a rule file with russ's words.

## Method

A free-route inventory (opencode `nvidia/z-ai/glm-5.3-flash`, read-only, run
`F510-inventory`, named before F511 was allocated; it served F511) matched
each memory file to a rule file, with path and line. Church checked that every
cited path and line exists, re-ran three of its "not found" searches
(PushNotification, `--allowedTools`, Ghibli: no rule mentions them), and read
the 15 files it marked not or partly homed. The other 40 are homed in a rule
file, `docs/philosophy.md` or `docs/plan/orchestrator.md`.

## To write as rule files

| Memory file | russ's words (date) | Home |
|---|---|---|
| descriptive-names-not-letters | "stop referring to it as D and K. Use descriptive names." (2026-10-30) | style |
| fix-own-repeated-mistakes-now | "Mistakes are fine, repeating the same mistake is not." (2026-10-25) | process |
| mechanism-is-not-outcome | "I thought the namespaces were supposed to prevent foremen from dirtying main." (2026-10-31) | process, beside report-only-observed |
| no-hurry-move-carefully | "move carefully ... There's no hurry. We've got no deadline." (2026-10-24) | process |
| no-trust-gate-bypass | "How is option 3 _not_ doing exactly what I told you not to do: automate the trust prompt?" (2026-10-28) | process |
| own-bazel-output-dirs | "you own the bazel output directories, meaning you can clean them at your discretion." (2026-10-25) | process |
| priority-tests-model-tooling | "I want to prioritize the tooling, and the tests." (2026-10-19) | process, beside order-of-work |
| push-notifications | "Yeah, that sounds good. Please do that." (2026-11-05, approving the criteria) | orchestrator |
| quiet-dashboard-updates | "you can stop updating me whenever the dashboard gets updated." (2026-10-18) | orchestrator |
| repo-shape-through-bazel | "Why do we need a fallback? Shouldn't these tests always run through bazel?" (2026-10-25) | style, beside everything-through-bazel |
| ask-freely-check-first (the half not homed) | "You should feel free to ask me questions without beauraucracy." (2026-10-27) | amend principle-settles-question |
| chain-edits-no-ask | "Go ahead and change the model chains. No need to ask me." (2026-10-24; Main's reading, 2026-11-05, below) | orchestrator |
| sub-orchestrators-are-foremen (the half not homed) | "Ghibli is for machines. Pick a theme, but not Ghibli" (2026-11-01) | amend sub-foremen |

## Owned elsewhere

- quota-is-the-bottleneck ("the week's quota is our real bottleneck",
  2026-11-01): row F351 (Lamport) adds this ruling's two other quotes to
  `spend-perishable-quota.md` as the free-first order and its expiring-pool
  exception; this sweep added the "real bottleneck" sentence to that row.

## Settled by Main from russ's words (2026-11-05)

chain-edits-no-ask: "No need to ask me" is about russ's approval, not about
review. Once the chains are repository config (cold-boot slice 4), an edit
is a reviewed, landed commit like any other change, and needs no ask to
russ; the local overlay holds only machine-specific values, also with no
ask. The rule file says so.

## For russ (one batch, through Main)

reconcile-principles-dont-trade (2026-10-30: "What prevented you from
suggesting that rule change yourself?"): home it as a general rule (when
principles collide, find a rule that serves both, then propose it), or is
the concrete ratchet (`nonreproducible-failure-ratchet.md`) enough? Sent to
Main on 2026-11-05; Main is asking russ.

## State

Inventory checked; rule files not written yet (they wait for the Max reset,
2026-11-06T08:00Z).
