# txing

> Sleep cold. Wake on call. Action.

`txing` is a design concept for field devices that must stay available for long periods on limited power, but still be able to wake into a far more capable operating mode when needed.

A `txing` system connects a physical device to stronger local or remote processing without assuming the link is always fast, cheap, or continuously available. Most of the time, the device should be able to stay in a very low-power watch posture. When the situation justifies it, the device should be able to wake, bring up more capable processing, and use a stronger connection for live work.

If the short question is "what is txing?", the short answer is this: `txing` is a pattern for physical systems that sleep hard, wake on demand, and scale from minimal signaling to full operation only when the extra energy, bandwidth, and compute are worth spending.

## Core idea

At the conceptual level, `txing` has two layers:

- A watch layer that stays alive on a very tight power budget, remains reachable, and handles minimal sensing or signaling.
- An action layer that wakes only when bandwidth, latency, compute, or interaction are actually needed.

In many implementations, the watch layer is a small always-on controller and the action layer is a more capable processor, radio stack, or sensor stack. But `txing` is not defined by BLE, Wi-Fi, AWS IoT, a gateway, or any specific cloud-control model. Those are implementation choices. The stable part of the idea is the posture change:

- stay cold for long periods
- receive a wake request or emit a tiny report
- enter the wakeup state when something meaningful is needed
- connect the device to stronger processing and richer services

From the concept's point of view, a human is only one example of an operator. A `txing` can be called, steered, or supervised by a person, a cloud workflow, an automated service, or another supervisory node. What matters is not who gives intent, but that the device can stay cheap while idle and become capable when intent arrives.

## The two links

Every `txing` needs a **watch link**. An **action link** is optional. The two roles can share hardware if the watch link remains usable while the action layer sleeps.

| Link | Role | Characteristics | Examples |
| --- | --- | --- | --- |
| Watch link | Reach the device in the sleep state and move tiny amounts of data | Ultra-low power, sparse payloads, tolerant of delay, built for wake-on-demand and small telemetry | BLE, Thread, LoRa, narrowband radio, satellite burst links, low-duty-cycle cellular |
| Action link | Carry live work once the device is in the wakeup state | Higher bandwidth, lower latency, supports streaming, operator interaction, and heavier processing close to the edge or in the cloud | Wi-Fi, LTE/5G, Ethernet, Starlink |

The watch link carries wake requests and small reports. A weather station can spend its entire life sending periodic readings over LoRa. For a camera, the rig can wake the board through a microcontroller using BLE GATT on [`unit`](./devices/unit/manifest.toml) or CoAP over Thread on [TBot](./devices/tbot/README.md#mcu-contract).

The action link carries work that needs more bandwidth or lower latency, such as live video, interactive control or remote processing. For example, once the `unit` board connects over Wi-Fi and its video service is ready, Office can receive video and send MCP tool calls over the same WebRTC session. TBot uses [separate WebRTC connections](./docs/contracts/board-mavlink.md#shared-local-and-webrtc-interfaces) for video and MAVLink control.

## Operating posture

**REDCON** stands for **readiness condition**. A reported level tells you what a device or rig can do right now.

`txing` borrows the four principal levels from [U.S. Army FM 71-1, Appendix E, Figure E-1](https://www.globalsecurity.org/military/library/policy/army/fm/71-1/711apxef.htm). The relationship is conceptual. In both systems, a lower number means greater readiness, from maintaining a basic watch at `REDCON-4` to full operation at `REDCON-1`. In `txing`, the device or rig type determines which capabilities each level requires. Using these terms implies neither a military purpose nor formal compliance with the manual.

**REDCON deliberately excludes time to readiness.** A reported level gives no estimate or guarantee of when a higher level will be reached. A device may never need or support one. For example, a weather station can spend its entire service life at `REDCON-4`, sending small reports over the watch link. Every `txing` supports this minimum posture. Higher levels are optional.

| Operating posture | Technical call | UI color | Public name | Meaning |
| --- | --- | --- | --- | --- |
| Minimum readiness | `REDCON-4` | Green | `Cold Camp` | The device conserves power while the watch link remains available for commands and small reports. |
| Reduced readiness | `REDCON-3` | Yellow | `Torch-Up` | The action layer has power. Services needed for local control may be unavailable. |
| Operational readiness | `REDCON-2` | Orange / Amber | `Ember Watch` | Local processing and control are available. Full remote interaction may be unavailable. |
| Full readiness | `REDCON-1` | Red | `Hot Rig` | The action link and services needed for live interaction or full rig operation are ready. |

Booting is a transition. A device can report `REDCON-3` while starting up or remain at that level during normal operation. The report alone does not tell you which is happening.

For the [`unit` device](./devices/unit/manifest.toml), the [Sparkplug lifecycle contract](./docs/sparkplug-lifecycle.md#current-redcon-semantics) maps reported capabilities to these postures.

| Sparkplug device projection | Public state | Meaning |
| --- | --- | --- |
| `topic.messageType = DDEATH` | Unavailable | The rig currently has no confirmed commandable watch-link session. Device metrics are unavailable in this state, so `redcon` is not defined. |
| `topic.messageType in {DBIRTH, DDATA}` and `payload.metrics.redcon = 4` | Minimum readiness / `Cold Camp` | The sleeping device remains reachable through a confirmed BLE GATT session. |
| `topic.messageType in {DBIRTH, DDATA}` and `payload.metrics.redcon = 3` | Reduced readiness / `Torch-Up` | BLE GATT is confirmed commandable, the MCU is in the wakeup state, and MCP is unavailable. |
| `topic.messageType in {DBIRTH, DDATA}` and `payload.metrics.redcon = 2` | Operational readiness / `Ember Watch` | BLE GATT is confirmed commandable, the MCU is in the wakeup state, MCP is available, and retained video status is not ready. |
| `topic.messageType in {DBIRTH, DDATA}` and `payload.metrics.redcon = 1` | Full readiness / `Hot Rig` | BLE GATT is confirmed commandable, the MCU is in the wakeup state, MCP is available, and retained video status is ready. |

For `unit`, the rig determines availability from the watch link.

- device is born iff the rig currently considers `capability.ble=true`
- device is dead iff the rig currently considers `capability.ble=false`
- `capability.ble=true` means the rig has established GATT, can read REDCON state, and expects REDCON command writes to work
- advertisement-only evidence updates BLE identity and can trigger connection attempts, but it does not make the device born

A request expresses the desired posture. Only reported evidence establishes the current one.

## Why this shape exists

The point is to let a physical device live cheaply in the world most of the time, while still being able to pull stronger capability close when needed. That stronger capability might be local processing on the device, operator tooling, cloud orchestration, or other remote services. The device does not need to pay for all of that all of the time.

## Hierarchy

`txing` also leaves room for hierarchy. A field device does not have to answer directly to a single person or a single cloud service. Over time, a `txing` network can grow into layers such as field devices, regional coordinators, and higher-level orchestration.

In that kind of system, a human operator is just one sample caller among many. Cloud services, automation, and supervisory nodes can all occupy the same conceptual role: they issue intent, consume reports, and decide when a device should stay cold, stay local, or go fully hot.

Current functional decision:

- `town` is the top-level management namespace and the Sparkplug group ID. The current implementation assumes [one dedicated AWS account per town](./docs/aws.md#native-aws-config).
- `rig` is the always-on regional coordinator and the Sparkplug edge node.
- `txing` is the field device and the Sparkplug device.
- One physical `txing` includes both the MCU watch layer and the board action layer.
- One `rig` is expected to manage multiple `txing` devices over time.
- In the current implementation, lifecycle intent moves toward Sparkplug `redcon`, while AWS shadow remains a reflected operational store and restart cache.

That means the regional coordinator is not itself a `txing` in the current implementation. It is a separate layer in the hierarchy: the `rig`.

## Sample implementation in this repo

This repository contains one sample implementation of the `txing` concept:

- `devices/unit/`: BLE watch link, MCP control and board video
- `devices/tbot/`: Thread watch link, MAVLink control and board video
- `devices/template/`: scaffold for future device types using manifest-declared processes and web adapters
- `rig/`: the current Raspberry Pi coordinator that acts as the `rig` lifecycle runtime and bridges cloud intent to the watch link
- `witness/`: the Sparkplug-to-shadow projection component
- `office/`: the operator/admin surface
- `www/`: the public `txing.dev` static site
- `docs/`: repo-level setup, workflow, and component documentation
- `devices/unit/docs/`: unit-specific contracts for Thing Shadow, Sparkplug, BLE, and board video

Documentation entry points:

- [docs/README.md](./docs/README.md)
- [docs/sparkplug-lifecycle.md](./docs/sparkplug-lifecycle.md)
- [docs/development.md](./docs/development.md)
- [docs/installation.md](./docs/installation.md)
- [docs/aws.md](./docs/aws.md)
