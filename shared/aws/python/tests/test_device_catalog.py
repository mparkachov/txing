from __future__ import annotations

import json
from pathlib import Path
import tempfile
import tomllib
import unittest
from unittest.mock import patch

from aws.device_catalog import (
    DeviceManifestError,
    DeviceTypeNotFoundError,
    discover_repo_root,
    list_loadable_device_types,
    load_device_manifest,
)
from aws.thing_capabilities import capabilities_for_thing_type, load_thing_type_capabilities


REPO_ROOT = Path(__file__).resolve().parents[4]


class DeviceCatalogTests(unittest.TestCase):
    def test_discovers_repo_root_from_test_file(self) -> None:
        self.assertEqual(discover_repo_root(Path(__file__)), REPO_ROOT)

    def test_lists_only_loadable_device_types(self) -> None:
        self.assertEqual(
            list_loadable_device_types(repo_root=REPO_ROOT),
            ["cloud-mcu", "cyberbrick", "mac", "power", "power-nrf", "power-si", "tbot", "unit", "virtual-quad", "weather"],
        )

    def test_loads_unit_manifest(self) -> None:
        manifest = load_device_manifest("unit", repo_root=REPO_ROOT)

        self.assertEqual(manifest.type, "unit")
        self.assertEqual(manifest.device_name, "bot")
        self.assertEqual(manifest.display_name, "Bot")
        self.assertEqual(
            manifest.capabilities,
            ("sparkplug", "ble", "power", "board", "mcp", "video"),
        )
        self.assertEqual(manifest.compatible_rig_types, ("raspi",))
        self.assertEqual(
            manifest.shadow_schema,
            REPO_ROOT / "devices" / "unit" / "aws" / "sparkplug-shadow.schema.json",
        )
        self.assertEqual(
            manifest.default_shadow,
            REPO_ROOT / "devices" / "unit" / "aws" / "default-sparkplug-shadow.json",
        )
        self.assertEqual(
            manifest.render_board_video_channel_name(device_id="unit-a7k2p9"),
            "unit-a7k2p9-board-video",
        )
        self.assertEqual(
            manifest.shadow_contract("board").default,
            REPO_ROOT / "devices" / "unit" / "aws" / "default-board-shadow.json",
        )
        self.assertEqual(manifest.web_adapter, "web/unit-adapter.tsx")

    def test_loads_tbot_manifest_with_mavlink_board_and_thread_contracts(self) -> None:
        manifest = load_device_manifest("tbot", repo_root=REPO_ROOT)

        self.assertEqual(manifest.type, "tbot")
        self.assertEqual(manifest.device_name, "tbot")
        self.assertEqual(manifest.display_name, "TBot")
        self.assertEqual(
            manifest.capabilities,
            ("sparkplug", "thread", "power", "board", "mavlink", "video", "agent"),
        )
        self.assertEqual(manifest.compatible_rig_types, ("raspi",))
        self.assertEqual(manifest.redcon_command_levels, (4, 3, 2, 1))
        self.assertEqual(
            manifest.redcon_rules,
            {
                1: ("sparkplug", "thread", "power", "board", "mavlink", "video"),
                2: ("sparkplug", "thread", "power", "board", "mavlink"),
                3: ("sparkplug", "thread", "power"),
                4: ("sparkplug", "thread"),
            },
        )
        self.assertEqual(
            [contract.name for contract in manifest.shadows.values()],
            ["sparkplug", "thread", "power", "board", "mavlink", "video", "agent"],
        )
        self.assertIn("agent", manifest.capabilities)
        agent_default = json.loads(manifest.load_default_shadow_bytes("agent"))
        self.assertEqual(agent_default["state"]["reported"]["lifecycle"], {"state": "stopped"})
        self.assertIsNone(agent_default["state"]["reported"]["run"])
        self.assertIsNone(agent_default["state"]["reported"]["endpoint"])
        self.assertEqual(
            manifest.render_board_video_channel_name(device_id="tbot-a1"),
            "tbot-a1-board-video",
        )
        self.assertEqual(manifest.redcon_metric_rules, {})
        self.assertEqual(
            manifest.render_mavlink_channel_name(device_id="tbot-a1"),
            "tbot-a1-mavlink",
        )
        self.assertEqual(manifest.web_adapter, "web/tbot-adapter.tsx")
        for shadow_name in manifest.shadows:
            contract = manifest.shadow_contract(shadow_name)
            self.assertIsInstance(json.loads(contract.schema.read_text(encoding="utf-8")), dict)
            self.assertIsInstance(json.loads(contract.default.read_text(encoding="utf-8")), dict)

    def test_loads_cyberbrick_manifest_with_mavlink_contract(self) -> None:
        manifest = load_device_manifest("cyberbrick", repo_root=REPO_ROOT)

        self.assertEqual(manifest.type, "cyberbrick")
        self.assertEqual(manifest.device_name, "cyberbrick")
        self.assertEqual(manifest.display_name, "Cyberbrick")
        self.assertEqual(
            manifest.capabilities,
            ("sparkplug", "ble", "power", "board", "mavlink", "video"),
        )
        self.assertEqual(manifest.compatible_rig_types, ("raspi",))
        self.assertEqual(manifest.redcon_command_levels, (4, 3, 2, 1))
        self.assertEqual(
            manifest.redcon_rules,
            {
                1: ("sparkplug", "ble", "power", "board", "mavlink", "video"),
                2: ("sparkplug", "ble", "power", "board", "mavlink"),
                3: ("sparkplug", "ble", "power"),
                4: ("sparkplug", "ble"),
            },
        )
        self.assertEqual(manifest.redcon_metric_rules, {})
        self.assertEqual(
            [contract.name for contract in manifest.shadows.values()],
            ["sparkplug", "ble", "power", "board", "mavlink", "video"],
        )
        self.assertEqual(
            manifest.render_board_video_channel_name(device_id="cyberbrick-a1"),
            "cyberbrick-a1-board-video",
        )
        self.assertEqual(
            manifest.render_mavlink_channel_name(device_id="cyberbrick-a1"),
            "cyberbrick-a1-mavlink",
        )
        self.assertEqual(manifest.web_adapter, "web/cyberbrick-adapter.tsx")
        for shadow_name in manifest.capabilities:
            contract = manifest.shadow_contract(shadow_name)
            self.assertIsInstance(json.loads(contract.schema.read_text(encoding="utf-8")), dict)
            self.assertIsInstance(json.loads(contract.default.read_text(encoding="utf-8")), dict)

    def test_agent_requires_a_supported_delegation_model(self) -> None:
        def load(device_type, model):
            source = REPO_ROOT / "devices" / device_type / "manifest.toml"
            raw = tomllib.loads(source.read_text(encoding="utf-8"))
            if model is None:
                raw.pop("agent", None)
            else:
                raw["agent"] = {"delegation_model": model}
            with patch("aws.device_catalog.tomllib.loads", return_value=raw):
                return load_device_manifest(device_type, repo_root=REPO_ROOT)

        for device in ("tbot", "virtual-quad"):
            manifest = load_device_manifest(device, repo_root=REPO_ROOT)
            self.assertEqual(manifest.agent_delegation_model, "gpt-6.3-astra")
            with self.assertRaises(DeviceManifestError):
                load(device, None)
        for model in ("gpt-6.3-astra", "gpt-6-luna"):
            self.assertEqual(load("virtual-quad", model).agent_delegation_model, model)
        for model in ("", "astra", 123):
            with self.subTest(model=model), self.assertRaises(DeviceManifestError):
                load("virtual-quad", model)
        with self.assertRaisesRegex(DeviceManifestError, "require the 'agent' capability"):
            load("unit", "gpt-6-luna")

    def test_loads_cloud_mcu_manifest(self) -> None:
        manifest = load_device_manifest("cloud-mcu", repo_root=REPO_ROOT)

        self.assertEqual(manifest.type, "cloud-mcu")
        self.assertEqual(manifest.device_name, "cloud")
        self.assertEqual(manifest.display_name, "Cloud MCU")
        self.assertEqual(manifest.capabilities, ("sparkplug", "sqs", "power", "ecs"))
        self.assertEqual(manifest.compatible_rig_types, ("cloud",))
        self.assertEqual(
            [contract.name for contract in manifest.shadows.values()],
            ["sparkplug", "sqs", "power", "ecs"],
        )
        self.assertEqual(manifest.render_board_video_channel_name(device_id="cloud"), None)
        self.assertEqual(manifest.web_adapter, "web/cloud-mcu-adapter.tsx")
        for shadow_name in ("sparkplug", "sqs", "power", "ecs"):
            contract = manifest.shadow_contract(shadow_name)
            self.assertIsInstance(json.loads(contract.schema.read_text(encoding="utf-8")), dict)
            self.assertIsInstance(json.loads(contract.default.read_text(encoding="utf-8")), dict)

    def test_loads_weather_manifest(self) -> None:
        manifest = load_device_manifest("weather", repo_root=REPO_ROOT)

        self.assertEqual(manifest.type, "weather")
        self.assertEqual(manifest.device_name, "outside")
        self.assertEqual(manifest.display_name, "Weather")
        self.assertEqual(manifest.capabilities, ("sparkplug", "ble", "power", "weather"))
        self.assertEqual(manifest.compatible_rig_types, ("raspi",))
        self.assertEqual(manifest.render_board_video_channel_name(device_id="outside"), None)
        self.assertEqual(manifest.web_adapter, "web/weather-adapter.tsx")

    def test_loads_power_si_manifest(self) -> None:
        manifest = load_device_manifest("power-si", repo_root=REPO_ROOT)

        self.assertEqual(manifest.type, "power-si")
        self.assertEqual(manifest.device_name, "power-si")
        self.assertEqual(manifest.display_name, "Power SI")
        self.assertEqual(manifest.capabilities, ("sparkplug", "thread", "power"))
        self.assertEqual(manifest.compatible_rig_types, ("raspi",))
        self.assertEqual(manifest.redcon_command_levels, (4, 3))
        self.assertEqual(
            manifest.redcon_rules,
            {
                3: ("sparkplug", "thread", "power"),
                4: ("sparkplug", "thread"),
            },
        )
        self.assertEqual(
            [contract.name for contract in manifest.shadows.values()],
            ["sparkplug", "thread", "power"],
        )
        self.assertEqual(manifest.render_board_video_channel_name(device_id="power-si-a1"), None)
        self.assertEqual(manifest.web_adapter, "web/power-si-adapter.tsx")
        for shadow_name in ("sparkplug", "thread", "power"):
            contract = manifest.shadow_contract(shadow_name)
            self.assertIsInstance(json.loads(contract.schema.read_text(encoding="utf-8")), dict)
            self.assertIsInstance(json.loads(contract.default.read_text(encoding="utf-8")), dict)

    def test_loads_power_nrf_manifest(self) -> None:
        manifest = load_device_manifest("power-nrf", repo_root=REPO_ROOT)

        self.assertEqual(manifest.type, "power-nrf")
        self.assertEqual(manifest.device_name, "power-nrf")
        self.assertEqual(manifest.display_name, "Power nRF")
        self.assertEqual(manifest.capabilities, ("sparkplug", "thread", "power"))
        self.assertEqual(manifest.compatible_rig_types, ("raspi",))
        self.assertEqual(manifest.redcon_command_levels, (4, 3))
        self.assertEqual(
            manifest.redcon_rules,
            {
                3: ("sparkplug", "thread", "power"),
                4: ("sparkplug", "thread"),
            },
        )
        self.assertEqual(
            [contract.name for contract in manifest.shadows.values()],
            ["sparkplug", "thread", "power"],
        )
        self.assertEqual(manifest.render_board_video_channel_name(device_id="power-nrf-a1"), None)
        self.assertEqual(manifest.web_adapter, "web/power-nrf-adapter.tsx")
        for shadow_name in ("sparkplug", "thread", "power"):
            contract = manifest.shadow_contract(shadow_name)
            self.assertIsInstance(json.loads(contract.schema.read_text(encoding="utf-8")), dict)
            self.assertIsInstance(json.loads(contract.default.read_text(encoding="utf-8")), dict)

    def test_loads_mac_manifest(self) -> None:
        manifest = load_device_manifest("mac", repo_root=REPO_ROOT)

        self.assertEqual(manifest.type, "mac")
        self.assertEqual(manifest.device_name, "mac")
        self.assertEqual(manifest.display_name, "Mac")
        self.assertEqual(
            manifest.capabilities,
            ("sparkplug", "power", "board", "mcp", "video"),
        )
        self.assertEqual(manifest.compatible_rig_types, ("local",))
        self.assertEqual(manifest.redcon_command_levels, (4, 3, 2, 1))
        self.assertEqual(
            manifest.redcon_rules,
            {
                1: ("sparkplug", "power", "board", "mcp", "video"),
                2: ("sparkplug", "power", "board", "mcp"),
                3: ("sparkplug", "power"),
                4: ("sparkplug",),
            },
        )
        self.assertEqual(
            [contract.name for contract in manifest.shadows.values()],
            ["sparkplug", "power", "board", "mcp", "video"],
        )
        self.assertEqual(
            manifest.render_board_video_channel_name(device_id="mac-a1"),
            "mac-a1-board-video",
        )
        self.assertEqual(manifest.web_adapter, "web/mac-adapter.tsx")
        for shadow_name in ("sparkplug", "power", "board", "mcp", "video"):
            contract = manifest.shadow_contract(shadow_name)
            self.assertIsInstance(json.loads(contract.schema.read_text(encoding="utf-8")), dict)
            self.assertIsInstance(json.loads(contract.default.read_text(encoding="utf-8")), dict)

    def test_template_is_not_loadable(self) -> None:
        with self.assertRaises(DeviceTypeNotFoundError):
            load_device_manifest("template", repo_root=REPO_ROOT)

    def test_capabilities_merge_shared_types_and_device_manifests(self) -> None:
        capabilities = load_thing_type_capabilities(repo_root=REPO_ROOT)

        self.assertEqual(capabilities["town"], ("sparkplug",))
        self.assertEqual(capabilities["raspi"], ("sparkplug",))
        self.assertEqual(capabilities["cloud"], ("sparkplug",))
        self.assertEqual(capabilities["local"], ("sparkplug",))
        self.assertEqual(
            capabilities["unit"],
            ("sparkplug", "ble", "power", "board", "mcp", "video"),
        )
        self.assertEqual(
            capabilities["tbot"],
            ("sparkplug", "thread", "power", "board", "mavlink", "video", "agent"),
        )
        self.assertEqual(
            capabilities["cyberbrick"],
            ("sparkplug", "ble", "power", "board", "mavlink", "video"),
        )
        self.assertEqual(capabilities["cloud-mcu"], ("sparkplug", "sqs", "power", "ecs"))
        self.assertEqual(capabilities["weather"], ("sparkplug", "ble", "power", "weather"))
        self.assertEqual(capabilities["power"], ("sparkplug", "ble", "power"))
        self.assertEqual(capabilities["power-nrf"], ("sparkplug", "thread", "power"))
        self.assertEqual(capabilities["power-si"], ("sparkplug", "thread", "power"))
        self.assertEqual(
            capabilities["mac"],
            ("sparkplug", "power", "board", "mcp", "video"),
        )
        self.assertEqual(
            capabilities_for_thing_type("unit", repo_root=REPO_ROOT),
            ("sparkplug", "ble", "power", "board", "mcp", "video"),
        )
        self.assertEqual(
            capabilities_for_thing_type("tbot", repo_root=REPO_ROOT),
            ("sparkplug", "thread", "power", "board", "mavlink", "video", "agent"),
        )
        self.assertEqual(
            capabilities_for_thing_type("cyberbrick", repo_root=REPO_ROOT),
            ("sparkplug", "ble", "power", "board", "mavlink", "video"),
        )
        self.assertEqual(
            capabilities_for_thing_type("cloud-mcu", repo_root=REPO_ROOT),
            ("sparkplug", "sqs", "power", "ecs"),
        )
        self.assertEqual(
            capabilities_for_thing_type("weather", repo_root=REPO_ROOT),
            ("sparkplug", "ble", "power", "weather"),
        )
        self.assertEqual(
            capabilities_for_thing_type("power-nrf", repo_root=REPO_ROOT),
            ("sparkplug", "thread", "power"),
        )
        self.assertEqual(
            capabilities_for_thing_type("power-si", repo_root=REPO_ROOT),
            ("sparkplug", "thread", "power"),
        )

    def test_manifest_capabilities_are_device_defined(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            repo_root = Path(tmp)
            (repo_root / "justfile").write_text("\n", encoding="utf-8")
            device_dir = repo_root / "devices" / "sensor"
            aws_dir = device_dir / "aws"
            aws_dir.mkdir(parents=True)
            for name in ("sparkplug", "sensor-data"):
                (aws_dir / f"{name}-shadow.schema.json").write_text(
                    json.dumps({"type": "object"}),
                    encoding="utf-8",
                )
                (aws_dir / f"default-{name}-shadow.json").write_text(
                    json.dumps({"state": {"reported": {}}}),
                    encoding="utf-8",
                )
            (device_dir / "web").mkdir()
            (device_dir / "web" / "sensor-adapter.tsx").write_text(
                "export default {}\n",
                encoding="utf-8",
            )
            (device_dir / "manifest.toml").write_text(
                """
type = "sensor"
device_name = "sensor"
display_name = "Sensor"
capabilities = ["sparkplug", "sensor-data"]
compatible_rig_types = ["sensor-rig"]

[shadows.sparkplug]
schema = "aws/sparkplug-shadow.schema.json"
default = "aws/default-sparkplug-shadow.json"

[shadows.sensor-data]
schema = "aws/sensor-data-shadow.schema.json"
default = "aws/default-sensor-data-shadow.json"

[web]
adapter = "web/sensor-adapter.tsx"
""".strip(),
                encoding="utf-8",
            )

            manifest = load_device_manifest("sensor", repo_root=repo_root)

        self.assertEqual(manifest.capabilities, ("sparkplug", "sensor-data"))
        self.assertEqual(manifest.compatible_rig_types, ("sensor-rig",))
        self.assertEqual(manifest.shadow_contract("sensor-data").name, "sensor-data")

    def test_rejects_manifest_with_mcp_and_mavlink(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            repo_root = Path(tmp)
            (repo_root / "justfile").write_text("\n", encoding="utf-8")
            device_dir = repo_root / "devices" / "invalid"
            device_dir.mkdir(parents=True)
            (device_dir / "manifest.toml").write_text(
                """
type = "invalid"
device_name = "invalid"
display_name = "Invalid"
capabilities = ["sparkplug", "mcp", "mavlink"]
compatible_rig_types = ["raspi"]
""".strip(),
                encoding="utf-8",
            )

            with self.assertRaisesRegex(DeviceManifestError, "mutually exclusive"):
                load_device_manifest("invalid", repo_root=repo_root)


if __name__ == "__main__":
    unittest.main()
