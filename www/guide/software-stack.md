# Software stack

**Where should a new service run, and which component can verify it?** Choose the power domain first. A process on the switchable board cannot be the only receiver of the command that powers that board on.

## Runtime boundaries

The reference implementation assigns each component a small set of responsibilities. The implementation languages are choices you can revisit when adapting the pattern.

| Component | Current stack | Owns |
| --- | --- | --- |
| [MCU](https://github.com/mparkachov/txing/blob/main/docs/components/mcu.md) | C and Zephyr | Watch radio, physical power switching and state readback |
| [Board](https://github.com/mparkachov/txing/blob/main/docs/components/board.md) | Go daemon and native workers | Local services, camera worker and board capability reports |
| [Rig](https://github.com/mparkachov/txing/blob/main/docs/components/rig.md) | Go daemons | Radio adapters, inventory, evidence collection and Sparkplug publication |
| [Witness](https://github.com/mparkachov/txing/blob/main/docs/components/witness.md) | Go on AWS Lambda | Projection of live lifecycle reports into named shadows |
| [Office](https://github.com/mparkachov/txing/blob/main/docs/components/office.md) | React and TypeScript | Command selection, state display and operator sessions |
| [Agent](https://github.com/mparkachov/txing/blob/main/docs/components/agent.md) | C++ | Manages GPT-Live, delegated MCP tools and authenticated Office chat while the device sends video directly |

## Build automation, packaging and rollout

When a change to `release/versions/rig` reaches `main`, the [GitHub Actions workflow](https://github.com/mparkachov/txing/blob/main/.github/workflows/release-rig.yml) runs the Go tests and builds three Linux ARM64 binaries for the Sparkplug manager, BLE adapter and Thread adapter. It packages each binary in a separate `.tar.gz` archive and publishes all three together as `rig-vX.Y.Z`.

The operator chooses when to [upgrade a Raspberry Pi rig](https://github.com/mparkachov/txing/blob/main/docs/components/rig.md#upgrade). `just release::publish rig` connects over SSH, installs the latest rig release and restarts the services. Every rig on that release runs the same prebuilt binaries.

## From a type declaration to a running service

The rig has separate adapters for BLE and Thread. The device manifest names the capabilities the rig needs to verify as readiness increases.

| Device | Watch link at every live level | Control service at REDCON-2 and REDCON-1 |
| --- | --- | --- |
| [`unit`](https://github.com/mparkachov/txing/blob/main/devices/unit/manifest.toml) | BLE GATT (`ble`) | MCP (`mcp`) |
| [TBot](https://github.com/mparkachov/txing/blob/main/devices/tbot/manifest.toml) | CoAP over Thread (`thread`) | MAVLink (`mavlink`) |

For example, the `unit` manifest declares six capability kinds and combines them into four readiness rules.

```toml
[redcon_rules]
4 = ["sparkplug", "ble"]
3 = ["sparkplug", "ble", "power"]
2 = ["sparkplug", "ble", "power", "board", "mcp"]
1 = ["sparkplug", "ble", "power", "board", "mcp", "video"]
```

Each row lists the capabilities required together for that level. For example, declaring `video` tells the registry what the type supports. The native camera worker must become ready and the rig must receive fresh evidence before video contributes to REDCON-1. The [wake trace](full-stack-coverage.md) follows that evidence through the stack.

## Adding a device type

Start with the [device template](https://github.com/mparkachov/txing/tree/main/devices/template). Define the watch path, declare supported command targets and assign a publisher to each capability. Specify when its evidence expires. The current catalog also expects a matching named shadow, schema and initial payload for each declared capability.

## Technical references

| Link | Description |
| --- | --- |
| [Capabilities graph](ontology/capabilities.md) | Explore the capabilities a txing or rig can support. |
| [capability.ttl](/ontology/capability.ttl) | Turtle definitions of capability kinds, bindings, named shadow ownership and dependencies. |
| [Build and development](https://github.com/mparkachov/txing/blob/main/docs/development.md) | Find the required tools and commands to build, test and run components locally. |
