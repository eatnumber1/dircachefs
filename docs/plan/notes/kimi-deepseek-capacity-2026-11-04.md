# Kimi K3 and DeepSeek V4 Pro: capacity beyond Go Plus (2026-11-04)

Research by a Yubaba qwen job for russ's question of 2026-11-04 ("which gets us
more, Kimi or DeepSeek, most cost effectively"), written up by foreman-11
(Lamport) from the job's output. Vendor pages were read on 2026-11-03 by the
job.

Researched by: yubaba/qwen3.8-27b
Fact-checked by: max/claude-haiku-5-5

## Scope

**Vendor pages were read on 2026-11-03; Ollama's and ClinePass's were read
again on 2026-11-04.** Every fact is cited with its
URL. Where a page could not be read or a number is not published, that is stated
explicitly rather than guessed. Data privacy is deliberately NOT weighed (out of
scope). Per-token plans are excluded except DeepSeek's own prepaid credit, kept
only as the last-resort reference floor.

## 1. Summary

russ is already on OpenCode Go Plus (russ, 2026-11-04: "I'm already on Go
Plus"), so there is nothing to buy there. The binding limit is Go Plus's own
monthly cap, which russ says is spent until 2026-11-24 (his statement, not a
web fact). The question is the cheapest capacity beyond that cap for Kimi K3
and DeepSeek V4 Pro.

What the Go Plus cap carries each month:
- Go Plus costs $40/mo (https://opencode.ai/go, read 2026-11-03)
- Its quota is $60/mo for K3 and $60/mo for V4 Pro, each its own pool
  (https://opencode.ai/go, read 2026-11-03)
- UNVERIFIED (assumed workload): 15.4 K3 reviews plus 124 V4 Pro reviews, 139.4
  deciding reviews a month in all (section 3.1)

Additional capacity, in order of deciding reviews per extra dollar (section 4):
- Ollama Cloud Pro, $20/mo for $60 of credits, spent at per-token rates
  (https://ollama.com/pricing, read 2026-11-04), is the best verified extra.
  Its V4 Pro review figure is UNVERIFIED (assumed workload), see section 4.
- DeepSeek prepaid credit has no subscription and costs the review price
  itself (https://api-docs.deepseek.com/quick_start/pricing/, read
  2026-11-03).
- ClinePass, $9.99/mo (https://docs.cline.bot/getting-started/clinepass, read
  2026-11-04), publishes no dollar quota, so it cannot be ranked until its
  dashboard quota is read; section 4 gives its break-even.

Every other candidate fails the exact-model test or is per-token with no plan
(section 3.6). Whatever is added, Kimi K3 and DeepSeek V4 Pro get a blind
whole-diff screen on the rebuilt harness before they carry deciding reviews
alone.

## 2. Facts by vendor

- **OpenCode Go** (https://opencode.ai/go, read 2026-11-03): Price/mo: $10;
  Flat vs per-token: Flat sub, per-model $ quota; Quota & window (reset): K3
  $15/mo, V4 Pro $15/mo; 5-hr = 20% / weekly = 50% / monthly = 100% of monthly
  (https://opencode.ai/v2/docs/console/go/, read 2026-11-03); Exact model IDs:
  `kimi-k3`, `deepseek-v4-pro`; Agent backend: OpenCode provider "OpenCode Go"
  via /connect, model `opencode-go/<id>`; raw base
  `opencode.ai/inference/go/openai/v1/chat/completions`
  (https://opencode.ai/v2/docs/console/go/, read 2026-11-03)
- **OpenCode Go Plus** (https://opencode.ai/go, read 2026-11-03): Price/mo:
  $40; Flat vs per-token: Flat sub, per-model $ quota; Quota & window (reset):
  K3 $60/mo, V4 Pro $60/mo; 5-hr = 20% / weekly = 50% / monthly = 100%
  (https://opencode.ai/v2/docs/console/go/, read 2026-11-03); Exact model IDs:
  `kimi-k3`, `deepseek-v4-pro`; Agent backend: same as Go
- **ClinePass** (https://docs.cline.bot/getting-started/clinepass, read
  2026-11-03): Price/mo: $9.99; Flat vs per-token: Flat sub, quota **not
  published in $**; Quota & window (reset): "2-5x the API rate"; 5-hr rolling /
  weekly (calendar) / monthly (calendar)
  (https://docs.cline.bot/getting-started/clinepass, read 2026-11-03); ~Deciding
  reviews/mo: **not convertible** (2-5x claim); Exact model IDs:
  `cline-pass/kimi-k3`, `cline-pass/deepseek-v4-pro`; Agent backend:
  OpenAI-compatible `api.cline.bot/api/v1/chat/completions` + header
  `X-Response-Format: openai` + API key
  (https://docs.cline.bot/getting-started/clinepass, read 2026-11-03)
- **Kimi membership (partial - K3 only)
  (https://www.kimi.ai/resources/kimi-k3-pricing, read 2026-11-03)**: Price/mo:
  $19 / $39 / $99 / $199 (annual-effective $15 / $31 / $79 / $159); Flat vs
  per-token: Flat sub; Quota & window (reset): quota in credits (no token
  figure); rolling 5-hr window (weekly removed for new members) + monthly total
  (https://www.kimi.com/code/docs/en/kimi-code/membership, read 2026-11-03);
  ~Deciding reviews/mo: **not convertible**; Exact model IDs: K3 only (no V4
  Pro); Agent backend: -
- **DeepSeek prepaid (last resort - V4 Pro only)
  (https://api-docs.deepseek.com/quick_start/pricing/, read 2026-11-03)**:
  Price/mo: pay-as-you-go top-up (no subscription); Flat vs per-token:
  **per-token**; Quota & window (reset): no quota window; concurrency 500
  (https://api-docs.deepseek.com/quick_start/pricing/, read 2026-11-03);
  ~Deciding reviews/mo: 1.0x (no markup); Exact model IDs: `deepseek-v4-pro`
  only (no K3); Agent backend: `api.deepseek.com` (+ `/anthropic`)
  (https://api-docs.deepseek.com/quick_start/pricing/, read 2026-11-03)

## 3. Paragraphs

### 3.1 Deciding-review model (the arithmetic)

Per deciding review (ASSUMED, UNVERIFIED: the maintainer's estimate, 'about 300k
tokens and 4M cache-heavy context', not measured) = **150k output + 150k fresh
input + 4M cached context** (the 4M is cumulative across the review's agentic
turns, each turn within the 1M
window). Token prices per 1M are identical across ClinePass
reference pricing, and DeepSeek's own page:

- **Kimi K3**: Input: $3.00; Cached read: $0.30; Output: $15.00; Source:
  https://docs.cline.bot/getting-started/clinepass, read 2026-11-03
- **DeepSeek V4 Pro (off-peak)**: Input: $0.66; Cached read: $0.022; Output:
  $1.98; Source: https://docs.cline.bot/getting-started/clinepass (ref.
  https://api-docs.deepseek.com/quick_start/pricing/), read 2026-11-03
- **DeepSeek V4 Pro (peak)**: Input: $1.32; Cached read: $0.044; Output: $3.96;
  Source: https://api-docs.deepseek.com/quick_start/pricing/, read 2026-11-03

Peak hours = **01:00-04:00 & 06:00-10:00 UTC, Mon-Fri**; all other hours are
off-peak (https://api-docs.deepseek.com/quick_start/pricing/, read 2026-11-03).

Cost per deciding review:
- UNVERIFIED (assumed workload): **K3** = 150kx$15.00/1M + 150kx$3.00/1M +
  4Mx$0.30/1M = $2.25 + $0.45 + $1.20 = **$3.90**
- UNVERIFIED (assumed workload): **V4 Pro off-peak** = 150kx$1.98/1M +
  150kx$0.66/1M + 4Mx$0.022/1M = $0.297 + $0.099 + $0.088 = **$0.484**
- UNVERIFIED (assumed workload): **V4 Pro peak** = 150kx$3.96/1M + 150kx$1.32/1M
  + 4Mx$0.044/1M = $0.594 + $0.198 + $0.176 = **$0.968**

Reviews/mo (using off-peak V4 Pro):
- UNVERIFIED (assumed workload): **Go Plus** = $60/$3.90 = 15.4 K3 + $60/$0.484
  = 124 V4 Pro = 139.4 -> 139.4 / $40 = **3.48 reviews/$**
- UNVERIFIED (assumed workload): **Go** = $15/$3.90 = 3.8 K3 + $15/$0.484 = 31
  V4 Pro = 34.8 -> 34.8 / $10 = **3.48 reviews/$** (tie; Go Plus = 4x ceiling)

Usage-value/$ (reference-$ of monthly quota / price), inputs cited:
- Go is $10/mo with $15/mo for each of two models (https://opencode.ai/go,
  read 2026-11-03)
- Go Plus is $40/mo with $60/mo for each of two models (https://opencode.ai/go,
  read 2026-11-03)
- COMPUTED: Go = ($15 + $15) / $10 = **3.0x**
- COMPUTED: Go Plus = ($60 + $60) / $40 = **3.0x**

### 3.2 OpenCode Go / Go Plus

Go is $10/mo and Go Plus is $40/mo (https://opencode.ai/go, read 2026-11-03).
Both are flat subscriptions with a **per-model monthly dollar quota**: Kimi K3
is $15/mo on Go and $60/mo on Go Plus; DeepSeek V4 Pro is likewise $15/mo on Go
and $60/mo on Go Plus (https://opencode.ai/go, read 2026-11-03). The quota is
enforced across three reset windows - 5-hour = 20%, weekly = 50%, monthly = 100%
of the monthly allowance (https://opencode.ai/v2/docs/console/go/, read
2026-11-03). It is agent-usable: in OpenCode, connect the "OpenCode Go" provider
via /connect and use models `opencode-go/kimi-k3` and
`opencode-go/deepseek-v4-pro`; the raw OpenAI-compatible base for other agents
is `opencode.ai/inference/go/openai/v1/chat/completions`
(https://opencode.ai/v2/docs/console/go/, read 2026-11-03). Setup note (not a
privacy weigh-in): DeepSeek V4 Pro on Go requires Settings > Privacy > Regions =
Global (the default is Europe & US only)
(https://opencode.ai/v2/docs/console/go/, read 2026-11-03). The page also states
you can "Add credit to your balance and turn on Extra Usage" and "cancel any
time" (https://opencode.ai/go, read 2026-11-03).

Converting the quota to deciding reviews (workload in 3.1):
- UNVERIFIED (assumed workload): Go = 3.8 K3 + 31 V4 Pro = 34.8 reviews/mo
- UNVERIFIED (assumed workload): Go Plus = 15.4 K3 + 124 V4 Pro = 139.4
  reviews/mo; both = 3.48 reviews/$

### 3.3 ClinePass

ClinePass is $9.99/mo and is a flat subscription that gives "2-5x the API rate
limits of standard access" (https://docs.cline.bot/getting-started/clinepass,
read 2026-11-03). It serves both exact models - `cline-pass/kimi-k3` and
`cline-pass/deepseek-v4-pro` - plus other open models
(https://docs.cline.bot/getting-started/clinepass, read 2026-11-03). Usage is
measured against three limits - a 5-hour rolling window, a calendar week, and a
calendar month - but **no dollar quota is published**; the docs only say "2-5x
quota compares to paying standard api rate" and point to the dashboard for
current usage (https://docs.cline.bot/getting-started/clinepass, read
2026-11-03). Because the quota is not stated in dollars, the deciding-review
count is **not convertible** from the published data. It is agent-usable outside
Cline via the OpenAI-compatible API: base
`api.cline.bot/api/v1/chat/completions`, header
`X-Response-Format: openai`, and `Authorization: Bearer <API key>` from
app.cline.bot
(https://docs.cline.bot/getting-started/clinepass, read 2026-11-03). Its
reference per-1M pricing matches Go/DeepSeek (K3 $3.00/$0.30/$15.00; V4 Pro
off-peak $0.66/$0.022/$1.98) (https://docs.cline.bot/getting-started/clinepass,
read 2026-11-03).
- UNVERIFIED (assumed workload): so the same $3.90 / $0.484 per-review costs
  apply
The break-even against the paid alternatives is worked out in section 4.

### 3.4 Kimi membership (partial - K3 only)

Kimi's membership serves **Kimi K3 only, not DeepSeek V4 Pro**, so it fails the
exact-both-models test and is not a viable standalone candidate
(https://www.kimi.ai/resources/kimi-k3-pricing, read 2026-11-03). Tiers (monthly
/ annual-effective per month): Plus $19 / $15, Pro $39 / $31, Max $99 / $79,
Ultra $199 / $159 (https://www.kimi.ai/resources/kimi-k3-pricing, read
2026-11-03). K3 access starts at Plus+; K3 with the 1M context window: the
kimi.ai page says Max and Ultra, the kimi.com membership page says Pro and above
(the two
conflict, so the tier is unsettled)
(https://www.kimi.ai/resources/kimi-k3-pricing, read 2026-11-03;
https://www.kimi.com/code/docs/en/kimi-code/membership, read 2026-11-03). The
quota is expressed in credit multiples (Basic / More / 2x / 5x / 10x) with **no
token figure**, so it is **not convertible** to deciding reviews
(https://www.kimi.com/code/docs/en/kimi-code/membership, read 2026-11-03).
Windows: a rolling 5-hour window (the weekly window was removed for new members)
plus a monthly total (https://www.kimi.com/code/docs/en/kimi-code/membership,
read 2026-11-03). K3 API rates (per 1M): input $3.00 / cached $0.30 / output
$15.00 (https://www.kimi.ai/resources/kimi-k3-pricing, read 2026-11-03).

### 3.5 DeepSeek prepaid (last resort - V4 Pro only, per-token)

DeepSeek's own API serves **DeepSeek V4 Pro only, not Kimi K3**, and is
**per-token prepaid** (top-up, no subscription), so it fails the
exact-both-models test and is kept only as the per-token reference floor
(https://api-docs.deepseek.com/quick_start/pricing/, read 2026-11-03). V4 Pro
(version DeepSeek-V4-Pro-0813, 1M context, 384K max output, concurrency 500) is
priced off-peak at input $0.66 / cached $0.022 / output $1.98 and peak at input
$1.32 / cached $0.044 / output $3.96 per 1M
(https://api-docs.deepseek.com/quick_start/pricing/, read 2026-11-03). Base is
`api.deepseek.com` (with an `/anthropic` endpoint)
(https://api-docs.deepseek.com/quick_start/pricing/, read 2026-11-03).
Usage-value = 1.0x (no markup) - the floor against which the flat subscriptions'
3.0x (Go/Go Plus) and 2-5x (ClinePass) are measured.

### 3.6 Not ranked (and why)

- **OpenRouter**: Reason: Per-token; free models 50 req/day (<10 credits), more
  at >=10 credits; no flat subscription; Source (read
  2026-11-03): https://openrouter.ai/docs/api-reference/limits
  - UNVERIFIED: 1,000 req/day at >=10 credits
- **Synthetic**: Reason: 3 plans (Go $9 / Standard $30 / Big $90); serves Kimi
  K3 + DeepSeek **V4.1 Flash**, NOT V4 Pro -> fails exact-model; Source (read
  2026-11-03): https://synthetic.new/pricing
- **Z.ai GLM Coding Plan**: Reason: Serves ONLY GLM-5.3 / GLM-5.3-Flash - no K3,
  no V4 Pro; Source (read 2026-11-03): https://docs.z.ai/devpack/overview
- **NVIDIA NIM**: Reason: free endpoints are trial service; the K3 page
  says so, the V4 Pro 0813 page says nothing about retirement (an earlier
  claim of retirement dates was unsupported and is dropped); not a plan; Source
  (read 2026-11-03): https://build.nvidia.com/moonshotai/kimi-k3 ;
  https://build.nvidia.com/deepseek-ai/deepseek-v4-pro-0813
- **Ollama Cloud**: a candidate, see section 4 (https://ollama.com/pricing,
  read 2026-11-04)
- **Fireworks**: Reason: Per-token serverless + reserved throughput; no flat sub
  serving both; Source (read 2026-11-03): https://fireworks.ai/pricing
- **Together**: Reason: Per-token serverless + dedicated per-GPU-hr; no flat
  sub; Source (read 2026-11-03): https://www.together.ai/pricing
- **Chutes**: Reason: Lists Kimi-K3 per-token only, "No subscription, no
  minimum, no markup"; no DeepSeek V4 Pro; Source (read 2026-11-03):
  https://chutes.ai/pricing

## 4. Beyond the Go Plus cap, by deciding reviews per dollar

Inputs, each cited to its page:
- Ollama Cloud Pro is $20/mo (https://ollama.com/pricing, read 2026-11-04)
- It includes $60 of usage credits a month, used at each model's per-token
  rates, and resets monthly (https://ollama.com/pricing, read 2026-11-04)
- deepseek-v4-pro on Ollama Cloud: $0.66 input, $0.022 cached input, $1.98
  output per 1M tokens off-peak, which is outside 12:00-18:00 UTC on weekdays
  and all day on weekends (https://ollama.com/pricing, read 2026-11-04)
- kimi-k3 on Ollama Cloud: $3.00 input, $0.30 cached input, $15.00 output per
  1M tokens (https://ollama.com/pricing, read 2026-11-04)
- Ollama Max is $100/mo for $300 of credits, the same ratio
  (https://ollama.com/pricing, read 2026-11-04)
- COMPUTED: $60 / $20 = 3.0 dollars of credit per dollar of price
- DeepSeek's own prepaid price for V4 Pro is the same per-token rates
  (https://api-docs.deepseek.com/quick_start/pricing/, read 2026-11-03)

Results at the assumed workload of section 3.1 ($0.484 per V4 Pro review
off-peak, $3.90 per K3 review):
- UNVERIFIED (assumed workload): Ollama Pro buys 124 V4 Pro reviews off-peak
  or 15.4 K3 reviews a month, 6.2 V4 Pro reviews per dollar; reviews run on
  weekdays between 12:00 and 18:00 UTC pay the peak rate ($1.32 / $0.044 /
  $3.96, $0.968 a review), which halves the count to about 62 there
- UNVERIFIED (assumed workload): DeepSeek prepaid buys 2.07 V4 Pro reviews per
  dollar off-peak (1 / $0.484), no subscription
- UNVERIFIED (assumed workload): so Ollama Pro is three times as cost
  effective per dollar as DeepSeek prepaid, which is the 3.0 above

UNVERIFIED (not on the page): Ollama's credits are one pool shared by both
models, where Go Plus has $60 for each model. Ollama's credit price is the
DeepSeek price, so the ratio of credit to price is the whole advantage. The page
says session and weekly limits of the
old plans no longer apply (https://ollama.com/pricing, read 2026-11-04) and
names no
five-hour or weekly window for the new ones; UNVERIFIED: the monthly credits are
the cap.

ClinePass break-even, for a quota the page does not publish
(https://docs.cline.bot/getting-started/clinepass, read 2026-11-04):
- ClinePass is $9.99/mo (https://docs.cline.bot/getting-started/clinepass,
  read 2026-11-04)
- COMPUTED: 3.0 x $9.99 = $29.97
- ClinePass beats Ollama Pro only if its monthly quota is above $29.97 of
  reference-priced usage; UNVERIFIED: the quota is on the Cline dashboard

(Not ranked: Kimi membership serves K3 only, and DeepSeek prepaid serves V4
Pro only.)

## 5. Recommendation

Do not buy Go Plus: it is held. For capacity beyond its cap, add Ollama Cloud
Pro ($20/mo, https://ollama.com/pricing, read 2026-11-04) if Ollama's API can be
driven by our backends, which this note did not check (UNVERIFIED), and use
DeepSeek prepaid only for measurement and as a last resort. Read ClinePass's
dashboard quota before choosing it: it wins only above the break-even in
section 4. The one deciding measurement is ClinePass's monthly quota in
reference-priced dollars.

## 6. Fact-check

Per-claim check by Claude Haiku (WebFetch), 2026-11-04, after
research_check.py passed; the researcher was Qwen on Yubaba. Every
arithmetic line was recomputed and is right (3.90, 0.484, 0.968, 34.8,
139.4, 3.48, 3.0, the $29.97 break-even); the lines that depend on the assumed
workload are marked UNVERIFIED for that reason, the 3.0x and break-even items
are `COMPUTED:`. Every price, quota, window, model id
and endpoint claim of sections 1-3.5 was `supported` by the page it cites,
except the verdicts below. Fixed in this note after the check:
- "only two families" was `not supported` (Ollama Cloud lists both): reworded.
- The 1M-context tier was `not supported` (kimi.ai says Max and Ultra,
  kimi.com says Pro and above): now stated as conflicting.
- The 150k/150k/4M workload is `not supported` by any page: now marked
  ASSUMED and UNVERIFIED; every review count depends on it.
- "Active until 11-24" was local context with no web source: removed.
- A stray marker inside a quotation: removed.
Left as `cannot tell` (absence on a page, or a definition): that Kimi
membership serves K3 only and DeepSeek prepaid V4 Pro only; DeepSeek top-up
wording; OpenRouter "no flat subscription"; Fireworks lists flat Nexus plans
whose models are not named; Chutes also says monthly plans are no longer
sold. Standing requirement: Kimi K3 and DeepSeek V4 Pro get a blind
whole-diff screen on the rebuilt harness before they carry deciding reviews
alone.

Sections 1, 4 and 5 were rewritten on 2026-11-04 after russ said he is
already on Go Plus; the Ollama and ClinePass pages were read again then and
those sections are checked in the paragraph below.
