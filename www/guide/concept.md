# Concept

**Which components must keep running when the device has no work?**

Start with a remote camera. A caller needs to request a live view even when the main board is off. If the command receiver runs only on that board, powering it down removes the very path needed to wake it.

## Watch and action links

A **layer** does the work. A **link** carries its messages. For a remote camera, the **watch link** carries the request to wake up. The **action link** carries video back to the operator and control commands to the board. The two links can share hardware if the watch path still works while the action layer sleeps.

| Device type | Watch link while the board sleeps | Action link during live video |
| --- | --- | --- |
| [`unit`](https://github.com/mparkachov/txing/blob/main/devices/unit/manifest.toml) | **Bluetooth Low Energy (BLE)** with GATT reads and writes | Video and MCP tool calls share a WebRTC session over Wi-Fi. |
| [TBot](https://github.com/mparkachov/txing/blob/main/devices/tbot/README.md#mcu-contract) | **Thread** with Constrained Application Protocol (CoAP) requests | Video and MAVLink control use separate WebRTC connections. |

### Watch link

Every txing needs a low-power path for small reports and, where supported, wake requests. A weather station can operate entirely over this link. On `unit` and TBot, the rig uses it to reach the microcontroller (MCU) that switches on board power.

TBot stays reachable even while its radio sleeps. At [REDCON-4](military-readiness.md#four-live-postures), the MCU polls its parent router on the Thread network every five seconds. The router can hold a wake request until the next poll.

### Action link

The action link is optional. Bring it up when the task needs more bandwidth or lower latency. On `unit` and TBot, the board connects to the network and starts its services after the MCU switches on power. Control can become available before video.

At **REDCON-2**, the Office web client can send Model Context Protocol (MCP) tool calls to `unit` over MQTT when the board advertises that transport. On TBot, Office can exchange MAVLink messages over a dedicated WebRTC connection. Both devices can stay at this level while video is unavailable.

At **REDCON-1**, the board also reports that it can stream video. Office can open a viewer. Receiving a decoded frame confirms that the video reached that viewer. The operator still needs to [take control explicitly](https://github.com/mparkachov/txing/blob/main/docs/components/office.md#current-transport-split) to move the device.

!!! example "Test both links"
    Start with the camera board powered off. Trace the wake request to the MCU, then follow a video frame from the board to the browser. If the board wakes but the screen stays blank, [check the video path](full-stack-coverage.md#5-confirm-the-viewer-receives-video) before sending another wake request.

## Town, rig and txing

| Role | Responsibility |
| --- | --- |
| **Town** | Groups rigs within one management boundary. |
| **Rig** | Coordinates managed txings, reaches their watch links and publishes lifecycle reports. |
| **Txing** | Performs the field work. On `unit`, the MCU and the switchable board belong to one txing. |

The current installation maps a town to a dedicated AWS account. The pattern leaves the provider open. A different implementation could keep the same responsibilities and use a different registry, messaging system or radio.

On the camera path, the operator uses **Office**, the web client. The rig receives the wake request and talks to the MCU. **Witness** records the rig's reports so Office can show what happened. The [message flow](industry-standards.md) explains who owns each update.

## Cost of staying reachable

A watch receiver still draws power. A rig still needs a way to receive commands. Compare the energy saved during idle periods with the energy and delay of repeated startups. A system that spends most of its time streaming may gain little from switching the action layer off.

## Technical references

| Link | Description |
| --- | --- |
| [Txing graph](ontology/txing.md) | Explore how a rig manages a txing and how the two link roles relate to it. |
| [txing.ttl](/ontology/txing.ttl) | Turtle definitions of towns, rigs, txings and the watch and action links. |
| [The two links](https://github.com/mparkachov/txing/blob/main/README.md#the-two-links) | Compare power, bandwidth and latency requirements for each link. |
| [System hierarchy](https://github.com/mparkachov/txing/blob/main/README.md#hierarchy) | See how a town groups rigs and how each rig coordinates its txings. |
