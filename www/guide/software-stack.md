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
| [Agent](https://github.com/mparkachov/txing/blob/main/docs/components/agent.md) | C++ | An operator process with its own device connections and assignment lifecycle |

## From a type declaration to a running service

On `unit`, the device type declares six capability kinds. The manifest also specifies which combinations of evidence correspond to each level. This excerpt describes its readiness policy.

```toml
[redcon_rules]
4 = ["sparkplug", "ble"]
3 = ["sparkplug", "ble", "power"]
2 = ["sparkplug", "ble", "power", "board", "mcp"]
1 = ["sparkplug", "ble", "power", "board", "mcp", "video"]
```

Each row lists the capabilities required together for that level. For example, declaring `video` tells the registry what the type supports. The native camera worker must become ready and the rig must receive fresh evidence before video contributes to REDCON-1. The [wake trace](full-stack-coverage.md) follows that evidence through the stack.

Compare [TBot](https://github.com/mparkachov/txing/blob/main/devices/tbot/manifest.toml). Its watch path uses Thread and its control service uses MAVLink. It shares the four readiness levels with `unit` while using different evidence.

## Adding a device type

Start with the [device template](https://github.com/mparkachov/txing/tree/main/devices/template). Define the watch path, declare supported command targets and assign a publisher to each capability. Specify when its evidence expires. The current catalog also expects a matching named shadow, schema and initial payload for each declared capability.

[Explore capability kinds](maps/capabilities.html){ .md-button .md-button--primary }
[capability.ttl](/ontology/capability.ttl){ .md-button }

[Unit manifest](https://github.com/mparkachov/txing/blob/main/devices/unit/manifest.toml) · [Build and development](https://github.com/mparkachov/txing/blob/main/docs/development.md)
