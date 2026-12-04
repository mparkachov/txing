# Office conversations with a running agent

**Status — Stage 1 implemented.** [Qualification and rollout](https://github.com/mparkachov/txing/issues/205)

An operator selects a device in Office and talks to its currently running cloud
agent. Stage 1 proves the connection with a fixed text reply. Stage 2 answers
questions from live device telemetry. Stage 3 adds a two-way spoken conversation
on the same Office connection. Each stage builds on the previous one and ends
with an operator acceptance check.

The initial devices are TBot and virtual quad, the two profiles supported by the
shared C++ agent. All three stages are read-only with respect to the device.
Executing a future request such as “fly around the virtual house” would require a
separate mission design covering execution authority, progress and cancellation.
A conversation alone grants no device control. [Agent profiles and control authority](components/agent.md#profiles-and-lifecycle)

## Session architecture

```mermaid
flowchart LR
    O[Office in the browser]
    K[KVS operator signaling channel]
    A[C++ agent on the active Lambda MicroVM]
    D[TBot or virtual quad]
    H[Managed AgentCore harness]
    V[Streaming speech service]
    O -. "viewer signaling" .-> K
    A -. "master signaling" .-> K
    O <-->|"Dedicated WebRTC peer for text and later audio"| A
    A <-->|"Existing MAVLink and video peers"| D
    A <-->|"Turns and inline tools from stage 2"| H
    A <-->|"Live speech from stage 3"| V
```

**Office connects to the C++ agent.** Office and the agent currently connect as
viewers to device-owned channels. A KVS viewer can exchange signaling with the
master of a channel, so those connections cannot carry a conversation between
the two viewers. Give the agent a separate operator signaling channel on which
it serves as master. Office initiates the WebRTC offer. KVS uses secure
WebSocket for signaling. Chat messages travel on the negotiated data channel,
and speech travels on audio tracks. ICE can select a direct or TURN-relayed
path. [KVS signaling and peer roles](https://docs.aws.amazon.com/kinesisvideostreams-webrtc-dg/latest/devguide/kvswebrtc-how-it-works.html) · [Current device sessions](components/agent.md#profiles-and-lifecycle)

The **C++ agent** owns the operator peer, ordered conversation turns, telemetry
observations and delivery of replies. The **controller** authorizes each run
and its deadline. **Witness** independently checks shutdown. The **AgentCore harness**
owns model reasoning and requests tools from the C++ caller. The **speech
service** handles live speech when the operator enables voice. This split lets
Office receive status or an error from the active run even while an AI service
is slow. Opening chat never starts a device or extends an activation.
[Cloud run lifecycle](cloud-agent-event-driven-architecture.md) · [Agent shadow and assignment](contracts/agent-shadow.md)

## Stage 1 — Office chat with a fixed reply

**Outcome.** On the device page or live video view, the operator opens
**Chat** for the selected run, sends a message and receives exactly `Roger`
from the C++ process. The exchange uses Office, the assigned agent and
WebRTC. [Stage 1 milestone](https://github.com/mparkachov/txing/milestone/16)

- **Provisioning and discovery.** Declare a dedicated per-Thing signaling
  channel in the supported device manifests named
  `{device_id}-agent-conversation`. Enlistment provisions it alongside the
  existing channels and re-enlistment reuses it. Office uses its Cognito
  credentials as viewer. Grant the agent role master access to the conversation
  channels for its supported profiles. The agent verifies its assignment before
  connecting or reconnecting as master, and owns reconnect attempts for this
  channel. KVS gives the newest master precedence,
  which makes a late reconnect from a retiring run a concrete failure case.
  [TBot manifest](../devices/tbot/manifest.toml) · [Virtual-quad manifest](../devices/virtual-quad/manifest.toml) · [KVS master behavior](https://docs.aws.amazon.com/kinesisvideostreams-webrtc-dg/latest/devguide/ConnectAsMaster.html)
- **Run and operator binding.** Office discovers the Thing, active run ID and
  deadline through the controller-owned `agent` shadow. Office checks the
  Thing and run ID presented by the agent before sending its access token
  on the encrypted data channel. The agent verifies the Office user's Cognito access token
  against the configured pool and client, binds the verified subject and run
  to this peer, and acknowledges readiness. A KVS viewer ID or a run ID is
  insufficient proof of user identity. Close the conversation on token expiry,
  sign-out, run replacement or loss of execution authority. The green Agent
  badge reflects a verified running assignment and controls panel visibility.
  The live handshake establishes chat readiness at REDCON 2 on either device
  while the camera is off or starting.
  [Office access model](components/office.md#access-model) · [Cognito token verification](https://docs.aws.amazon.com/cognito/latest/developerguide/amazon-cognito-user-pools-using-tokens-verifying-a-jwt.html)
- **Peer and message contract.** Extend the existing viewer-only signaling
  path to answer Office offers and route candidates to the correct peer. Use a
  reliable, ordered data channel with the versioned label
  `txing.conversation.v1`. Its handshake advertises supported features. A
  user turn carries a unique message ID. The agent correlates its final reply
  or error to that ID. A duplicate in the same conversation produces one
  visible exchange. Bound message sizes, queued turns and connection retries.
  Isolate conversation work from device telemetry, lease timers and shutdown.
  [Native signaling](../agent/src/kvs.cpp) · [Native peer](../agent/src/peer.cpp) · [Office viewer peer](../office/src/kvs-viewer-peer.ts)
- **Office behavior.** Show the shared panel above Session Log and Debug on
  both routes when the Agent badge is green and connect automatically to the
  discovered run. Preserve the conversation when switching views of the same run.
  Show connecting, ready, busy and ended states, pending messages and delivery
  failures. Admit one Office conversation per run. A second tab or
  user sees **Busy** and cannot displace the first. The existing QGroundControl
  attachment has independent admission. Leaving the device ends the peer and
  leaves the authorized observer running. **Retry** starts a fresh conversation
  after a failure while the run is still available. Office marks pending messages
  interrupted if the connection ends and never resends them. Keep the transcript
  in memory and isolate typing from flight and drive shortcuts.

The v1 data channel carries UTF-8 JSON. The agent sends `hello` with
`thingId` and `runId`. Office checks both and sends `auth` with a Cognito
access `token`. The response is `ready` with the supported `features` or
`busy` if another operator holds the conversation slot. An invalid token
receives `error` with code `unauthorized`. An admitted client sends
`message` with an increasing positive integer `id` and nonblank `text`.
The agent sends `reply` with the matching `id` and `text` of `Roger`.
Office can send `close` before closing its peer. Frame size is limited to
16 KiB, and message text to 4 KiB.

**Acceptance.** Verify that the virtual quad starts the agent at REDCON 2 and
continues the same run at REDCON 1. Exchange two messages with distinguishable
IDs. Repeat on TBot at REDCON 2 with the camera off. Verify one
`Roger` per accepted message and successful exchange over TURN. Exercise a
second tab, invalid credentials, a stopped agent and replacement during a
pending reply. The replacement receives no old turn. An active QGroundControl
attachment continues to receive telemetry, and chat neither requests a lease
nor counts as manual-client activity.

## Stage 2 — AgentCore harness and live position

**Outcome.** The operator asks “What is our current position?” and receives the
selected device's measured position, or a specific explanation that current
position is unavailable. Office uses the Stage 1 connection.

1. The C++ agent opens a managed harness session on the first accepted turn
   and invokes `InvokeHarness` using its execution role. Bind the harness
   session and its history to the admitted operator, conversation and device
   run. Allocate a fresh session for a new conversation and isolate its memory
   from previous runs and operators. The server selects the harness, prompt,
   model and allowed tools. The browser supplies
   user input. Allow only the read-only inline function `get_current_position`
   for this stage. No additional inbound route from AgentCore to the MicroVM
   is necessary. [InvokeHarness](https://docs.aws.amazon.com/bedrock-agentcore/latest/APIReference/API_InvokeHarness.html) · [Harness access controls](https://docs.aws.amazon.com/bedrock-agentcore/latest/devguide/harness-security.html)
2. The harness requests the tool. The C++ agent reads its latest valid
   `GLOBAL_POSITION_INT` from the selected vehicle on the current MAVLink peer.
   Return latitude and longitude in degrees, observation time or age, and an
   explicit availability state. If altitude is included, label its units and
   reference. Validate the frame, source, coordinate ranges and freshness.
   Use monotonic receipt time for freshness and invalidate samples when the
   device peer changes. For virtual quad, align with Office's fresh heartbeat
   and position window (position age below two seconds). Stage 2 planning must
   establish an appropriate window for TBot from its actual reporting cadence.
   Unsupported, stale or missing position produces an unavailable result.
   [MAVLink position fields](https://mavlink.io/en/messages/common.html#GLOBAL_POSITION_INT) · [Office virtual-quad telemetry](../devices/virtual-quad/web/virtual-quad-flight.ts)
3. The C++ agent returns the result with the tool-call ID in the same harness
   session and sends the correlated answer to Office. A current-position
   answer must be backed by a successful tool result **for this turn**. Present
   the authoritative sample and its age with the reply. Reject unsupported
   coordinates or a claim of success after a failed lookup. Bound the model
   and tool wait by the turn timeout and remaining run lifetime. Discard late
   responses after disconnect or replacement and surface provider errors as a
   failed turn. [AgentCore inline tool protocol](https://docs.aws.amazon.com/bedrock-agentcore/latest/devguide/harness-tools.html)

**Acceptance.** Compare an answer with independently observed virtual-quad
telemetry at the reported sample time. Ask again after the device moves. Test
a stale sample, a device without a usable position, a denied harness call and
a late tool result from a replaced run. Each produces an accurate answer or
explicit failure. Every case works in view-only mode and writes no MAVLink
frames to the device.

## Stage 3 — Live two-way voice

**Outcome.** The operator enables voice, asks the same position question aloud,
hears the answer, sees its transcript in chat and can interrupt playback by
speaking. Typed follow-ups use the same conversation.

- **Office media.** Negotiate send and receive audio alongside the reliable
  data channel on the operator peer. Advertise audio capability during setup
  so the operator can enable voice mid-chat. Start microphone capture only
  after admission and explicit **Enable voice**. Show listening, speaking,
  muted and unavailable states. Denied permission, a lost input device or a speech-service outage
  leaves text usable. Turning voice off releases capture and playback while
  the data channel stays open.
- **Native media and turn handling.** Extend the native peer’s data-only or
  H.264-only media handling to support audio and data together. The agent
  bridges the negotiated audio codec (proposed Opus) to the speech service's
  streaming audio format in both directions. Bound buffering, discard obsolete
  playback on interruption, and link interim and final transcripts to turn IDs.
  Each finalized utterance enters the Stage 2 reasoning path once. The agent
  serializes typed and spoken turns in one conversation and sends the harness
  answer to the speech service for voicing. The same position evidence feeds
  both outputs. Interrupting playback is a conversation event and has no
  device-control effect.
- **Speech backend decision.** Amazon Nova 2 Sonic is a candidate for speech
  input, output and interruption handling. Device questions still delegate to
  the Stage 2 harness. At design time AWS lists Stockholm as its European
  endpoint and documents an eight-minute stream limit. Stage 3 planning must
  evaluate Frankfurt-to-provider latency, audio processing region, accuracy
  when voicing coordinates, and stream renewal during a longer run. A streaming
  transcription and synthesis backend can implement the same boundary if it
  better meets those requirements. Start speech processing only after opt-in
  and close it on voice disable, peer loss or run expiry. [Nova 2 Sonic capabilities and limits](https://docs.aws.amazon.com/nova/latest/nova2-userguide/using-conversational-speech.html) · [Regional availability](https://docs.aws.amazon.com/bedrock/latest/userguide/model-card-amazon-nova-2-sonic.html)

**Acceptance.** On a live virtual-quad run, ask by voice, verify the spoken
coordinates and visible transcript against the tool result, interrupt the
reply, then follow up by typing. Exercise microphone denial, TURN, provider
failure, provider stream rollover, and run expiry during speech. Verify that
capture and playback stop, expired audio cannot reach a new conversation, and
device observation and manual control keep their established behavior. Measure
end-of-utterance to first audible reply and interruption to silence against
latency targets set during Stage 3 planning.

## Operations and rollout

Use the existing run deadline and REDCON 4 idle contract for all stages.
Closing a conversation releases peer and provider resources. Bound harness
session idle time and lifetime to limit residual compute if a client or agent
disappears. A provisioned signaling channel, TURN usage, model requests and
speech processing have distinct costs. Measure them separately from the
device observer. Record connection state, run and turn correlation, tool
outcome, latency and shutdown reason. Keep raw audio, transcripts, coordinates,
tokens and SDP out of routine logs and shadows. Review managed harness memory,
trace capture and retention before enabling live telemetry there.
[Idle contract](cloud-agent-event-driven-architecture.md#idle-and-hosting-contract) · [Harness operations and costs](https://docs.aws.amazon.com/bedrock-agentcore/latest/devguide/harness-operations.html)

Roll out in stage order. For Stage 1, publish the catalog and provisioning
changes, re-enlist existing supported Things, deploy the scoped permissions
and compatible agent release, then expose the Office panel. Stage 2 adds the
harness configuration, model access and native caller. Verify invocation and
inline tool continuation with the agent's pinned C++ dependencies. Stage 3
adds the audio dependencies, selected speech backend and Office voice controls. At each
stage, use negotiated features so Office can explain what the connected agent
supports during mixed-version rollout. Qualify on virtual quad and check TBot,
QGroundControl coexistence, and teardown to zero running agent VMs. Update the
owning Office, agent and provisioning guides as each stage ships. [Office deployment](components/office.md#cloudflare-pages) · [Agent deployment](components/agent.md#deployment)
