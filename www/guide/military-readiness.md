# Military readiness

**What can the device do right now?** REDCON stands for **readiness condition**. Lower codes indicate greater readiness. A caller can ask for a posture without knowing how each device powers its hardware or starts services.

The four levels borrow the idea of readiness from U.S. Army FM 71-1. The relationship is conceptual. The project makes no formal compliance claim and assigns no time-to-readiness guarantee.

## Four live postures

On `unit`, every live level requires a commandable BLE connection. Seeing an advertisement alone is insufficient. The rig must be able to read the MCU's state and expect command writes to work. The board exposes its control tools over the Model Context Protocol (MCP). Other device types use their own evidence.

| Level | Public name | Color | Evidence on a reachable unit |
| --- | --- | --- | --- |
| REDCON-4 | Cold Camp | Green | The BLE watch path is commandable and board power is off. |
| REDCON-3 | Torch-Up | Yellow | Board power is on. The board's MCP control service is unavailable. |
| REDCON-2 | Ember Watch | Orange / Amber | The board and MCP service are available. Current video readiness is missing. |
| REDCON-1 | Hot Rig | Red | The control path is available and the board reports fresh video readiness. |

A live device at REDCON-4 can accept a supported wake command. When the rig reports `DDEATH`, Office disables readiness commands. The unavailable device has **no live REDCON value**.

REDCON-3 may be a transient observation during boot or a stable operating state. The level alone cannot distinguish the two.

## Requested, commandable and reported

- **Requested** is the target a caller issued.
- **Commandable** describes which targets the device type accepts.
- **Reported** is the posture the system can establish from evidence.

The virtual quad accepts requests for REDCON-1 and REDCON-4. It can report all four postures. A client that builds a command menu from observed levels would incorrectly offer two extra commands.

## When does a request converge?

For a live session, targets 1 through 3 accept equal or greater readiness. Sleep requires exactly 4. If the report or target is missing, convergence cannot be established.

| Requested | Reports that satisfy it |
| --- | --- |
| REDCON-1 | 1 |
| REDCON-2 | 1, 2 |
| REDCON-3 | 1, 2, 3 |
| REDCON-4 | 4 |

For example, a device can pass through REDCON-3 between samples. If the next report is REDCON-2, the request for 3 has succeeded. A later request to sleep still needs a report of 4.

[Explore REDCON relationships](maps/readiness.html){ .md-button .md-button--primary }
[redcon.ttl](/ontology/redcon.ttl){ .md-button }

[Operating posture](https://github.com/mparkachov/txing/blob/main/README.md#operating-posture) · [Unit manifest](https://github.com/mparkachov/txing/blob/main/devices/unit/manifest.toml) · [Virtual quad manifest](https://github.com/mparkachov/txing/blob/main/devices/virtual-quad/manifest.toml) · [Office target comparison](https://github.com/mparkachov/txing/blob/main/office/src/sparkplug-model.ts#L236-L247)
