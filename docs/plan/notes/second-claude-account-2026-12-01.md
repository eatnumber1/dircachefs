# A second Claude account: mechanics and terms (2026-12-01)

Row F1295. russ has a second Claude subscription and asked that the
project spend from it as well as the first. This note keeps the research
Main's worker did on the mechanics and the account terms (run of
2026-12-01; the worker's report follows below the line, its typographic quotes
and dashes made ASCII and its lines wrapped), and
russ's decision on it.

**russ's decision.** Main put the terms passages below to russ, who
answered Main (russ, 2026-12-01, relayed by Main): "Proceed as planned".
The Concierge put the same passages to him and asked for his answer
directly (russ, 2026-12-01, to the Concierge): "Yes, proceed as planned.
My read of the terms allows this kind of use." The terms neither forbid
nor expressly permit one person spreading automated work over two of his
own subscriptions; the reading that they allow it is russ's.

**What was built on it.** A pool of `pools.toml` that names a
`config_dir` is one login's, and admission judges a Claude job by the
pools of the login it runs under (`admission.py` `account_pools`); a
coordinator's session file names its login (`foreman_session.py`
`login_environment`). No route was added.

---

## 1. Two simultaneous logins and separate credentials

**Authentication documentation:**
https://code.claude.com/docs/en/authentication#log-in-with-multiple-accounts

> "To stay signed in to multiple accounts at once, such as work and personal
> accounts, give each account its own configuration directory."

> "When you start `claude`, set the `CLAUDE_CONFIG_DIR` environment variable to
> the directory for the account you want to use. Each directory has its own
> settings, session history, and claude.ai login or API key."

Its documented example is:

```bash
alias claude-work='CLAUDE_CONFIG_DIR=~/.claude-work claude'
```

> "After you open a new terminal and run `claude-work` for the first time,
> Claude Code walks you through login and setup for the new directory."

**Linux credential storage:**
https://code.claude.com/docs/en/authentication#credential-management

> "On Linux, credentials are stored in `~/.claude/.credentials.json` with file
> mode `0600`."

> "If you've set the `CLAUDE_CONFIG_DIR` environment variable, Claude Code keeps
> the `.credentials.json` file under that directory instead, including the file
> the macOS fallback writes, and keys the macOS Keychain entry to that directory
> too, so a session with a different `CLAUDE_CONFIG_DIR` reads a different
> entry."

**Usage display:**
https://code.claude.com/docs/en/costs#using-the-usage-command

> "Subscribers see plan usage bars, activity stats, and a usage breakdown on the
> same screen."

https://code.claude.com/docs/en/costs#plan-usage-breakdown

> "On a Pro, Max, Ultra, Team, or Enterprise plan, `/usage` also shows a
> breakdown of what counts against your plan limits, with recommendations:"

**Credential override caveat:**
https://code.claude.com/docs/en/authentication#authentication-precedence

> "In non-interactive mode (`-p`), the key is always used when present."

This passage refers to `ANTHROPIC_API_KEY`.

Answer: Yes -- keep the first login unchanged and launch the second with a
different `CLAUDE_CONFIG_DIR`, then sign into the second account; `/usage`
reports the active subscription's plan usage, although no passage found
explicitly describes the two-account usage-display case.

## 2. Terms, Usage Policy, and Claude Code compliance

### Applicable terms

https://code.claude.com/docs/en/legal-and-compliance#license

> "Consumer Terms of Service - for Free, Pro, Max, and Ultra users"

### (a) One person holding multiple accounts

**Consumer Terms**, effective October 8, 2025:
https://www.anthropic.com/legal/consumer-terms#2-account-creation-and-access

> "You agree to provide correct, current, and complete Account information and
> allow us to use it to communicate with you about our Services."

No passage found explicitly permitting or prohibiting one person merely holding
two paid Max accounts.

**Usage Policy**, effective November 12, 2026:
https://www.anthropic.com/legal/aup#do-not-abuse-our-platform

Under "Do Not Abuse Our Platform":

> "Coordinate malicious activity across multiple accounts, or create multiple
> accounts, to avoid detection, circumvent product guardrails, or generate
> identical or similar inputs that otherwise violate our Usage Policy"

> "Circumvent a ban through the use of a different account, such as the creation
> of a new account, use of an existing account, or providing access to a person
> or entity that was previously banned"

> "Intentionally bypass or interfere with capabilities, restrictions, or
> guardrails established within our products, including by circumvention of the
> account sign-up or log-in process or by instructing the model to produce
> harmful outputs (e.g., jailbreaking or prompt injection), without prior
> authorization from Anthropic"

The authentication documentation quoted in question 1 expressly documents
simultaneous multiple-account login. No passage found expressly approving
automated rotation between two personally owned Max subscriptions to combine
their quotas.

### (b) Sharing or pooling accounts

**Consumer Terms:**
https://www.anthropic.com/legal/consumer-terms#2-account-creation-and-access

> "You may not share your Account login information, Anthropic API key, or
> Account credentials with anyone else. You also may not make your Account
> available to anyone else."

**Usage Policy:**
https://www.anthropic.com/legal/aup#do-not-abuse-our-platform

> "Resell, proxy, or otherwise provide access to Claude through unauthorized
> means, including services that route requests through consumer subscriptions
> or misrepresent the product or client being used"

**Claude Code legal and compliance:**
https://code.claude.com/docs/en/legal-and-compliance#can-customers-offer-claude-code-in-their-products

> "Customers may not pay for, resell, or intermediate Claude usage on their end
> users' behalf."

> "Each end user must authenticate with their own Anthropic API key, Claude
> subscription plan credentials, or 3P inference provider credential (Amazon
> Bedrock, Google Cloud's Agent Platform, Microsoft Foundry)."

No passage found specifically addressing pooling the quotas of two Max accounts
owned and used solely by the same person.

### (c) Automated or programmatic subscription use

**Consumer Terms:**
https://www.anthropic.com/legal/consumer-terms#3-use-of-our-services

The prohibited-use list includes:

> "Except when you are accessing our Services via an Anthropic API Key or where
> we otherwise explicitly permit it, to access the Services through automated or
> non-human means, whether through a bot, script, or otherwise."

**Documented non-interactive CLI:**
https://code.claude.com/docs/en/headless

> "To run Claude Code in non-interactive mode, pass `-p` with your prompt and
> the CLI options you need:"

> "You can wrap a non-interactive call in a script to use Claude as a
> project-specific linter or reviewer."

**Subscription authentication for scripts:**
https://code.claude.com/docs/en/authentication#generate-a-long-lived-token

> "For CI pipelines, scripts, or other environments where interactive browser
> login isn't available, generate a one-year OAuth token with
> `claude setup-token`:"

> "This token authenticates with your Claude subscription and requires a Pro,
> Max, Ultra, Team, or Enterprise plan."

**Claude Code legal and compliance:**
https://code.claude.com/docs/en/legal-and-compliance#acceptable-use

> "Advertised usage limits for Pro, Max, and Ultra plans assume ordinary,
> individual usage of Claude Code and the Agent SDK."

https://code.claude.com/docs/en/legal-and-compliance#authentication-and-credential-use

> "OAuth authentication is intended exclusively for purchasers of Claude Free,
> Pro, Max, Ultra, Team, and Enterprise subscription plans and is designed to
> support ordinary use of Claude Code and other native Anthropic applications."

> "Anthropic does not permit third-party developers to offer Claude.ai login
> into their own applications, or to route requests through Free, Pro, Max, or
> Ultra plan credentials on behalf of their users."

> "Moreover, developers may not collect, store, or intermediate Claude.ai
> credentials or session tokens  --  sign-in to a Claude account must complete
> through Anthropic's own flow."

**Usage Policy:**
https://www.anthropic.com/legal/aup#additional-use-case-guidelines

> "Agentic use cases must comply with the Usage Policy. Users are responsible
> for ensuring that agents they build or deploy, including actions those agents
> take through tools, browsers, or connected systems, comply with this Usage
> Policy."

Answer: Multiple logins and subscription-authenticated CLI scripts are
documented; sharing credentials and unauthorized subscription proxying are
prohibited; no passage found expressly authorizing one person's automated
pooling or rotation of two Max quotas.

## 3. Per-account or per-person limits?

**Usage-limit documentation:**
https://support.claude.com/en/articles/11647753-how-do-usage-and-length-limits-work

> "Different subscription plans (Pro, Max, Ultra, Team, etc.) have different
> usage allowances, with paid plans offering higher limits."

> "Note that your usage of all different Claude product surfaces (claude.ai,
> Claude Code, Claude Desktop) counts towards the same usage limit."

> "Weekly limits reset at a fixed time each week that is assigned to your
> account. Your reset day and time stay the same regardless of when you start
> using Claude or when your subscription begins, and you receive your full
> weekly allowance each cycle."

**Subscription connection:**
https://support.claude.com/en/articles/11145838-use-claude-code-with-your-pro-max-or-ultra-plan

> "When prompted during setup or first use, log in with the same credentials you
> use for Claude."

> "This will connect your Pro, Max, or Ultra plan subscription to Claude Code."

Answer: Limits are documented in account/subscription terms and shared across
that subscription's Claude surfaces; no passage found stating a per-person
aggregate limit across multiple paid accounts or expressly guaranteeing
independent quotas for two accounts owned by one person.

## Access

- Pages that could not be fetched: none.
- Refused calls: none.

