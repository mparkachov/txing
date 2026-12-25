import contextlib
import io
import json
import unittest
import urllib.error
from unittest.mock import patch

if __package__:
    from . import mcp_telemetry_probe as probe
else:
    import mcp_telemetry_probe as probe


TUNNEL_ID = "tunnel_" + "a" * 32


def completed_response(tool_output="mode=STABILIZE armed=False position=SYNTHETIC_PRIVATE"):
    return {
        "status": "completed",
        "model": probe.MODEL,
        "usage": {"input_tokens": 40, "output_tokens": 15},
        "output": [
            {"type": "mcp_list_tools", "server_label": probe.SERVER, "tools": [{"name": probe.TOOL}]},
            {"type": "mcp_call", "server_label": probe.SERVER, "name": probe.TOOL, "output": tool_output},
            {"type": "message", "role": "assistant", "status": "completed", "content": [
                {"type": "output_text", "text": '{"armed":false,"mode":"Stabilize"}'},
            ]},
        ],
    }


class McpTelemetryProbeTests(unittest.TestCase):
    def test_request_exposes_only_passive_tool(self):
        request = probe.build_request(TUNNEL_ID)
        self.assertEqual(request["model"], probe.MODEL)
        self.assertIs(request["store"], False)
        self.assertEqual(request["tools"], [{
            "type": "mcp", "server_label": probe.SERVER, "tunnel_id": TUNNEL_ID,
            "allowed_tools": ["get_status"], "require_approval": "never",
        }])

    def test_call_requires_discovery_of_only_the_allowed_tool(self):
        response = completed_response()
        response["output"][0]["tools"].append({"name": "other_tool"})
        self.assertEqual(probe.check_response(response, {}, None), "unexpected_tool_list")
        response["output"].pop(0)
        self.assertEqual(probe.check_response(response, {}, None), "tool_discovery_failed")

    def test_rejects_failed_and_unapproved_tool_calls(self):
        response = completed_response()
        call = response["output"][1]
        call["error"] = "SYNTHETIC_PRIVATE"
        self.assertEqual(probe.check_response(response, {}, None), "tool_call_failed")
        response["output"][1] = {"type": "mcp_approval_request"}
        self.assertEqual(probe.check_response(response, {}, None), "approval_required")

    def test_tool_status_accepts_mcp_text_envelope_and_structured_content(self):
        payloads = (
            {"content": [{"type": "text", "text": "armed=no mode=STABILIZE"}]},
            {"structuredContent": {"armed": False, "mode": "STABILIZE"}},
            [{"type": "text", "text": '{"armed":false,"mode":"STABILIZE"}'}],
        )
        for payload in payloads:
            with self.subTest(payload=payload):
                self.assertEqual(probe.tool_status(json.dumps(payload)), (False, "STABILIZE"))
        for missing in ("mode= armed=false", "mode=unknown armed=false", "mode=GUIDED"):
            self.assertIsNone(probe.tool_status(missing))

    def test_reference_and_answer_must_match_the_actual_tool(self):
        response = completed_response()
        report = {}
        self.assertEqual(probe.check_response(response, report, (False, "STABILIZE")), "pass")
        self.assertIs(report["reference_matches_tool"], True)
        self.assertEqual(probe.check_response(response, {}, (True, "STABILIZE")), "observer_disagreement")
        response["output"][2]["content"][0]["text"] = '{"armed":true,"mode":"Stabilize"}'
        self.assertEqual(probe.check_response(response, {}, None), "answer_tool_disagreement")

    def test_cli_reports_verdict_without_provider_payload_or_credentials(self):
        response = io.BytesIO(json.dumps(completed_response()).encode())
        response.status = 200
        out = io.StringIO()
        with patch.dict(probe.os.environ, {
            "OPENAI_API_KEY": "SYNTHETIC_SECRET",
            "TXING_MCP_TUNNEL_ID": TUNNEL_ID,
        }, clear=True), patch.object(probe.urllib.request, "build_opener") as opener, contextlib.redirect_stdout(out):
            opener.return_value.open.return_value = response
            self.assertEqual(probe.main(["fake"]), 0)
        request = opener.return_value.open.call_args.args[0]
        self.assertEqual(request.full_url, "https://api.openai.com/v1/responses")
        report = json.loads(out.getvalue())
        self.assertEqual(report["outcome"], "pass")
        self.assertTrue(report["answer_matches_tool"])
        for value in ("SYNTHETIC_PRIVATE", "SYNTHETIC_SECRET", "STABILIZE", TUNNEL_ID):
            self.assertNotIn(value, out.getvalue())

    def test_cli_http_failure_omits_response_body(self):
        response = io.BytesIO(b"SYNTHETIC_PRIVATE")
        error = urllib.error.HTTPError("https://api.openai.com/v1/responses", 403, "denied", {}, response)
        out = io.StringIO()
        with patch.dict(probe.os.environ, {
            "OPENAI_API_KEY": "SYNTHETIC_SECRET",
            "TXING_MCP_TUNNEL_ID": TUNNEL_ID,
        }, clear=True), patch.object(probe.urllib.request, "build_opener") as opener, contextlib.redirect_stdout(out):
            opener.return_value.open.side_effect = error
            self.assertEqual(probe.main(["fake"]), 1)
        self.assertEqual(json.loads(out.getvalue())["http_status"], 403)
        self.assertNotIn("SYNTHETIC_PRIVATE", out.getvalue())


if __name__ == "__main__":
    unittest.main()
