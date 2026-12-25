"""Real native executable argument/bind failures; never contacts AWS/devices."""
import os
from pathlib import Path
import socket
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
BINARY = ROOT / "tmp/agent-build/txing-agent"


class ManualCliTests(unittest.TestCase):
    def invoke(self, *args, env=None):
        return subprocess.run([str(BINARY), *args], capture_output=True, text=True,
                              timeout=3, env=env, cwd=ROOT)

    def test_help_describes_default_ports_and_explicit_control(self):
        result = self.invoke("--help")
        self.assertEqual(result.returncode, 0)
        for text in ("[udp-port]", "[--control]", "127.0.0.1:14551", "127.0.0.1:14550", "observation by default"):
            self.assertIn(text, result.stdout)
        self.assertIn("--attach <thing-id>", result.stdout)

    def test_invalid_ports_fail_before_ca_credentials_or_network(self):
        for value in ("0", "65536", "-1", "abc", "1.5", "99999999999999999999"):
            with self.subTest(value=value):
                result = self.invoke("fixture", value, "--control")
                self.assertEqual(result.returncode, 2)
                self.assertIn("UDP port must be an integer from 1 to 65535", result.stderr)
        result = self.invoke("fixture", "--qgc-port", "0")
        self.assertEqual(result.returncode, 2)
        self.assertIn("UDP port", result.stderr)

    def test_live_probe_rejects_mixed_modes_before_network(self):
        for args in (("fixture", "--live-poc", "telemetry", "--control"),
                     ("fixture", "--live-poc", "telemetry", "--local-chat"),
                     ("fixture", "--live-poc", "video", "--live-poc-withhold-camera", "--control"),
                     ("--attach", "fixture", "--live-poc", "telemetry"),
                     ("--attach", "fixture", "--live-poc", "video", "--live-poc-withhold-camera"),
                     ("fixture", "--live-poc-model", "astra"),
                     ("fixture", "--live-poc", "telemetry", "--live-poc-model", "other"),
                     ("fixture", "--live-poc", "telemetry", "--live-poc-media", "direct"),
                     ("fixture", "--live-poc", "video", "--live-poc-withhold-camera", "--live-poc-media", "bad"),
                     ("fixture", "--live-poc", "video", "--live-poc-landmark", "orange tower", "--live-poc-interrupt-signaling"),
                     ("fixture", "--live-poc", "video", "--live-poc-withhold-camera", "--live-poc-media", "direct", "--live-poc-interrupt-signaling"),
                     ("fixture", "--live-poc", "video"),
                     ("fixture", "--live-poc", "video", "--live-poc-landmark", "tower"),
                     ("fixture", "--live-poc", "video", "--live-poc-landmark", "orange tower", "--live-poc-withhold-camera"),
                     ("fixture", "--live-poc", "telemetry", "--live-poc-withhold-camera")):
            with self.subTest(args=args):
                result = self.invoke(*args, env={**os.environ, "OPENAI_API_KEY": "", "TXING_MCP_TUNNEL_ID": ""})
                self.assertEqual(result.returncode, 2)
                self.assertNotIn("require OPENAI_API_KEY and TXING_MCP_TUNNEL_ID", result.stderr)

    def test_live_probe_requires_local_provider_configuration(self):
        env = {**os.environ, "OPENAI_API_KEY": "", "TXING_MCP_TUNNEL_ID": ""}
        for args in (("telemetry",), ("telemetry", "--live-poc-model", "astra"),
                     ("video", "--live-poc-landmark", "orange tower"),
                     ("video", "--live-poc-withhold-camera", "--live-poc-media", "direct"),
                     ("video", "--live-poc-landmark", "orange tower", "--live-poc-media", "direct", "--live-poc-interrupt-signaling")):
            result = self.invoke("fixture", "--live-poc", *args, env=env)
            self.assertEqual(result.returncode, 2)
            self.assertIn("require OPENAI_API_KEY and TXING_MCP_TUNNEL_ID", result.stderr)

    def test_live_chat_requires_local_observation_and_credentials(self):
        env = {**os.environ, "OPENAI_API_KEY": "", "TXING_MCP_TUNNEL_ID": ""}
        for args in (("--chat-provider", "live-luna"),
                     ("--local-chat", "--chat-provider", "live-luna", "--control"),
                     ("--local-chat", "--chat-provider", "live-luna", "--live-poc", "telemetry"),
                     ("--local-chat", "--chat-media", "direct"),
                     ("--local-chat", "--chat-provider", "live-luna", "--chat-media", "relay"),
                     ("--local-chat", "--chat-provider", "other")):
            with self.subTest(args=args):
                result = self.invoke("fixture", *args, env=env)
                self.assertEqual(result.returncode, 2)
                self.assertNotIn("require OPENAI_API_KEY", result.stderr)
        for media_args in ((), ("--chat-media", "direct")):
            result = self.invoke("fixture", "--local-chat", "--chat-provider", "live-luna", *media_args, env=env)
            self.assertEqual(result.returncode, 2)
            self.assertIn("Live chat requires OPENAI_API_KEY and TXING_MCP_TUNNEL_ID", result.stderr)

    def test_occupied_port_precedes_sdk_configuration_reads(self):
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="manual-cli-") as directory:
            # Any accidental AWS configuration read would block and fail the
            # subprocess deadline instead of performing a real API request.
            config, credentials = Path(directory) / "config", Path(directory) / "credentials"
            os.mkfifo(config)
            os.mkfifo(credentials)
            env = {**os.environ, "AWS_CONFIG_FILE": str(config),
                   "AWS_SHARED_CREDENTIALS_FILE": str(credentials), "AWS_EC2_METADATA_DISABLED": "true"}
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as occupied:
                occupied.bind(("127.0.0.1", 0))
                port = occupied.getsockname()[1]
                result = self.invoke("fixture", str(port), "--control", "--ca",
                                     str(ROOT / "agent/probe/hooks.json"), env=env)
                self.assertEqual(result.returncode, 2)
                self.assertIn(f"bind 127.0.0.1:{port}", result.stderr)
                self.assertIn("choose another [udp-port]", result.stderr)
                attached = self.invoke("--attach", "fixture", str(port), "--control", "--ca",
                                       str(ROOT / "agent/probe/hooks.json"), env=env)
                self.assertEqual(attached.returncode, 2)
                self.assertIn(f"bind 127.0.0.1:{port}", attached.stderr)

    def test_endpoint_cannot_be_the_listener(self):
        result = self.invoke("fixture", "16051", "--qgc-port", "16051", "--ca",
                             str(ROOT / "agent/probe/hooks.json"))
        self.assertEqual(result.returncode, 2)
        self.assertIn("must use different UDP ports", result.stderr)
