# Full-stack coverage

**Trace a wake request from Office to live video.** A BLE-managed `unit` is at REDCON-4. Its microcontroller (MCU) can receive a command, its board is off and its rig is active. The caller needs a camera session.

## 1. Issue intent

Office checks the device's [commandable levels](military-readiness.md#requested-commandable-and-reported) and publishes a `DCMD` with the target `redcon=1`. The current reported level remains 4. A successful publish tells the application that it submitted the request.

## 2. Why a request for REDCON-1 sends REDCON-3 over BLE

The MCU controls board power. It cannot confirm that a video service is ready. The rig therefore [translates targets 1 and 2 into a REDCON-3 wake request](https://github.com/mparkachov/txing/blob/main/rig/internal/protocol/protocol.go#L573-L581) for the watch link. Targets 3 and 4 pass through unchanged.

The BLE adapter writes the translated target over GATT and checks the MCU state. Once the MCU enables the switched power rail, the board can boot. Office still evaluates the original REDCON-1 target against live reports.

## 3. Observe services

The board daemon publishes retained capability state for `board`, `mcp` and `video` on this MQTT topic.

```text
txings/<device>/capability/v2/state
```

When the board and MCP control service are available, the rig can derive REDCON-2. Fresh video readiness from the native worker completes the [requirements for REDCON-1](software-stack.md#from-a-type-declaration-to-a-running-service). Several changes can occur between reports, so callers should allow intermediate levels to be skipped.

## 4. Project the report

The rig publishes device data. An AWS IoT rule delivers the report to Witness, which updates the `sparkplug` named shadow. Office reads the current projection and compares it with the pending target.

| Observation | What it establishes |
| --- | --- |
| Command published | The caller submitted intent. |
| MCU confirms switched power | The board can start. |
| Live report satisfies REDCON-1 | The unit meets its configured service requirements. |
| Browser receives a decoded frame | This viewer has a working media path. |

## 5. Confirm the viewer receives video

The browser connects through Kinesis Video Streams WebRTC signaling. A connection failure at this stage can coexist with REDCON-1. Check the viewer session independently of the board's readiness. Receiving video gives the viewer no control authority.

!!! tip "Office shows Hot Rig but the picture is blank"
    Check that the `sparkplug` projection belongs to the current session. If the board still reports fresh video readiness, check the connection status in the video overlay and verify that the browser is decoding frames. Repeating the wake request cannot repair a broken viewer connection.

## 6. Return to sleep

A sleep request converges when the device reports REDCON-4. On `unit`, newer BLE evidence that board power is off clears the rig's board, MCP and video availability. An older retained video report cannot bring those capabilities back. The next wake requires fresh board evidence.

!!! example "A regression test for another implementation"
    Deliver a valid video-ready report. Then deliver a newer board-off observation, followed by a replay of the original report. The watch path should remain reachable and the video capability should stay inactive. Finally, lose the watch session. The client should now show unavailable, with no live readiness level.

[Explore Office and Witness](maps/office.html){ .md-button .md-button--primary }
[txing.ttl](/ontology/txing.ttl){ .md-button }
[lifecycle.ttl](/ontology/lifecycle.ttl){ .md-button }

[Command and convergence](https://github.com/mparkachov/txing/blob/main/docs/sparkplug-lifecycle.md#convergence-behavior) · [Board video](https://github.com/mparkachov/txing/blob/main/docs/components/board-video.md) · [Office transports](https://github.com/mparkachov/txing/blob/main/docs/components/office.md#current-transport-split)
