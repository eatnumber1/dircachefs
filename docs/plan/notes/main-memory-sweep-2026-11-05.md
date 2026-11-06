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
| descriptive-names-not-letters | "stop referring to it as D and K. Use descriptive names." (2026-10-30) | process |
| fix-own-repeated-mistakes-now | "Mistakes are fine, repeating the same mistake is not." (2026-10-25) | process |
| mechanism-is-not-outcome | "I thought the namespaces were supposed to prevent foremen from dirtying main." (2026-10-31) | process, beside report-only-observed |
| no-hurry-move-carefully | "move carefully ... There's no hurry. We've got no deadline." (2026-10-24) | process |
| no-trust-gate-bypass | "How is option 3 _not_ doing exactly what I told you not to do: automate the trust prompt?" (2026-10-28) | process |
| own-bazel-output-dirs | "you own the bazel output directories, meaning you can clean them at your discretion." (2026-10-25) | process |
| priority-tests-model-tooling | "I want to prioritize the tooling, and the tests." (2026-10-19) | process, beside order-of-work |
| push-notifications | "Yeah, that sounds good. Please do that." (2026-11-05, approving the criteria) | process |
| quiet-dashboard-updates | "you can stop updating me whenever the dashboard gets updated." (2026-10-18) | process |
| repo-shape-through-bazel | "Why do we need a fallback? Shouldn't these tests always run through bazel?" (2026-10-25) | style, beside everything-through-bazel |
| ask-freely-check-first (the half not homed) | "You should feel free to ask me questions without beauraucracy." (2026-10-27) | amend principle-settles-question |
| chain-edits-no-ask | "Go ahead and change the model chains. No need to ask me." (2026-10-24; Main's reading, 2026-11-05, below) | orchestrator |
| sub-orchestrators-are-foremen (the half not homed) | "Ghibli is for machines. Pick a theme, but not Ghibli" (2026-11-01) | new foreman-names |
| priorities-not-starts (written 2026-11-05, after the inventory) | "Ok" (2026-11-05, approving Main's fix) | process, beside routing-duty |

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

## Answered by russ (2026-11-05)

reconcile-principles-dont-trade: "Of course, the agent can always propose a
rule change. But pros, cons will help judge if that's the right
recommendation." Then, on a first draft that made it a rule with two
"never" clauses: "I think you're being too restrictive. This doesn't sound
right for our project." So it is one sentence of guidance, no rule and no
check, in `docs/philosophy.md`, "Real computer science, from first
principles".

## Second inventory (2026-11-06)

A second free-route inventory (Gemini `gemini-3.8-flash-high`, read-only) over
the memory files found 19 that bind an agent and are not homed in a rule file.
Church read each. Eleven are rows above (it judged own-bazel-output-dirs and
chain-edits-no-ask not binding; the table keeps them). priorities-not-starts
was new and is added above. quota-is-the-bottleneck is F351's and
reconcile-principles-dont-trade was answered by russ (both above). The other
five are homed elsewhere: argue-from-cs-not-convention and
closure-over-all-software in `docs/philosophy.md` ("Real computer science",
"Closure, not sampling"), delete-process-first there too ("Verify the product,
keep the process small"), reviews-must-not-sample in F527's design note and
rules-get-reviewed in the rules-review rule (F517), both in review.

## State

Rule files written on branch `rules-sweep`, 2026-11-06, for every row of the
table, own-bazel-output-dirs as `bazel-output-bases`; they go through the
rules reviewer before they land.
