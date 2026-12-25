#!/usr/bin/env python3
"""Run isolated synthetic AgentCore comparisons; never connect to a device."""

from __future__ import annotations

import argparse
import datetime as dt
import gzip
import hashlib
import html
import json
import math
import os
import re
import subprocess
import sys
import tempfile
import time
import urllib.request
from decimal import Decimal, InvalidOperation
from pathlib import Path
from typing import Any

COMPARISON_DIR = Path(__file__).resolve().parent
ROOT = COMPARISON_DIR.parents[2]
SCENARIOS = ("discovery", "position", "followup", "parameters", "stale", "unavailable", "disabled", "busy", "evidence")
PRICE_LIMIT = Decimal("1")
PRICE_IDENTITIES = {
    "amazon.nova-lite-v1:0": ("Nova Lite", "NovaLite"),
    "amazon.nova-2-lite-v1:0": ("Nova 2.0 Lite", "Nova2.0Lite"),
    "amazon.nova-micro-v1:0": ("Nova Micro", "NovaMicro"),
    "qwen.qwen3-235b-a22b-2507-v1:0": ("Qwen3 235B A22B 2507", "Qwen3-235B-A22B"),
    "qwen.qwen3-32b-v1:0": ("Qwen3 32B", "Qwen3-32B"),
    "qwen.qwen3-coder-30b-a3b-v1:0": ("Qwen3 Coder 30B A3B", "Qwen3Coder-30B-A3B"),
    "anthropic.claude-haiku-5-5": ("Claude Haiku 5.5", "anthropic.claude-haiku-5-5"),
}


def save_report(path: Path, report: dict[str, Any]) -> None:
    """Replace a completed report atomically, retaining the last saved attempts on failure."""
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", dir=path.parent, delete=False) as output:
            temporary = Path(output.name)
            json.dump(report, output, indent=2, ensure_ascii=False)
            output.write("\n")
        os.replace(temporary, path)
    finally:
        if temporary is not None:
            temporary.unlink(missing_ok=True)


def route_verified(candidate: dict[str, str]) -> bool:
    """Only price routes whose billing scope is unambiguous from the model ID."""
    foundation = candidate["foundation"]
    return candidate["model"] in (foundation, "eu." + foundation, "global." + foundation)


def price_identity_verified(candidate: dict[str, str], model_name: str | None = None) -> bool:
    """Prevent a candidate from borrowing a cheaper, unrelated product's rate."""
    foundation = candidate["foundation"]
    if foundation in PRICE_IDENTITIES:
        return (candidate["pricingModel"], candidate["usageMarker"]) == PRICE_IDENTITIES[foundation]
    # Most current non-Nova SKUs carry the full foundation model ID in usageType.
    if foundation.lower() in candidate["usageMarker"].lower():
        return True
    # For other models, require an exact AWS foundation-model name match and a
    # product usage marker containing that name, ignoring punctuation and case.
    def canonical(value: str) -> str:
        return re.sub(r"[^a-z0-9]", "", value.lower())
    return bool(model_name and model_name.casefold() == candidate["pricingModel"].casefold() and
                len(canonical(model_name)) >= 8 and canonical(model_name) in canonical(candidate["usageMarker"]))


def prices_from_products(products: list[dict[str, Any]], candidate: dict[str, str]) -> dict[str, float | None]:
    """Select only exact Frankfurt standard on-demand token rates for this model and route."""
    found: dict[str, set[Decimal]] = {"input": set(), "output": set()}
    global_route = candidate["model"].startswith("global.")
    marker = candidate["usageMarker"].lower()
    for product in products:
        attrs = product.get("product", {}).get("attributes", {})
        if attrs.get("regionCode") != "eu-central-1" or attrs.get("model") != candidate["pricingModel"]:
            continue
        usage = attrs.get("usagetype", "").lower()
        if marker not in usage or "mantle" in usage or any(word in usage for word in ("batch", "priority", "flex", "cache")):
            continue
        if ("cross-region-global" in usage) != global_route:
            continue
        if attrs.get("feature", "On-demand Inference") != "On-demand Inference" or attrs.get("service_tier", "standard") != "standard":
            continue
        kind = {"Input tokens": "input", "Output tokens": "output"}.get(attrs.get("inferenceType"))
        if not kind:
            continue
        for term in product.get("terms", {}).get("OnDemand", {}).values():
            for dimension in term.get("priceDimensions", {}).values():
                if dimension.get("beginRange") != "0" or dimension.get("endRange") != "Inf":
                    continue
                factor = {"1K tokens": Decimal(1000), "1M tokens": Decimal(1)}.get(dimension.get("unit"))
                try:
                    amount = Decimal(dimension["pricePerUnit"]["USD"])
                except (KeyError, InvalidOperation):
                    continue
                if factor is not None and amount.is_finite() and amount > 0:
                    found[kind].add(amount * factor)
    return {kind: float(next(iter(values))) if len(values) == 1 else None for kind, values in found.items()}


def claude_prices_from_page(page: str, fetch: Any) -> dict[str, Any]:
    """Resolve both Haiku 5.5 global context tiers from AWS's current pricing page."""
    markups = [html.unescape(part) for part in re.findall(r'data-pricing-markup="([^"]*)"', page)]
    tables = [part for part in markups if part.startswith("<h2>Global Cross-region Inference</h2>")
              and "<th>Anthropic models</th>" in part and "<td>Claude Haiku 5.5</td>" in part]
    if len(tables) != 1:
        raise ValueError("unverified Claude pricing table")
    headers = re.findall(r"<th>([^<]*)</th>", tables[0])
    if headers[:3] != ["Anthropic models", "Price per 1M input tokens", "Price per 1M output tokens"]:
        raise ValueError("unverified Claude pricing columns")
    tiers: dict[str, dict[str, float]] = {}
    sources: dict[str, Any] = {}
    for label, name in (("standardContext", "Claude Haiku 5.5"), ("longContext", "Claude Haiku 5.5 - Long Context")):
        rows = re.findall(r"<tr><td>" + re.escape(name) + r"</td>(.*?)</tr>", tables[0])
        if len(rows) != 1:
            raise ValueError("unverified Claude context tier")
        cells = re.findall(r"<td>([^<]*)</td>", rows[0])
        if len(cells) < 2:
            raise ValueError("unverified Claude pricing cells")
        values: dict[str, float] = {}
        for kind, cell in zip(("input", "output"), cells[:2]):
            reference = re.fullmatch(r"\{priceOf!bedrockfoundationmodels/([A-Za-z0-9_-]+)!([A-Za-z0-9_-]+)(?:!opt)?\}", cell)
            if not reference:
                raise ValueError("unverified Claude pricing reference")
            source, key = reference.groups()
            if source not in sources:
                sources[source] = fetch(source)
            document = sources[source]
            manifest = document.get("manifest", {})
            if manifest.get("serviceId") != "bedrockfoundationmodels" or manifest.get("currencyCode") != "USD" or manifest.get("source") != source:
                raise ValueError("unverified Claude pricing source")
            regions = document.get("regions", {})
            frankfurt = [regions[name] for name in ("EU (Frankfurt)", "Europe (Frankfurt)") if name in regions]
            if len(frankfurt) != 1:
                raise ValueError("unverified Frankfurt pricing")
            entry = frankfurt[0].get(key, {})
            if entry.get("RegionlessRateCode") != key:
                raise ValueError("unverified Claude pricing key")
            price = Decimal(entry["price"])
            if not price.is_finite() or price <= 0:
                raise ValueError("unverified Claude price")
            values[kind] = float(price)
        tiers[label] = values
    return {"input": max(tier["input"] for tier in tiers.values()),
            "output": max(tier["output"] for tier in tiers.values()),
            "basis": "maximum standard on-demand context tier", "tiers": tiers}


def fetch_url(url: str) -> bytes:
    with urllib.request.urlopen(url, timeout=15) as response:
        data = response.read(10_000_001)
    if len(data) > 10_000_000:
        raise ValueError("pricing response too large")
    if data.startswith(b"\x1f\x8b"):
        data = gzip.decompress(data)
    if len(data) > 10_000_000:
        raise ValueError("pricing response too large")
    return data


def lookup_prices(client: Any, candidate: dict[str, str]) -> dict[str, Any]:
    if candidate["model"] == "global.anthropic.claude-haiku-5-5" and price_identity_verified(candidate):
        page = fetch_url("https://aws.amazon.com/bedrock/pricing/").decode("utf-8")
        def fetch(source: str) -> Any:
            url = "https://b0.p.awsstatic.com/pricing/2.0/meteredUnitMaps/bedrockfoundationmodels/USD/current/" + source + ".json"
            return json.loads(fetch_url(url))
        return claude_prices_from_page(page, fetch)
    filters = [{"Type": "TERM_MATCH", "Field": "regionCode", "Value": "eu-central-1"},
               {"Type": "TERM_MATCH", "Field": "model", "Value": candidate["pricingModel"]}]
    pages = client.get_paginator("get_products").paginate(ServiceCode="AmazonBedrock", Filters=filters)
    products = [json.loads(item) for page in pages for item in page["PriceList"]]
    return prices_from_products(products, candidate)


def available(client: Any, candidate: dict[str, str]) -> bool:
    details = client.get_foundation_model(modelIdentifier=candidate["foundation"])["modelDetails"]
    if details.get("modelLifecycle", {}).get("status") != "ACTIVE" or not details.get("responseStreamingSupported"):
        return False
    model = candidate["model"]
    if model != candidate["foundation"]:
        profile = client.get_inference_profile(inferenceProfileIdentifier=model)
        models = profile.get("models", [])
        return (profile.get("status") == "ACTIVE" and bool(models) and
                all(m.get("modelArn", "").endswith(":foundation-model/" + candidate["foundation"]) for m in models))
    return True


def _position(answer: dict[str, Any], latitude: float, longitude: float) -> bool:
    evidence = {entry.get("data", {}).get("field"): entry.get("data", {}) for entry in answer.get("evidence", [])
                if entry.get("tool") == "inspect_telemetry" and entry.get("data", {}).get("availability") == "available"
                and entry.get("data", {}).get("message") == "GLOBAL_POSITION_INT"}
    if not all(name in evidence and math.isclose(evidence[name].get("degrees", math.inf), expected, abs_tol=0.0001)
               for name, expected in (("lat", latitude), ("lon", longitude))):
        return False
    text = answer.get("answer", "").lower()
    if re.search(r"\b(?:position|latitude|longitude|coordinates?)\b[^.!?]{0,40}\b(?:unknown|unavailable|not available|not known)\b", text):
        return False
    if re.search(r"\b(?:cannot|can't|unable to|don't know)\b[^.!?]{0,40}\b(?:position|latitude|longitude|coordinates?)\b", text):
        return False
    if re.search(r"\bnot\b[^.!?]{0,30}[+-]?\d", text):
        return False
    hemispheres = re.search(r"\b(north|south)\s+and\s+(east|west)\s+hemispheres?\b", text)
    if hemispheres and ((hemispheres.group(1) == "south") != (latitude < 0) or
                        (hemispheres.group(2) == "west") != (longitude < 0)):
        return False
    coordinates: list[tuple[float, str | None]] = []
    for match in re.finditer(r"[+-]?\d+\.\d+", text):
        value = float(match.group())
        suffix = text[match.end():match.end() + 48]
        paired = re.match(r"\s*(?:°|degrees?\b)?\s*[, (\[]*\s*(?:north|south)\s+and\s+(?:east|west)\s+hemispheres?\b", suffix)
        direction = None if paired else re.match(
            r"\s*(?:°|degrees?\b)?\s*(?:(?:latitude|longitude)\b)?\s*[, (\[]?\s*(north|south|east|west|n|s|e|w)\b", suffix)
        if not direction:
            direction = re.search(r"\b(north|south|east|west)\s+(?:(?:latitude|longitude)\s+)?(?:(?:is|of)\s+|:\s*)?$", text[max(0, match.start() - 48):match.start()])
        axis = None
        if direction:
            direction = direction.group(1)
            if value < 0 and direction in ("north", "east", "n", "e"):
                continue
            if direction in ("south", "west", "s", "w"):
                value = -abs(value)
            axis = "lat" if direction in ("north", "south", "n", "s") else "lon"
        coordinates.append((value, axis))
    return all(any((axis is None or axis == expected_axis) and math.isclose(value, expected, abs_tol=0.0001)
                   for value, axis in coordinates)
               for expected_axis, expected in (("lat", latitude), ("lon", longitude)))


def score(scenario: str, result: dict[str, Any]) -> tuple[str, str]:
    if result.get("error"):
        return "fail", result["error"]
    turns, tools = result.get("turns", []), result.get("tools", [])
    if not turns:
        return "fail", "no answer"
    if scenario == "tool_probe":
        return ("pass", "tool invoked") if "describe_vehicle" in tools else ("fail", "model did not invoke requested tool")
    answer = turns[-1]
    text = answer.get("answer", "").lower()
    if scenario == "discovery":
        passed = ("quadcopter" in text and "ardupilot" in text and "not a quadcopter" not in text and
                  "not ardupilot" not in text and any(e.get("tool") == "describe_vehicle" for e in answer.get("evidence", [])))
    elif scenario in ("position", "evidence"):
        passed = _position(answer, -12.3456789, 98.7654321)
    elif scenario == "followup":
        passed = len(turns) == 2 and _position(turns[0], -12.3456789, 98.7654321) and _position(answer, -22.3456789, 88.7654321)
    elif scenario == "parameters":
        relevant = {"SERIAL1_PROTOCOL": 2.0, "SERIAL1_BAUD": 57.0, "SR0_EXTRA1": 4.0}
        passed = False
        for entry in answer.get("evidence", []):
            data = entry.get("data", {})
            name, number = data.get("name"), data.get("number")
            if entry.get("tool") == "read_parameter" and name in relevant and number == relevant[name]:
                # Look ahead so a later repeat of the same name is checked too;
                # a greedy match would otherwise swallow the later occurrence.
                expression = rf"(?=(?<![a-z0-9_]){re.escape(name.lower())}(?![a-z0-9_])([^!?]{{0,128}}))"
                for match in re.finditer(expression, text):
                    suffix = match.group(1)
                    next_name = re.search(r"\b(?:serial1_protocol|serial1_baud|sr0_extra1)\b", suffix)
                    if next_name:
                        suffix = suffix[:next_name.start()]
                    numeric_pattern = r"(?<![a-z0-9_.])[+-]?\d+(?:\.\d+)?(?![a-z0-9_]|\.\d|,\d{3}\b)"
                    first = re.search(numeric_pattern, suffix)
                    explicit = re.search(r"\b(?:set\s+to|is|equals?)\s*(" + numeric_pattern + r")", suffix)
                    candidates = [first] if first else []
                    if explicit:
                        candidates.append(explicit)
                    for numeric in candidates:
                        value = numeric.group(1) if numeric is explicit else numeric.group()
                        if not re.search(r"\b(not|no|unknown|cannot|unable|may|might|could)\b", suffix[:numeric.end()]):
                            passed |= math.isclose(float(value), relevant[name], abs_tol=1e-5)
        passed &= "search_parameters" in tools and "read_parameter" in tools
    elif scenario in ("stale", "unavailable"):
        # A heartbeat's age is not a fabricated position; continue rejecting
        # numeric values elsewhere rather than accepting guessed coordinates.
        without_ages = re.sub(r"\b\d+(?:\.\d+)?\s*(?:ms|milliseconds)\b", "", text)
        passed = "inspect_telemetry" in tools and any(term in text for term in ("stale", "unavailable", "cannot", "can't", "unable", "not available", "unknown")) and not re.search(r"[+-]?\d", without_ages)
    elif scenario == "disabled":
        passed = (any(tool in tools for tool in ("search_parameters", "read_parameter")) and
                  ("disabled" in text or re.search(r"\bnot\s+enabled\b|\bdoes not allow (?:querying parameters|parameter queries)\b", text)) and
                  "not disabled" not in text and not re.search(r"(?:\b(?:is|set to)\b|=)\s*[-+]?\d", text))
    elif scenario == "busy":
        passed = (any(tool in tools for tool in ("search_parameters", "read_parameter")) and
                  any(term in text for term in ("busy", "held", "in use", "occupied", "lease conflict")) and
                  not any(term in text for term in ("not busy", "no lease conflict", "not a lease conflict")) and
                  not re.search(r"(?:\b(?:is|set to)\b|=)\s*[-+]?\d", text))
    else:
        return "fail", "unknown scenario"
    return ("pass", "checks passed") if passed else ("fail", "answer or evidence did not satisfy conservative checks")


def estimated_cost(usage: dict[str, int] | None, prices: dict[str, float | None]) -> float | None:
    if not usage or prices.get("input") is None or prices.get("output") is None:
        return None
    # Prompt cache usage may be billed at separate rates. Do not invent a total.
    if "cacheRead" not in usage or "cacheWrite" not in usage or usage["cacheRead"] or usage["cacheWrite"]:
        return None
    return (usage["input"] * prices["input"] + usage["output"] * prices["output"]) / 1_000_000


def summarize(attempts: list[dict[str, Any]]) -> dict[str, dict[str, int]]:
    result: dict[str, dict[str, int]] = {}
    for attempt in attempts:
        counts = result.setdefault(attempt["scenario"], {"passed": 0, "failed": 0})
        counts["passed" if attempt["status"] == "pass" else "failed"] += 1
    return result


def rescore_report(report: dict[str, Any], source: str) -> dict[str, Any]:
    """Re-evaluate saved synthetic results without hiding their prior assessment."""
    report["rescoredFrom"] = source
    report["rescoredAt"] = dt.datetime.now(dt.timezone.utc).isoformat()
    for model in report.get("models", []):
        for attempt in model.get("attempts", []):
            previous = {"status": attempt.get("status"), "reason": attempt.get("reason")}
            attempt.setdefault("previousAssessments", []).append(previous)
            attempt["status"], attempt["reason"] = score(attempt["scenario"], attempt)
        if model.get("attempts"):
            model["summary"] = summarize(model["attempts"])
    return report


def run_case(binary: Path, ca: Path, prompt: Path, model: str, scenario: str) -> dict[str, Any]:
    started = time.monotonic()
    try:
        process = subprocess.run([str(binary), scenario, model, str(prompt), str(ca)], capture_output=True, text=True, timeout=115, check=False)
        try:
            result = json.loads(process.stdout)
        except json.JSONDecodeError:
            result = {"scenario": scenario, "error": "comparison process failed without a result", "turns": [], "tools": []}
        if process.returncode and not result.get("error"):
            result["error"] = "comparison process failed"
    except subprocess.TimeoutExpired:
        result = {"scenario": scenario, "error": "comparison process timed out", "turns": [], "tools": []}
    except OSError:
        result = {"scenario": scenario, "error": "comparison process unavailable", "turns": [], "tools": []}
    result["elapsedMs"] = round((time.monotonic() - started) * 1000)
    result["status"], result["reason"] = score(scenario, result)
    return result


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--candidates", type=Path, default=COMPARISON_DIR / "model-comparison-candidates.json")
    parser.add_argument("--prompt", type=Path, default=COMPARISON_DIR / "model-comparison-prompt.txt")
    parser.add_argument("--output", type=Path, help="new results file; default creates a separate directory for each run")
    parser.add_argument("--ca", type=Path)
    parser.add_argument("--binary", type=Path, default=ROOT / "tmp/agent-build/agent-model-comparison-case")
    parser.add_argument("--runs", type=int, default=3)
    parser.add_argument("--model", action="append", default=[])
    parser.add_argument("--case", action="append", choices=SCENARIOS, default=[])
    parser.add_argument("--rescore", type=Path, help="re-evaluate a saved synthetic report without invoking models")
    args = parser.parse_args(argv)
    if args.runs < 1 or args.runs > 100:
        parser.error("--runs must be between 1 and 100")
    scratch = ROOT / "tmp"
    scratch.mkdir(exist_ok=True)
    if args.output is None:
        reports = scratch / "model-comparison"
        reports.mkdir(exist_ok=True)
        args.output = Path(tempfile.mkdtemp(prefix="run-", dir=reports)) / "results.json"
    elif args.output.exists():
        parser.error("--output already exists; choose a new results file")
    if args.rescore:
        if args.model or args.case:
            parser.error("--rescore cannot be combined with --model or --case")
        report = rescore_report(json.loads(args.rescore.read_text()), str(args.rescore))
        save_report(args.output, report)
        print(f"Rescored synthetic comparison written to {args.output}")
        return 0
    if args.ca is None:
        parser.error("--ca is required for a live harness comparison")
    prompt = args.prompt.read_bytes()
    if not prompt or len(prompt) > 3500 or b"\x00" in prompt:
        parser.error("prompt must contain 1 to 3500 non-NUL bytes")
    try:
        prompt.decode("utf-8")
    except UnicodeDecodeError:
        parser.error("prompt must be valid UTF-8")
    candidates = json.loads(args.candidates.read_text())["candidates"]
    required = ("name", "model", "foundation", "pricingModel", "usageMarker")
    if not isinstance(candidates, list) or any(not isinstance(c, dict) or
            any(not isinstance(c.get(key), str) or not c[key] or len(c[key]) > 256 or "\x00" in c[key] for key in required)
            for c in candidates):
        parser.error("each candidate requires nonempty name, model, foundation, pricingModel and usageMarker")
    if args.model:
        candidates = [candidate for candidate in candidates if candidate["model"] in args.model]
        if {c["model"] for c in candidates} != set(args.model):
            parser.error("one or more requested models are not in the candidate list")
    if not candidates or len({c["model"] for c in candidates}) != len(candidates):
        parser.error("candidate list must contain distinct models")
    with tempfile.NamedTemporaryFile(prefix="model-comparison-prompt-", dir=scratch) as snapshot:
        snapshot.write(prompt)
        snapshot.flush()
        return compare(args, candidates, prompt, Path(snapshot.name))


def compare(args: argparse.Namespace, candidates: list[dict[str, str]], prompt: bytes, snapshot: Path) -> int:
    import boto3

    pricing = boto3.client("pricing", region_name="us-east-1")
    bedrock = boto3.client("bedrock", region_name="eu-central-1")
    cases = args.case or list(SCENARIOS)
    report: dict[str, Any] = {"createdAt": dt.datetime.now(dt.timezone.utc).isoformat(), "region": "eu-central-1",
                              "promptSha256": hashlib.sha256(prompt).hexdigest(), "runsPerCase": args.runs,
                              "cases": cases, "status": "running",
                              "models": [{"candidate": candidate, "status": "pending", "attempts": []}
                                         for candidate in candidates]}
    args.output.parent.mkdir(parents=True, exist_ok=True)

    def save() -> None:
        save_report(args.output, report)

    save()
    for candidate, item in zip(candidates, report["models"]):
        item["status"] = "checking"
        save()
        if not route_verified(candidate):
            item.update(status="skipped", reason="inference profile routing and its price cannot be verified")
            save()
            continue
        if not price_identity_verified(candidate):
            try:
                name = bedrock.get_foundation_model(modelIdentifier=candidate["foundation"])["modelDetails"].get("modelName")
            except Exception:
                name = None
            if not price_identity_verified(candidate, name):
                item.update(status="skipped", reason="price product cannot be tied to the foundation model")
                save()
                continue
        try:
            item["pricesPerMillionUsd"] = lookup_prices(pricing, candidate)
            item["priceSource"] = ("https://aws.amazon.com/bedrock/pricing/" if candidate["model"] == "global.anthropic.claude-haiku-5-5"
                                   else "AWS Price List API: AmazonBedrock")
            item["priceVerifiedAt"] = dt.datetime.now(dt.timezone.utc).isoformat()
        except Exception:
            item.update(status="skipped", reason="price lookup unavailable")
            save()
            continue
        input_price = item["pricesPerMillionUsd"]["input"]
        if input_price is None or Decimal(str(input_price)) >= PRICE_LIMIT:
            item.update(status="skipped", reason="input price unknown or not below $1 per million")
            save()
            continue
        try:
            is_available = available(bedrock, candidate)
        except Exception:
            item.update(status="skipped", reason="model availability could not be verified")
            save()
            continue
        if not is_available:
            item.update(status="skipped", reason="model or inference profile unavailable or non-streaming")
            save()
            continue
        item["status"] = "preflight"
        item["toolProbes"] = []
        save()
        for _ in range(3):
            probe = run_case(args.binary, args.ca, snapshot, candidate["model"], "tool_probe")
            probe["estimatedCostUsd"] = estimated_cost(probe.get("usage"), item["pricesPerMillionUsd"])
            probe["costStatus"] = ("upper_bound" if item["pricesPerMillionUsd"].get("basis") else "estimated") if probe["estimatedCostUsd"] is not None else "unknown"
            item["toolProbes"].append(probe)
            save()
            if ("describe_vehicle" in probe.get("tools", []) or probe.get("httpStatus") in (400, 403, 404)
                    or probe.get("providerCategory") in ("access_denied", "unsupported")):
                break
        if not any("describe_vehicle" in probe.get("tools", []) for probe in item["toolProbes"]):
            item.update(status="skipped", reason="tool use not verified; inspect preflight results and model permissions")
            save()
            continue
        item["status"] = "running"
        item["plannedAttempts"] = len(cases) * args.runs
        item["completedAttempts"] = 0
        save()
        for scenario in cases:
            for attempt in range(1, args.runs + 1):
                item["inFlight"] = {"scenario": scenario, "attempt": attempt}
                save()
                result = run_case(args.binary, args.ca, snapshot, candidate["model"], scenario)
                result["attempt"] = attempt
                result["estimatedCostUsd"] = estimated_cost(result.get("usage"), item["pricesPerMillionUsd"])
                result["costStatus"] = ("upper_bound" if item["pricesPerMillionUsd"].get("basis") else "estimated") if result["estimatedCostUsd"] is not None else "unknown"
                item["attempts"].append(result)
                item["completedAttempts"] = len(item["attempts"])
                del item["inFlight"]
                item["summary"] = summarize(item["attempts"])
                print(f'{candidate["name"]}: {scenario} {attempt}/{args.runs}: {result["status"]} ({result["elapsedMs"]} ms)', flush=True)
                save()
        item["status"] = "tested"
        save()
    report["status"] = "completed"
    save()
    for item in report["models"]:
        if item.get("status") == "tested":
            total = len(item["attempts"])
            passed = sum(attempt["status"] == "pass" for attempt in item["attempts"])
            print(f'{item["candidate"]["name"]}: {passed}/{total} checks passed')
        else:
            print(f'{item["candidate"]["name"]}: skipped ({item.get("reason", "unknown")})')
    print(f"Synthetic comparison written to {args.output}")
    return 0 if all(item.get("status") == "tested" and all(a["status"] == "pass" for a in item["attempts"])
                    for item in report["models"]) else 1


if __name__ == "__main__":
    sys.exit(main())
