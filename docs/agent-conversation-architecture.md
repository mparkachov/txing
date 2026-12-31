# Office conversations with a running agent

An agent-capable txing has one hosted conversation service for its current
assignment. The C++ agent runs in a Lambda MicroVM. It connects the operator,
GPT-Live and the device, verifies answers and enforces the device's control
rules. The device sends its encoded camera stream directly to each viewer.
TBot and virtual quad share this architecture.

## Session architecture

```mermaid
flowchart LR
  subgraph Device["TBot or virtual quad"]
    FC["ArduPilot"]
    H["Shared H.264 encoder"]
    S["Direct WebRTC sender"]
    H --> S
  end
  O["Office"]
  subgraph VM["Assigned Lambda MicroVM"]
    A["C++ agent"]
    M["mavlink-mcp"]
    A -->|Passive heartbeat| M
    M <-->|Simulator turn and lease only| A
  end
  C["Controller"]
  K["Secrets Manager"]
  D["Type catalog in Parameter Store"]
  L["GPT-Live-1.2"]
  R["Configured delegation model"]
  K -->|Device key| C
  C -->|Authenticated run grant| A
  D -->|Model ID| A
  O <-->|Authenticated chat| A
  O <-->|Independent MAVLink peer| FC
  H -->|Office video| O
  FC <-->|MAVLink WebRTC| A
  A <-->|Signaling only| S
  A <-->|SDP and session events| L
  S -->|Direct WebRTC| L
  L <-->|Question and optional sampled images| R
  R <-->|Authenticated HTTPS| M
```

The rig or simulator publishes eligibility. Witness projects Sparkplug
state. The controller checks that the Thing declares `agent` and that its
activation is current before launching the runtime. Only the controller
owns the [agent shadow](contracts/agent-shadow.md). Startup, replacement and
shutdown use the [event-driven lifecycle](cloud-agent-event-driven-architecture.md).
Declaring the capability grants neither a device lease nor a ready chat.

The agent reads the [type's delegation model](aws.md#hosted-agent-model-in-the-type-catalog)
once for the run, including any reconnects. A missing or invalid model leaves
chat unavailable. The controller retrieves the [per-device credential](aws.md#openai-credential-for-an-agent)
after verifying the restored runtime. Keys stay out of device configuration,
Office, snapshots, shadow fields and the MCP child process.

## Chat ready on first appearance

1. The controller verifies the current run, activation, image, role and
   MicroVM. It publishes the verified execution endpoint while the agent
   starts its listener. This allows startup to proceed before chat is ready.
2. The runtime binds a fresh listener identity to the assignment. The
   controller uses authenticated `/status` and `/live-grant` on port 8081
   to deliver the key and a [single port-8082 token](components/agent.md#microvm-https-mcp-token-lifetime)
   bound to the current endpoint and listener. A new listener requires a new
   binding. The credential alone cannot establish readiness.
3. The agent requests a device offer, negotiates GPT-Live-1.2 over HTTPS and
   returns the answer to the device. It uses its authenticated sideband for
   session events and delegation. A working conversation master, connected
   Live session, fresh heartbeat and current grant allow a passive startup turn.
4. GPT-Live delegates a status question to the pinned model. The model calls
   `get_status` once on `/mcp`. The agent checks the correlated response,
   tool result, armed state and vehicle-specific mode against independent
   fresh MAVLink. This turn takes no lease and sends no MAVLink upstream.
5. The controller projects the proof and current health. Office requires
   fresh verified execution **and** fresh `runtime.chat` before it shows
   the agent. A dependency loss invalidates the proof. Recovery requires a
   fresh passive check. Camera changes alone preserve it. The [running
   MicroVM requests fresh controller samples](cloud-agent-event-driven-architecture.md#health-checks-during-a-quiet-run)
   during quiet periods without repeating the model turn or rotating the MCP token.

## One hosted session across camera changes

| Condition | Media and chat |
| --- | --- |
| REDCON 2 with fresh MAVLink | The device negotiates Opus and H.264. Encoded silence keeps the peer active. Verified telemetry questions work while the camera is off. |
| REDCON 1, camera starts | The same encoder serves Office and the independent GPT-Live sender. The agent accepts visual evidence after a new keyframe, receiver progress and the sampling interval. |
| Camera lost or REDCON 2 | Clear queued video and previous visual evidence. Preserve telemetry, the grant and the healthy media session. Answer camera questions with camera unavailable. |
| Office closes or a tool fails | End or fail the affected turn. Keep a healthy Live session open. An operator must check device state before repeating an uncertain command. |
| Real transport failure | Retire the affected connection and reject late results. Re-establish dependencies and prove readiness again. |
| Authorization lost, activation replaced or expired | Fence queued work, release authority, close the session and retire the assignment. A successor inherits no evidence or tool permissions. |

The dedicated `<thing-id>-live-signaling` peer uses
`txing.live-signaling.v1` for activation, attempt, SDP, lease and camera
generation messages. It carries no video. The device owns the bounded
media worker, sends silence without opening a microphone and invalidates
the sender if signaling stops. New camera generations wait for usable H.264
and fresh RTCP receiver progress. A green camera beside Send represents
usable input. Confirm visual understanding against an independently observed
scene detail. A healthy Office viewer alone cannot establish this.

This session consumes provider resources even with Office closed. Review
provider access, retention and billing before enabling the type. The session
uses `store: false` and excludes input audio from delegation. Keep raw media,
transcripts, credentials, SDP and tool payloads out of operational logs.

## Office protocol

Office connects as viewer to `<thing-id>-agent-conversation`. The agent
rechecks its assignment before acting as KVS master. The reliable ordered
`txing.conversation.v1` data channel carries UTF-8 JSON. Office checks
`thingId` and `runId` in `hello` before returning `auth` with a Cognito access
token and supported features. The agent verifies the signature, user pool,
client and expiry and binds the subject to the peer. One conversation can
receive `ready`. Other viewers see `busy` and retain their own device peers.

After a transport loss, only an Office window previously admitted to that
device and run schedules automatic retries. Its device view retains the
retry deadline and attempt count in memory across temporary panel removal.
While the panel is unavailable, no retry runs. A new panel opens normally
when availability returns. A transient transport failure or `busy` during
recovery allows up to six additional attempts with delays of 2, 4, 8, 10,
10 and 10 seconds. No retry starts after one minute or the activation
deadline, whichever comes first.

Each attempt opens a new peer and authenticates normally. The agent must
release the previous peer before admitting a replacement. A second window
that receives `busy` on its first join waits for manual Retry. Recovery stops
on authentication rejection or a mismatched run. A new connection starts
with no pending turns, parameter grants or Live evidence.

An admitted client sends `message` with a monotonically increasing `id` and
nonblank `text`. The agent serializes turns, waits for the current tool
configuration and correlates the delegation, completion and evidence with
the request before returning `reply` or `turn_error`. An interrupted or
unverified request is never replayed. A client cannot select a different
model. Tokens, turn IDs and authorizations from an old viewer cannot grant
a new viewer access. Closing the conversation ends its pending work.
[Office behavior](components/office.md#agent-chat)

For scene and status answers, the agent verifies up to 1,024 UTF-8 bytes
of model text against the required evidence. When a simulator turn includes
a verified tool other than `get_status`, the agent builds the reply from
the ordered tool results alone. Model commentary before or after a call
does not count toward the 4,096-byte transcript limit. The limit includes
tool names and separators. An oversized transcript fails the turn without
returning a partial result or repeating a command.

## Tools and control

The delegated model calls the packaged MCP server through MicroVM HTTPS.
The passive server exposes only `get_status`. It consumes a loopback copy
of MAVLink. TBot uses this path for observation and cannot obtain a flight
tool lease. On the virtual quad, eligible Office turns use the separate
`/mcp/simulator` catalog. Fresh simulator evidence, device posture, viewer,
active turn, target identity, assignment and exclusive ownership guard any
uplink. Tool names alone confer no authority. A successful armed turn can
retain its lease briefly between questions. It cannot issue new flight
commands in that gap. Canceled, stale and duplicate work is rejected.

An explicit operator takeover on the video panel supersedes any owner.
The device enforces the epoch. Neither a manual attachment nor MCP can
borrow or displace another controller's lease. Verify actual motion and
final state independently. Still capture and camera pointing require
separate device support. Direct video supplies neither.
[Tool coverage](components/agent.md#office-chat) · [Control contract](contracts/board-mavlink.md)

## Future two-way voice

The planned voice experience lets an operator opt in to speaking and
listening in the same conversation, retaining text, current camera context
and the same control and evidence rules. Prefer a direct WebRTC audio path
to the existing Live session where supported. Verify session attachment,
consent, interruption, mute, echo cancellation, token expiry and disconnect
behavior before enabling it. An operator can stop voice without stopping
the device or enabling the microphone on another client. The current
release accepts typed questions only.
