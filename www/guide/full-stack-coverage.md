# Full-stack coverage

**Can an operator wake a sleeping txing and see live video in the same browser?** This is a test of the full stack. Office requests a readiness level, the rig and firmware power up the board, and the board reports which services are ready. Cloud services carry that evidence back to Office so the operator knows when to open the viewer.

The benefit is a single workflow for `unit` and TBot. The operator requests [REDCON-1](military-readiness.md#four-live-postures) without having to manage either device's radio, power switch or startup sequence. The rig translates the request and checks the result against the capabilities of that device type.

## From wake request to first frame

Start at REDCON-4 with the rig active. The microcontroller (MCU) can receive a command while the main board is off. Follow the request down to the board, then follow the readiness report and video back to Office.

<div markdown="1" data-search-exclude>

```mermaid
---
config:
  sequence:
    width: 88
    height: 40
    actorMargin: 24
    mirrorActors: false
---
sequenceDiagram
    accTitle: From a wake request in Office to the first video frame
    accDescr: The rig receives a REDCON-1 request through AWS IoT and asks the MCU to power the board. The rig checks board capabilities and reports readiness. Witness updates the shadow. Office then opens a WebRTC viewer and decodes video from the board.
    participant O as Office
    participant A as AWS IoT
    participant W as Witness
    participant R as Rig
    participant M as MCU
    participant B as Board

    O->>A: DCMD<br/>REDCON-1
    A->>R: Deliver wake request
    R->>M: REDCON-3
    M->>B: Apply power
    M-->>R: Power on
    B->>A: Report board, control and video readiness
    A-->>R: Capability updates
    R->>A: DDATA at REDCON-1
    A->>W: Route report
    W->>A: Update<br/>shadow
    A-->>O: Reported<br/>REDCON-1
    O->>B: Open viewer via Kinesis Video Streams signaling
    B-->>O: Stream video over WebRTC
    Note over O,A: Browser decodes<br/>the first frame
```

</div>

The **readiness report** tells Office that the device can stream. The **first decoded frame** confirms that the stream reached this viewer. Video travels over the [action link](concept.md#action-link), independently of the shadow updates.

## 1. Request readiness in Office

Office checks the device's [commandable levels](military-readiness.md#requested-commandable-and-reported) and publishes a `DCMD` with the target `redcon=1`. The current reported level remains 4. A successful publish tells the application that it submitted the request.

## 2. Why the MCU receives REDCON-3 for a REDCON-1 request

The MCU controls board power. It cannot confirm that a video service is ready. For both devices, the rig translates targets 1 and 2 into a REDCON-3 wake request. Targets 3 and 4 pass through unchanged.

- [**`unit` over BLE**](https://github.com/mparkachov/txing/blob/main/rig/internal/protocol/protocol.go#L573-L581) — The rig writes the target over GATT and reads back the MCU state.
- [**TBot over Thread**](https://github.com/mparkachov/txing/blob/main/rig/internal/thread/protocol.go#L105-L119) — The rig sends a CoAP `PUT /txing/v1/redcon` and checks the MCU state in the response. Delivery can wait for the [next Thread poll](concept.md#watch-and-action-links).

Once the MCU enables the switched power rail, the board can boot. Office still evaluates the original REDCON-1 target against live reports.

## 3. Observe services

The board daemon publishes retained state for `board`, `video` and the device's control service (`mcp` on `unit`, `mavlink` on TBot) on this MQTT topic.

```text
txings/<device>/capability/v2/state
```

When the board and control service are available, the rig can derive REDCON-2. Fresh video readiness from the native worker completes the [requirements for REDCON-1](software-stack.md#from-a-type-declaration-to-a-running-service). Several changes can occur between reports, so callers should allow intermediate levels to be skipped.

## 4. Project the report

The rig publishes a `DDATA` report. An AWS IoT rule delivers it to Witness, an AWS Lambda function that updates the `sparkplug` named shadow. Office reads the [reported state](industry-standards.md#aws-iot-and-the-read-model) and compares it with the pending target.

| Observation | What it establishes |
| --- | --- |
| Command published | The caller submitted intent. |
| MCU confirms switched power | The board can start. |
| Live report satisfies REDCON-1 | The device meets its configured service requirements. |
| Browser receives a decoded frame | This viewer has a working media path. |

## 5. Confirm the viewer receives video

The browser connects through Kinesis Video Streams WebRTC signaling. A connection failure at this stage can coexist with REDCON-1. Check the viewer session independently of the board's readiness. Receiving video gives the viewer no control authority.

!!! tip "Office shows Hot Rig but the picture is blank"
    Check that the `sparkplug` projection belongs to the current session. If the board still reports fresh video readiness, check the connection status in the video overlay and verify that the browser is decoding frames. Repeating the wake request cannot repair a broken viewer connection.

## 6. Return to sleep

A sleep request converges when the device reports REDCON-4. When the MCU confirms over BLE or Thread that board power is off, the rig clears availability for the board, its control service and video. An older retained video report cannot bring those capabilities back. The next wake requires fresh board evidence.

The operator can now leave the board powered down. The watch link stays available for the next request, and Office can distinguish a sleeping txing from one the rig can no longer reach.

!!! example "A regression test for another implementation"
    Deliver a valid video-ready report. Then deliver a newer board-off observation, followed by a replay of the original report. The watch path should remain reachable and the video capability should stay inactive. Finally, lose the watch session. The client should now show unavailable, with no live readiness level.

## Technical references

| Link | Description |
| --- | --- |
| [Office and Witness graph](ontology/office.md) | Explore how Office sends commands and reads the state that Witness records. |
| [txing.ttl](/ontology/txing.ttl) | Turtle definitions of Office, Witness, command intent and reported state. |
| [lifecycle.ttl](/ontology/lifecycle.ttl) | Turtle definitions of how lifecycle reports reach the shadow and its readers. |
| [Command and convergence](https://github.com/mparkachov/txing/blob/main/docs/sparkplug-lifecycle.md#convergence-behavior) | Follow the rig's response to wake and sleep requests. |
| [Board video](https://github.com/mparkachov/txing/blob/main/docs/components/board-video.md) | Trace video from the camera through the native sender to a browser viewer. |
| [Office transports](https://github.com/mparkachov/txing/blob/main/docs/components/office.md#current-transport-split) | Check which connections carry commands, shadow updates, control and video. |
