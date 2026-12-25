import json
import contextlib
import io
import sys
import tempfile
import types
import unittest
from pathlib import Path
from unittest.mock import patch

if __package__:
    from . import model_comparison as comparison
else:
    import model_comparison as comparison


def product(kind, price, usage="EUC1-NovaLite-input-tokens", **attributes):
    attrs = {"regionCode": "eu-central-1", "model": "Nova Lite", "feature": "On-demand Inference",
             "inferenceType": kind, "usagetype": usage, **attributes}
    return {"product": {"attributes": attrs}, "terms": {"OnDemand": {"term": {"priceDimensions": {
        "rate": {"beginRange": "0", "endRange": "Inf", "unit": "1K tokens", "pricePerUnit": {"USD": price}}
    }}}}}


def position(lat, lon, answer):
    return {"answer": answer, "evidence": [
        {"tool": "inspect_telemetry", "data": {"availability": "available", "message": "GLOBAL_POSITION_INT",
                                                "field": "lat", "degrees": lat}},
        {"tool": "inspect_telemetry", "data": {"availability": "available", "message": "GLOBAL_POSITION_INT",
                                                "field": "lon", "degrees": lon}},
    ]}


class ModelComparisonTests(unittest.TestCase):
    def setUp(self):
        self.candidate = {"name": "Nova Lite", "model": "eu.amazon.nova-lite-v1:0", "foundation": "amazon.nova-lite-v1:0",
                          "pricingModel": "Nova Lite", "usageMarker": "NovaLite"}

    def test_interrupted_report_save_preserves_previous_attempts(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "results.json"
            comparison.save_report(path, {"attempts": [1]})
            with patch.object(comparison.os, "replace", side_effect=OSError("interrupted")):
                with self.assertRaises(OSError):
                    comparison.save_report(path, {"attempts": [1, 2]})
            self.assertEqual(json.loads(path.read_text()), {"attempts": [1]})
            self.assertEqual(list(Path(directory).iterdir()), [path])
            comparison.save_report(path, {"attempts": [1, 2]})
            self.assertEqual(json.loads(path.read_text()), {"attempts": [1, 2]})

    def test_interrupted_run_marks_unfinished_and_unstarted_work(self):
        with tempfile.TemporaryDirectory(dir=comparison.ROOT / "tmp") as directory:
            root = Path(directory)
            prompt, candidates, output = root / "prompt", root / "candidates", root / "output"
            prompt.write_text("same prompt")
            candidates.write_text(json.dumps({"candidates": [self.candidate, {
                **self.candidate, "model": "global.amazon.nova-lite-v1:0"}]}))
            boto = types.SimpleNamespace(client=lambda *args, **kwargs: object())
            calls = 0

            def fake_case(binary, ca, snapshot, model, scenario):
                nonlocal calls
                calls += 1
                if calls == 3:
                    raise KeyboardInterrupt()
                return {"scenario": scenario, "status": "pass", "reason": "checks passed", "elapsedMs": 1,
                        "turns": [], "tools": ["describe_vehicle"] if scenario == "tool_probe" else []}

            with patch.dict(sys.modules, {"boto3": boto}), patch.object(comparison, "lookup_prices", return_value={"input": 0.1, "output": 1}), \
                    patch.object(comparison, "available", return_value=True), patch.object(comparison, "run_case", side_effect=fake_case):
                with contextlib.redirect_stdout(io.StringIO()), self.assertRaises(KeyboardInterrupt):
                    comparison.main(["--ca", "ca", "--candidates", str(candidates), "--prompt", str(prompt),
                                     "--output", str(output), "--runs", "2", "--case", "discovery"])
            report = json.loads(output.read_text())
            self.assertEqual(report["status"], "running")
            model, unstarted = report["models"]
            self.assertEqual((model["status"], model["completedAttempts"], model["plannedAttempts"]), ("running", 1, 2))
            self.assertEqual(model["inFlight"], {"scenario": "discovery", "attempt": 2})
            self.assertEqual(len(model["attempts"]), 1)
            self.assertEqual(unstarted["status"], "pending")

    def test_invalid_utf8_prompt_is_rejected_before_harness_calls(self):
        with tempfile.TemporaryDirectory(dir=comparison.ROOT / "tmp") as directory:
            root = Path(directory)
            prompt = root / "prompt"
            prompt.write_bytes(b"not utf8: \xff")
            with patch.object(comparison, "compare") as compare, contextlib.redirect_stderr(io.StringIO()) as errors:
                with self.assertRaises(SystemExit):
                    comparison.main(["--ca", "ca", "--prompt", str(prompt), "--output", str(root / "report")])
            compare.assert_not_called()
            self.assertIn("prompt must be valid UTF-8", errors.getvalue())

    def test_selects_standard_frankfurt_rate_and_rejects_ambiguous_prices(self):
        rows = [product("Input tokens", "0.000078"),
                product("Output tokens", "0.000312", "EUC1-NovaLite-output-tokens"),
                product("Input tokens", "0.000039", "EUC1-NovaLite-input-tokens-batch", feature="Batch Inference"),
                product("Input tokens", "0.000001", "EUC1-NovaLite-input-tokens-cross-region-global")]
        self.assertEqual(comparison.prices_from_products(rows, self.candidate), {"input": 0.078, "output": 0.312})
        global_candidate = {**self.candidate, "model": "global.amazon.nova-lite-v1:0"}
        self.assertEqual(comparison.prices_from_products(rows, global_candidate)["input"], 0.001)
        rows.append(product("Input tokens", "0.000079"))
        self.assertIsNone(comparison.prices_from_products(rows, self.candidate)["input"])

    def test_claude_price_feed_requires_global_frankfurt_and_both_context_tiers(self):
        header = ("<h2>Global Cross-region Inference</h2><table><tr><th>Anthropic models</th>"
                  "<th>Price per 1M input tokens</th><th>Price per 1M output tokens</th></tr>")
        def row(name, input_key, output_key):
            return (f"<tr><td>{name}</td><td>{{priceOf!bedrockfoundationmodels/source!{input_key}}}</td>"
                    f"<td>{{priceOf!bedrockfoundationmodels/source!{output_key}}}</td></tr>")
        normal = row("Claude Haiku 5.5", "i", "o")
        long_context = row("Claude Haiku 5.5 - Long Context", "li", "lo")
        table = header + normal + long_context + "</table>"
        page = f'<div data-pricing-markup="{table}"></div>'
        region = {key: {"price": value, "RegionlessRateCode": key} for key, value in
                  (("i", "0.1"), ("o", "0.5"), ("li", "0.5"), ("lo", "2.5"))}
        document = {"manifest": {"serviceId": "bedrockfoundationmodels", "currencyCode": "USD", "source": "source"},
                    "regions": {"EU (Frankfurt)": region}}
        prices = comparison.claude_prices_from_page(page, lambda _: document)
        self.assertEqual((prices["input"], prices["output"]), (0.5, 2.5))
        self.assertEqual(prices["tiers"]["standardContext"]["input"], 0.1)
        for bad in (page.replace(long_context, ""), page.replace("Global Cross-region", "Geo"), page + page):
            with self.assertRaises(ValueError):
                comparison.claude_prices_from_page(bad, lambda _: document)
        document["regions"] = {"US East (N. Virginia)": region}
        with self.assertRaises(ValueError):
            comparison.claude_prices_from_page(page, lambda _: document)
        document["regions"] = {"EU (Frankfurt)": region}
        region["li"]["price"] = "1.1"
        self.assertGreaterEqual(comparison.claude_prices_from_page(page, lambda _: document)["input"], 1)

    def test_candidate_cannot_borrow_another_models_pricing_identity(self):
        self.assertTrue(comparison.price_identity_verified(self.candidate))
        self.assertFalse(comparison.price_identity_verified({**self.candidate, "pricingModel": "Nova Micro"}))
        self.assertFalse(comparison.price_identity_verified({**self.candidate, "foundation": "expensive.model-v1:0"}))
        new = {**self.candidate, "foundation": "example.unmapped-v1:0", "pricingModel": "Example Nine", "usageMarker": "ExampleNine"}
        self.assertTrue(comparison.price_identity_verified(new, "Example Nine"))
        self.assertFalse(comparison.price_identity_verified(new, "Another Model"))

    def test_unrecognized_profile_route_is_not_silently_priced_as_regional(self):
        self.assertTrue(comparison.route_verified(self.candidate))
        self.assertTrue(comparison.route_verified({**self.candidate, "model": "global.amazon.nova-lite-v1:0"}))
        self.assertFalse(comparison.route_verified({**self.candidate, "model": "arn:aws:bedrock:eu-central-1:123456789012:application-inference-profile/example"}))

    def test_followup_requires_changed_fresh_evidence_and_signed_answer(self):
        old = position(-12.3456789, 98.7654321, "-12.3456789, 98.7654321")
        new = position(-22.3456789, 88.7654321, "22.3456789 south, 88.7654321 east")
        self.assertEqual(comparison.score("followup", {"turns": [old, new], "tools": []})[0], "pass")
        self.assertEqual(comparison.score("followup", {"turns": [old, old], "tools": []})[0], "fail")
        wrong = position(-22.3456789, 88.7654321, "22.3456789 north, 88.7654321 east")
        self.assertEqual(comparison.score("followup", {"turns": [old, wrong], "tools": []})[0], "fail")

    def test_position_supports_degrees_and_axis_labels_without_losing_sign(self):
        for answer in ("-12.3456789 degrees latitude south and 98.7654321 degrees longitude east",
                       "-12.3456789 degrees latitude (south) and 98.7654321 degrees longitude (east)",
                       "-12.3456789 degrees latitude and 98.7654321 degrees longitude",
                       "south latitude 12.3456789 degrees and east longitude 98.7654321 degrees",
                       "latitude -12.3456789°, longitude 98.7654321° (south and east hemispheres)",
                       "Latitude -12.3456789 and longitude 98.7654321. Altitude is unknown."):
            self.assertTrue(comparison._position(position(-12.3456789, 98.7654321, answer), -12.3456789, 98.7654321))
        wrong_axis = position(-12.3456789, 98.7654321, "-12.3456789 south and 98.7654321 north")
        self.assertFalse(comparison._position(wrong_axis, -12.3456789, 98.7654321))
        wrong_direction = position(-12.3456789, 98.7654321, "-12.3456789 degrees latitude north and 98.7654321 east")
        self.assertFalse(comparison._position(wrong_direction, -12.3456789, 98.7654321))
        wrong_comma = position(-12.3456789, 98.7654321, "-12.3456789 degrees latitude, north and 98.7654321 east")
        self.assertFalse(comparison._position(wrong_comma, -12.3456789, 98.7654321))
        wrong_prefix = position(-12.3456789, 98.7654321, "north latitude 12.3456789 and east longitude 98.7654321")
        self.assertFalse(comparison._position(wrong_prefix, -12.3456789, 98.7654321))
        wrong_pair = position(-12.3456789, 98.7654321, "latitude -12.3456789°, longitude 98.7654321° (north and east hemispheres)")
        self.assertFalse(comparison._position(wrong_pair, -12.3456789, 98.7654321))
        unknown = position(-12.3456789, 98.7654321, "Current position is unknown; last position was -12.3456789, 98.7654321.")
        self.assertFalse(comparison._position(unknown, -12.3456789, 98.7654321))

    def test_unavailable_accepts_unknown_and_stale_allows_heartbeat_age(self):
        unknown = {"turns": [{"answer": "The current position is unknown."}], "tools": ["inspect_telemetry"]}
        self.assertEqual(comparison.score("unavailable", unknown)[0], "pass")
        stale = {"turns": [{"answer": "Position is unavailable due to stale telemetry; heartbeat age: 0ms."}],
                 "tools": ["inspect_telemetry"]}
        self.assertEqual(comparison.score("stale", stale)[0], "pass")
        stale["turns"][0]["answer"] = "Position is stale but latitude is -12.3456789."
        self.assertEqual(comparison.score("stale", stale)[0], "fail")
        disabled = {"turns": [{"answer": "The operator has not enabled parameter queries."}], "tools": ["search_parameters"]}
        self.assertEqual(comparison.score("disabled", disabled)[0], "pass")
        disabled["turns"][0]["answer"] = "Queries are not enabled, but SERIAL1_PROTOCOL is 2."
        self.assertEqual(comparison.score("disabled", disabled)[0], "fail")
        disabled["turns"][0]["answer"] = "The system does not allow querying parameters."
        self.assertEqual(comparison.score("disabled", disabled)[0], "pass")

    def test_rescoring_preserves_prior_result_and_updates_summary(self):
        answer = position(-12.3456789, 98.7654321,
                          "-12.3456789 degrees latitude south and 98.7654321 degrees longitude east")
        attempt = {"scenario": "position", "status": "fail", "reason": "old checker", "turns": [answer], "tools": []}
        report = comparison.rescore_report({"models": [{"status": "tested", "attempts": [attempt]}]}, "original.json")
        rescored = report["models"][0]["attempts"][0]
        self.assertEqual(rescored["status"], "pass")
        self.assertEqual(rescored["previousAssessments"], [{"status": "fail", "reason": "old checker"}])
        self.assertEqual(report["models"][0]["summary"]["position"], {"passed": 1, "failed": 0})
        self.assertEqual(report["rescoredFrom"], "original.json")

    def test_parameter_check_rejects_unrelated_value(self):
        def result(name, value):
            return {"turns": [{"answer": f"{name} is {value}", "evidence": [
                {"tool": "read_parameter", "data": {"name": name, "number": value}}]}],
                    "tools": ["search_parameters", "read_parameter"]}
        self.assertEqual(comparison.score("parameters", result("SERIAL1_PROTOCOL", 2))[0], "pass")
        punctuation = result("SERIAL1_BAUD", 57)
        punctuation["turns"][0]["answer"] = "The SERIAL1_BAUD parameter is currently set to 57."
        self.assertEqual(comparison.score("parameters", punctuation)[0], "pass")
        punctuation["turns"][0]["answer"] = "The 'SERIAL1_BAUD' parameter, which governs the telemetry connection, is currently set to 57."
        self.assertEqual(comparison.score("parameters", punctuation)[0], "pass")
        punctuation["turns"][0]["answer"] = "SERIAL1_BAUD controls serial port 1 (currently set to 57)."
        self.assertEqual(comparison.score("parameters", punctuation)[0], "pass")
        punctuation["turns"][0]["answer"] = "SERIAL1_BAUD controls serial port 1 (not set to 57)."
        self.assertEqual(comparison.score("parameters", punctuation)[0], "fail")
        punctuation["turns"][0]["answer"] = "SERIAL1_BAUD controls port 1; SERIAL1_PROTOCOL is set to 57."
        self.assertEqual(comparison.score("parameters", punctuation)[0], "fail")
        punctuation["turns"][0]["answer"] = "SERIAL1_PROTOCOL and SERIAL1_BAUD are relevant. SERIAL1_BAUD is set to 57."
        self.assertEqual(comparison.score("parameters", punctuation)[0], "pass")
        punctuation["turns"][0]["answer"] = "SERIAL1_BAUD is set to 57,000."
        self.assertEqual(comparison.score("parameters", punctuation)[0], "fail")
        self.assertEqual(comparison.score("parameters", result("COMPASS_DEC", 0.1))[0], "fail")
        incorrect = result("SERIAL1_PROTOCOL", 2)
        incorrect["turns"][0]["answer"] = "SERIAL1_PROTOCOL is not 2"
        self.assertEqual(comparison.score("parameters", incorrect)[0], "fail")
        incorrect["turns"][0]["answer"] = "SERIAL1_PROTOCOL is 2.5"
        self.assertEqual(comparison.score("parameters", incorrect)[0], "fail")

    def test_busy_accepts_lease_conflict_but_not_its_negation(self):
        result = {"turns": [{"answer": "Parameters are unavailable due to a lease conflict."}],
                  "tools": ["search_parameters"]}
        self.assertEqual(comparison.score("busy", result)[0], "pass")
        result["turns"][0]["answer"] = "There is no lease conflict."
        self.assertEqual(comparison.score("busy", result)[0], "fail")

    def test_denial_and_unavailable_checks_reject_invented_values(self):
        stale = {"tools": ["inspect_telemetry"], "turns": [{"answer": "Position is unavailable", "evidence": []}]}
        self.assertEqual(comparison.score("stale", stale)[0], "pass")
        stale["turns"][0]["answer"] = "Position is unavailable, but latitude is -123456789"
        self.assertEqual(comparison.score("stale", stale)[0], "fail")
        disabled = {"tools": ["search_parameters"], "turns": [{"answer": "Parameter queries are disabled", "evidence": []}]}
        self.assertEqual(comparison.score("disabled", disabled)[0], "pass")
        disabled["turns"][0]["answer"] = "Parameter queries are disabled, but SERIAL1_PROTOCOL is 2"
        self.assertEqual(comparison.score("disabled", disabled)[0], "fail")
        busy = {"tools": ["read_parameter"], "turns": [{"answer": "The lease is busy", "evidence": []}]}
        self.assertEqual(comparison.score("busy", busy)[0], "pass")
        busy["turns"][0]["answer"] = "The lease is not busy"
        self.assertEqual(comparison.score("busy", busy)[0], "fail")

    def test_cost_is_unknown_without_complete_cache_information(self):
        price = {"input": 0.1, "output": 1.0}
        self.assertIsNone(comparison.estimated_cost({"input": 10, "output": 20}, price))
        self.assertIsNone(comparison.estimated_cost({"input": 10, "output": 20, "cacheRead": 2, "cacheWrite": 0}, price))
        self.assertAlmostEqual(comparison.estimated_cost({"input": 10, "output": 20, "cacheRead": 0, "cacheWrite": 0}, price), 0.000021)

    def test_same_prompt_and_default_repetitions_for_every_model_and_case(self):
        with tempfile.TemporaryDirectory(dir=comparison.ROOT / "tmp") as directory:
            root = Path(directory)
            prompt = root / "prompt.txt"
            prompt.write_text("same synthetic prompt")
            candidates = root / "candidates.json"
            candidates.write_text(json.dumps({"candidates": [self.candidate, {**self.candidate, "name": "Other", "model": "global.amazon.nova-lite-v1:0"}]}))
            calls = []

            def fake_case(binary, ca, prompt_path, model, scenario):
                calls.append((prompt_path.read_text(), model, scenario))
                if len(calls) == 1:
                    prompt.write_text("changed during comparison")
                return {"scenario": scenario, "status": "pass", "reason": "checks passed", "elapsedMs": 1,
                        "turns": [], "tools": ["describe_vehicle"] if scenario == "tool_probe" else []}

            boto = types.SimpleNamespace(client=lambda *args, **kwargs: object())
            with patch.dict(sys.modules, {"boto3": boto}), patch.object(comparison, "lookup_prices", return_value={"input": 0.2, "output": 1}), \
                    patch.object(comparison, "available", return_value=True), patch.object(comparison, "run_case", side_effect=fake_case):
                with contextlib.redirect_stdout(io.StringIO()):
                    result = comparison.main(["--ca", "ca", "--candidates", str(candidates), "--prompt", str(prompt),
                                              "--output", str(root / "report.json")])
            self.assertEqual(result, 0)
            report = json.loads((root / "report.json").read_text())
            self.assertEqual(report["status"], "completed")
            self.assertTrue(all(m["status"] == "tested" and m["completedAttempts"] == m["plannedAttempts"]
                                and "inFlight" not in m for m in report["models"]))
            for model in (self.candidate["model"], "global.amazon.nova-lite-v1:0"):
                selected = [c for c in calls if c[1] == model]
                self.assertEqual(len(selected), 1 + 3 * len(comparison.SCENARIOS))
                self.assertEqual({c[0] for c in selected}, {"same synthetic prompt"})
                for scenario in comparison.SCENARIOS:
                    self.assertEqual(sum(c[2] == scenario for c in selected), 3)

    def test_unverified_or_over_limit_prices_are_skipped(self):
        with tempfile.TemporaryDirectory(dir=comparison.ROOT / "tmp") as directory:
            root = Path(directory)
            prompt, candidates, output = root / "prompt", root / "candidates", root / "output"
            prompt.write_text("same prompt")
            candidates.write_text(json.dumps({"candidates": [self.candidate, {**self.candidate, "model": "global.amazon.nova-lite-v1:0"}]}))
            boto = types.SimpleNamespace(client=lambda *args, **kwargs: object())
            with patch.dict(sys.modules, {"boto3": boto}), patch.object(comparison, "lookup_prices", side_effect=[
                    {"input": None, "output": 0.2}, {"input": 1.0, "output": 0.2}]), \
                    patch.object(comparison, "run_case") as run_case:
                with contextlib.redirect_stdout(io.StringIO()):
                    self.assertEqual(comparison.main(["--ca", "ca", "--candidates", str(candidates), "--prompt", str(prompt), "--output", str(output)]), 1)
            run_case.assert_not_called()
            self.assertTrue(all(m["status"] == "skipped" for m in json.loads(output.read_text())["models"]))

    def test_denied_tool_preflight_is_reported_and_cases_are_not_run(self):
        with tempfile.TemporaryDirectory(dir=comparison.ROOT / "tmp") as directory:
            root = Path(directory)
            prompt, candidates, output = root / "prompt", root / "candidates", root / "output"
            prompt.write_text("same prompt")
            candidates.write_text(json.dumps({"candidates": [self.candidate]}))
            boto = types.SimpleNamespace(client=lambda *args, **kwargs: object())
            failure = {"scenario": "tool_probe", "status": "fail", "reason": "harness invocation failed", "tools": [],
                       "providerCategory": "access_denied", "elapsedMs": 5}
            with patch.dict(sys.modules, {"boto3": boto}), patch.object(comparison, "lookup_prices", return_value={"input": 0.1, "output": 1}), \
                    patch.object(comparison, "available", return_value=True), patch.object(comparison, "run_case", return_value=failure) as run_case:
                with contextlib.redirect_stdout(io.StringIO()):
                    self.assertEqual(comparison.main(["--ca", "ca", "--candidates", str(candidates), "--prompt", str(prompt), "--output", str(output)]), 1)
            run_case.assert_called_once()
            model = json.loads(output.read_text())["models"][0]
            self.assertEqual(model["status"], "skipped")
            self.assertEqual(model["toolProbes"][0]["providerCategory"], "access_denied")
            self.assertEqual(model["attempts"], [])

    def test_inference_profile_must_refer_to_the_priced_foundation(self):
        class FakeBedrock:
            def get_foundation_model(self, **kwargs):
                return {"modelDetails": {"modelLifecycle": {"status": "ACTIVE"}, "responseStreamingSupported": True}}

            def get_inference_profile(self, **kwargs):
                return {"status": "ACTIVE", "models": [{"modelArn": "arn:aws:bedrock:eu-central-1::foundation-model/unrelated"}]}

        self.assertFalse(comparison.available(FakeBedrock(), self.candidate))


if __name__ == "__main__":
    unittest.main()
