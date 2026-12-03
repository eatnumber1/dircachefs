# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The Anthropic API prices api_proxy.py charges by, in dollars per million
tokens (plan step F611).

Read from https://platform.claude.com/docs/en/about-claude/pricing on
2026-11-07 (the page shows no last-updated text) by a fetch, and checked
against a second, independent read the same day. Prices change: a reading is
as old as DATE_READ says, and a model not listed here has no price, so the
proxy refuses it.

`cache_write` is the five-minute write (1.25x the input price); the proxy
refuses one-hour cache writes. The cache read is not one ratio of the input
price, and the odd ones are as the reading gave them: Fable 5 reads at 1.00
(0.10x) but Fable 5.1 at 0.25 (0.025x), Opus 5.5 at 0.20 (0.05x), and
Sonnet 5 at 0.20 (0.10x) but Sonnet 5.5 at 0.10 (0.05x). Haiku 5.5 is
priced by prompt length: a prompt of more than `long_over_tokens` tokens,
counting input, cache read and cache write tokens, pays the `long` prices
on every token of the request.
"""

SOURCE_URL = "https://platform.claude.com/docs/en/about-claude/pricing"
DATE_READ = "2026-11-07"

# The model the CLI uses for its background calls (api_route.HAIKU).
HAIKU = "claude-haiku-5-5"
PRICES = {
    "claude-opus-5-5": {"input": 4.0, "output": 20.0, "cache_write": 5.0,
                        "cache_read": 0.20},
    "claude-opus-5": {"input": 5.0, "output": 25.0, "cache_write": 6.25,
                      "cache_read": 0.50},
    "claude-sonnet-5-5": {"input": 2.0, "output": 10.0, "cache_write": 2.5,
                          "cache_read": 0.10},
    "claude-sonnet-5": {"input": 2.0, "output": 10.0, "cache_write": 2.5,
                        "cache_read": 0.20},
    "claude-haiku-5-5": {
        "input": 0.10, "output": 0.50, "cache_write": 0.125,
        "cache_read": 0.01, "long_over_tokens": 100000,
        "long": {"input": 0.50, "output": 2.50, "cache_write": 0.625,
                 "cache_read": 0.05}},
    "claude-fable-5-1": {"input": 10.0, "output": 50.0, "cache_write": 12.5,
                         "cache_read": 0.25},
    "claude-fable-5": {"input": 10.0, "output": 50.0, "cache_write": 12.5,
                       "cache_read": 1.00},
}
