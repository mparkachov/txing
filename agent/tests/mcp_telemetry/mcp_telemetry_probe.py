#!/usr/bin/env python3
"""Verify a passive Luna and MAVLink MCP call without printing its payloads."""

import argparse
import json
import os
import re
import time
import urllib.error
import urllib.request

MODEL = "gpt-6-luna"
SERVER = "virtual_quad_telemetry"
TOOL = "get_status"
RESPONSE_LIMIT = 256 * 1024


class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        return None


def build_request(tunnel_id):
    return {
        "model": MODEL,
        "store": False,
        "max_output_tokens": 1024,
        "max_tool_calls": 1,
        "parallel_tool_calls": False,
        "tools": [{
            "type": "mcp",
            "server_label": SERVER,
            "tunnel_id": tunnel_id,
            "allowed_tools": [TOOL],
            "require_approval": "never",
        }],
        "input": (
            "Call get_status once. Report only the explicit armed state and current flight mode "
            "from that answer. Use null for any field that is missing, unknown, or unavailable."
        ),
        "text": {"format": {
            "type": "json_schema",
            "name": "vehicle_status",
            "strict": True,
            "schema": {
                "type": "object",
                "properties": {"armed": {"type": ["boolean", "null"]}, "mode": {"type": ["string", "null"]}},
                "required": ["armed", "mode"],
                "additionalProperties": False,
            },
        }},
    }


def status_fields(armed, mode):
    if not isinstance(armed, bool) or not isinstance(mode, str):
        return None
    mode = mode.strip().upper().replace(" ", "_").replace("-", "_")
    if not re.fullmatch(r"[A-Z][A-Z_0-9]{0,30}", mode):
        return None
    if mode.startswith(("UNKNOWN", "UNAVAILABLE", "MODE_")) or mode in {"NONE", "NULL", "N_A", "NA"}:
        return None
    return armed, mode


def tool_status(output):
    if not isinstance(output, str):
        return None
    try:
        value = json.loads(output)
    except ValueError:
        value = output
    if isinstance(value, dict):
        if value.get("isError") or value.get("error"):
            return None
        if "structuredContent" in value:
            value = value["structuredContent"]
        elif "content" in value:
            value = value["content"]
    if isinstance(value, list):
        if len(value) != 1 or not isinstance(value[0], dict) or value[0].get("type") != "text":
            return None
        value = value[0].get("text")
        if isinstance(value, str) and value.lstrip().startswith("{"):
            try:
                value = json.loads(value)
            except ValueError:
                return None
    if isinstance(value, dict):
        if value.get("isError") or value.get("error"):
            return None
        return status_fields(value.get("armed"), value.get("mode"))
    if not isinstance(value, str):
        return None
    # mavlink-mcp's text tool reports named fields. Require explicit,
    # unambiguous fields instead of extracting a mode from arbitrary prose.
    modes = re.findall(r"(?im)(?:^|[\s,])mode[ \t]*[=:][ \t]*([a-z][\w-]*)(?=$|[\s,])", value)
    armed = re.findall(r"(?im)(?:^|[\s,])armed[ \t]*[=:][ \t]*(true|false|yes|no)(?=$|[\s,])", value)
    if len(modes) != 1 or len(armed) != 1:
        return None
    return status_fields(armed[0].lower() in {"true", "yes"}, modes[0])


def check_response(response, report, reference):
    if not isinstance(response, dict) or response.get("status") != "completed":
        return "response_incomplete"
    model = response.get("model")
    if not isinstance(model, str) or not re.fullmatch(r"gpt-6-luna(?:-\d{4}-\d{2}-\d{2})?", model):
        return "unexpected_model"
    report["model"] = model
    usage = response.get("usage")
    if isinstance(usage, dict):
        for field in ("input_tokens", "output_tokens"):
            if type(usage.get(field)) is int and usage[field] >= 0:
                report[field] = usage[field]
    items = response.get("output")
    if not isinstance(items, list) or not all(isinstance(item, dict) for item in items):
        return "invalid_output"
    lists = [item for item in items if item.get("type") == "mcp_list_tools"]
    if len(lists) != 1 or lists[0].get("server_label") != SERVER or lists[0].get("error"):
        return "tool_discovery_failed"
    tools = lists[0].get("tools")
    if not isinstance(tools, list) or len(tools) != 1 or not isinstance(tools[0], dict) or tools[0].get("name") != TOOL:
        return "unexpected_tool_list"
    report["discovered"] = True
    calls = [item for item in items if item.get("type") == "mcp_call"]
    report["tool_calls"] = len(calls)
    if any(item.get("type") == "mcp_approval_request" for item in items):
        return "approval_required"
    if len(calls) != 1 or calls[0].get("server_label") != SERVER or calls[0].get("name") != TOOL:
        return "unexpected_tool_call"
    call = calls[0]
    if call.get("error") or call.get("approval_request_id") or call.get("status", "completed") != "completed":
        return "tool_call_failed"
    observed = tool_status(call.get("output"))
    if observed is None:
        return "tool_status_unavailable"
    report["tool_status_available"] = True
    messages = [item for item in items if item.get("type") == "message" and item.get("role") == "assistant"]
    if len(messages) != 1 or messages[0].get("status") != "completed" or items.index(messages[0]) < items.index(call):
        return "answer_unavailable"
    content = messages[0].get("content")
    if not isinstance(content, list) or len(content) != 1 or not isinstance(content[0], dict):
        return "answer_unavailable"
    part = content[0]
    if part.get("type") != "output_text" or not isinstance(part.get("text"), str):
        return "answer_unavailable"
    try:
        answer = json.loads(part["text"])
    except ValueError:
        return "answer_invalid"
    if not isinstance(answer, dict) or set(answer) != {"armed", "mode"}:
        return "answer_invalid"
    if status_fields(answer["armed"], answer["mode"]) != observed:
        return "answer_tool_disagreement"
    report["answer_matches_tool"] = True
    if reference is not None:
        report["reference_matches_tool"] = observed == reference
        if observed != reference:
            return "observer_disagreement"
    return "pass"


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("backend", choices=("fake", "virtual-quad"), help="the operator-selected tunnel backend")
    parser.add_argument("--observer-armed", choices=("true", "false"))
    parser.add_argument("--observer-mode")
    args = parser.parse_args(argv)
    reference = None
    if args.backend == "virtual-quad":
        if args.observer_armed is not None:
            reference = status_fields(args.observer_armed == "true", args.observer_mode)
        if reference is None:
            parser.error("virtual-quad requires both current independent observer fields")
    elif args.observer_armed is not None or args.observer_mode is not None:
        parser.error("observer fields apply only to virtual-quad")

    api_key = os.environ.get("OPENAI_API_KEY", "")
    tunnel_id = os.environ.get("TXING_MCP_TUNNEL_ID", "")
    if not api_key or any(character.isspace() for character in api_key):
        parser.error("set OPENAI_API_KEY in the local environment")
    if not re.fullmatch(r"tunnel_[a-z0-9]{32}", tunnel_id):
        parser.error("set TXING_MCP_TUNNEL_ID in the local environment")
    request = urllib.request.Request(
        "https://api.openai.com/v1/responses",
        data=json.dumps(build_request(tunnel_id)).encode(),
        headers={"Authorization": f"Bearer {api_key}", "Content-Type": "application/json"},
    )
    report = {"backend": args.backend, "model": MODEL, "tool": TOOL}
    started = time.monotonic()
    try:
        with urllib.request.build_opener(NoRedirect()).open(request, timeout=60) as response:
            report["http_status"] = response.status
            body = response.read(RESPONSE_LIMIT + 1)
        if len(body) > RESPONSE_LIMIT:
            outcome = "response_too_large"
        else:
            outcome = check_response(json.loads(body), report, reference)
    except urllib.error.HTTPError as error:
        report["http_status"] = error.code
        error.close()
        outcome = "http_error"
    except OSError:
        outcome = "transport_error"
    except ValueError:
        outcome = "invalid_response"
    report.update(outcome=outcome, elapsed_ms=round((time.monotonic() - started) * 1000))
    print(json.dumps(report))
    return 0 if outcome == "pass" else 1


if __name__ == "__main__":
    raise SystemExit(main())
