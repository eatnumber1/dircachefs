# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for api_prices.py (plan step F611): one test per model, against the
figures read from the pricing page on 2026-11-07 (typed here from that
reading, not computed)."""

import unittest

import api_prices
import api_proxy

# model: (input, output, cache_write 5m, cache_read), dollars per million.
EXPECTED = {
    "claude-opus-5-5": (4.0, 20.0, 5.0, 0.20),
    "claude-opus-5": (5.0, 25.0, 6.25, 0.50),
    "claude-sonnet-5-5": (2.0, 10.0, 2.5, 0.10),
    "claude-sonnet-5": (2.0, 10.0, 2.5, 0.20),
    "claude-haiku-5-5": (0.10, 0.50, 0.125, 0.01),
    "claude-fable-5-1": (10.0, 50.0, 12.5, 0.25),
    "claude-fable-5": (10.0, 50.0, 12.5, 1.00),
}


class PriceTest(unittest.TestCase):
    def test_source_and_date_are_pinned(self):
        self.assertEqual(api_prices.SOURCE_URL,
                         "https://platform.claude.com/docs/en/about-claude/"
                         "pricing")
        self.assertEqual(api_prices.DATE_READ, "2026-11-07")

    def test_no_model_is_missing_or_extra(self):
        self.assertEqual(set(api_prices.PRICES), set(EXPECTED))

    def test_each_model(self):
        for model, (inp, out, write, read) in EXPECTED.items():
            with self.subTest(model=model):
                price = api_prices.PRICES[model]
                self.assertEqual(
                    (price["input"], price["output"], price["cache_write"],
                     price["cache_read"]), (inp, out, write, read))

    def test_the_cache_write_is_a_quarter_over_the_input(self):
        for model, price in api_prices.PRICES.items():
            for tier in [price] + ([price["long"]] if "long" in price else []):
                with self.subTest(model=model):
                    self.assertAlmostEqual(tier["cache_write"],
                                           1.25 * tier["input"])

    def test_the_odd_cache_read_ratios_are_the_pages(self):
        # Typed from the page; see api_prices.py on why they differ.
        ratios = {"claude-fable-5": 0.10, "claude-fable-5-1": 0.025,
                  "claude-opus-5-5": 0.05, "claude-sonnet-5": 0.10,
                  "claude-sonnet-5-5": 0.05}
        for model, ratio in ratios.items():
            with self.subTest(model=model):
                price = api_prices.PRICES[model]
                self.assertAlmostEqual(price["cache_read"] / price["input"],
                                       ratio)

    def test_haiku_over_100k_prompt_pays_the_long_prices(self):
        price = api_prices.PRICES["claude-haiku-5-5"]
        self.assertEqual(price["long_over_tokens"], 100000)
        self.assertEqual(
            (price["long"]["input"], price["long"]["output"],
             price["long"]["cache_write"], price["long"]["cache_read"]),
            (0.50, 2.50, 0.625, 0.05))

    def test_cost_uses_the_long_tier_by_whole_prompt_length(self):
        prices = api_prices.PRICES
        # 60k input + 50k cache read = 110k prompt tokens: the long tier.
        usage = {"input_tokens": 60000, "cache_read_input_tokens": 50000,
                 "output_tokens": 1000}
        cost = api_proxy.price_cost(prices, "claude-haiku-5-5", usage)
        self.assertAlmostEqual(cost, (60000 * 0.50 + 50000 * 0.05
                                      + 1000 * 2.50) / 1e6)
        short = {"input_tokens": 60000, "cache_read_input_tokens": 30000,
                 "output_tokens": 1000}
        cost = api_proxy.price_cost(prices, "claude-haiku-5-5", short)
        self.assertAlmostEqual(cost, (60000 * 0.10 + 30000 * 0.01
                                      + 1000 * 0.50) / 1e6)

    def test_cost_of_a_flat_priced_model(self):
        usage = {"input_tokens": 1000000, "output_tokens": 1000000}
        self.assertAlmostEqual(
            api_proxy.price_cost(api_prices.PRICES, "claude-sonnet-5-5",
                                 usage), 12.0)


if __name__ == "__main__":
    unittest.main()
