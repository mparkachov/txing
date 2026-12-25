# Office conversations with a running agent

**Status — Stage 1 implemented.** [Qualification and rollout](https://github.com/mparkachov/txing/issues/205)

The [Stage 2 discovery qualification](https://github.com/mparkachov/txing/issues/215)
records the AgentCore results and the criteria that remained open. The
[virtual-quad Live video and MAVLink MCP PoC](#virtual-quad-live-video-and-mavlink-mcp-poc)
supersedes that qualification effort with a local, passive experiment.

An operator selects a device in Office and talks to its currently running cloud
agent. Stage 1 proves the connection with a fixed text reply. Stage 2 answers
questions from live device telemetry. Stage 3 adds a two-way spoken conversation
on the same Office connection. Each stage builds on the previous one and ends
with an operator acceptance check.

The initial devices are TBot and virtual quad, the two profiles supported by the
shared C++ agent. All three stages are read-only with respect to the device.
Executing a future request such as “fly around the virtual house” would require a
separate mission design covering execution authority, progress and cancellation.
A conversation starts in observation mode. The Stage 2 AgentCore PoC lets an
operator separately authorize lease-gated parameter queries for that
conversation. [Agent profiles and control authority](components/agent.md#profiles-and-lifecycle)

## Long-term vision — autonomous missions

Office is an optional operator interface. A configured mission such as “fly
around the house every three hours” must be able to start on schedule, run,
and record its outcome with Office closed for the entire flight. Mission
authority belongs to the authorized run, independently of any browser session.
An operator can join to observe or give instructions and can disconnect while
the mission continues. [Cloud run lifecycle](cloud-agent-event-driven-architecture.md) · [Office's role](components/office.md)

During a mission, video is analyzed continuously. Relevant observations and
action outcomes reach the harness and can prompt the model to request the next
action through MAVLink. Mission instructions determine when to report, wait,
or finish. For example, “Find the cat, report where it is, and wait for my
instruction” explicitly asks the agent to wait after reporting. The operator
can later review the video and say “land home” to continue that mission.

## Standards and reuse

Prefer published standards, firmware-supplied definitions, and maintained
implementations when extending the conversation. Operator questions serve as
acceptance examples for reusable capabilities. When an existing interface
falls short, identify the missing behavior before designing a txing-specific tool.

For example, MAVLink defines parameter reads, while ArduPilot publishes
machine-readable parameter descriptions for Copter and Rover. Those descriptions
can explain the meaning of a parameter reported by the connected vehicle.
Use live vehicle evidence for its presence and value. The agent owns the
txing-specific decisions about the selected run, operator authorization,
lease and observation freshness.
[MAVLink parameter protocol](https://mavlink.io/en/services/parameter.html) · [ArduPilot parameter definitions](https://ardupilot.org/dev/docs/mavlink-get-set-params.html)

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

## Stage 2 — Model-directed MAVLink telemetry questions

**Outcome.** An operator asks a question in ordinary language. The model in
the AgentCore harness decides whether it needs device observations, chooses
what to read, interprets the results, and writes the answer. Office sends the
operator's original text over the existing WebRTC conversation. The C++ agent
executes read-only telemetry lookups against the admitted device and run.

### Approved PoC — Harness-driven MAVLink discovery and parameter reads

This section records the design used for [milestone #18](https://github.com/mparkachov/txing/milestone/18).
Its qualification evidence remains in [#215](https://github.com/mparkachov/txing/issues/215).

The harness is the only tool client. The C++ agent binds each inline call to
the authenticated conversation, current Thing, peer and run. The model
discovers capabilities from live MAVLink. The compiled device profiles still
govern transport and lifecycle. The pinned dialect describes message fields,
while live evidence establishes vehicle identity, advertised capabilities
and what the agent actually observed. [Agent profiles](components/agent.md#profiles-and-lifecycle) · [AWS inline tools](https://docs.aws.amazon.com/bedrock-agentcore/latest/devguide/harness-tools.html)

The four operations describe the connected vehicle, inspect observed telemetry
by message and field, search its parameter inventory, and read named parameter
values. Each result carries source, availability and observation age. Mark
partial inventories explicitly. Invalidate inventory and outstanding queries
on peer or run replacement.

Parameter-name search uses a case-insensitive substring. An empty query
browses the reported inventory in pages of up to 64 names; `nextOffset` can
continue the same query. Pagination does not imply the inventory is complete,
and pages from a partial inventory may change if a later query refreshes it.
The conversation's existing call and time limits still apply. A complete
cached inventory can serve another page without acquiring a new lease.
Within each turn, a parameter read must use an exact name returned by that
turn's search results. An unsearched name returns `search_required` without
sending a device request; even a name supplied by the operator must first be
searched. The model still selects the query and returned name.

A separate `submit_answer` inline handoff carries the model-written reply and
its evidence IDs; it performs no vehicle operation. The agent validates the
submitted envelope and acknowledges its tool-use ID so later turns can remain
in the same harness session. Plain JSON completion remains a compatible
fallback. Malformed output and citations are rejected within the turn's bounded
retry and deadline limits.

**Enable parameter queries** starts off in each Office conversation. When
enabled, the agent can acquire a free device lease for a lookup, send
`PARAM_REQUEST_LIST` or `PARAM_REQUEST_READ`, correlate `PARAM_VALUE` replies,
and release that lease at lookup completion. Revocation, conversation end or
authority loss cancels pending queries and releases any lease acquired for
them. Passive lookups remain available during contention or ineligible
REDCON. In particular, virtual quad can observe MAVLink at REDCON 2 and
requires REDCON 1 for its flight-control lease. If traffic stops while chat
is connected, the model tells the operator that telemetry is unavailable.
[Device lease contract](contracts/board-mavlink.md) · [MAVLink parameter protocol](https://mavlink.io/en/services/parameter.html)

| Operator asks | Expected model behavior |
| --- | --- |
| “What kind of vehicle are you connected to?” | Discover live identity and observations, distinguishing confirmed capabilities from unknowns. |
| “Which parameters govern the telemetry connection? What is one set to?” | Search names from the vehicle, select a relevant parameter, and read its value. Explain any authorization, lease, or traffic limitation. |
| “Where are we?” | Request position and describe the measured location and when it was observed. |
| “And are we armed?” | Use conversation context to resolve “we,” then request a fresh armed state. |
| “Where are we, and are we armed?” | Obtain both observations and answer each part, including any unavailable field. |
| “What does ‘armed’ mean?” | Explain the term directly. A definition requires no live telemetry. |

Qualify these behaviors with paraphrases and inspect the tool calls as well
as the replies. Instruct the model to support each claim about **current**
vehicle state with evidence from the current turn. The PoC checks cited
evidence for provenance, availability and freshness, but it cannot reliably
verify that model-written prose agrees with that evidence or identify every
uncited claim. Treat the answer as model output, not a verified control signal;
when cited passive telemetry changes, one bounded replan invalidates the old
passive evidence and asks the model to select new observations. It never
repeats active parameter lookups as part of that retry. If data changes again,
the agent invalidates earlier time-limited evidence, asks the model for an
unavailable explanation, and does not perform further telemetry or parameter
lookups in that turn; the reply can still fail.
Record unsupported or contradictory claims during qualification. A follow-up
can use earlier messages to interpret the
question. The harness must fetch fresh evidence to answer “what about now?”
Qualify the real Office → agent → harness path on both virtual quad and TBot,
compare values with independent MAVLink observations, and record timings,
outcomes and interface limitations. Routine logs exclude chat text,
coordinates, parameter values and credentials. [PoC qualification](https://github.com/mparkachov/txing/issues/215)

### Production Stage 2 considerations for review after the PoC

The running C++ MicroVM remains the Office peer and telemetry owner. The
**first accepted Stage 2 text turn** starts the provider session. Auto-connect,
a second tab that receives **Busy**, and switching between device and video
views should all produce zero additional harness sessions. Voice and mission
execution belong to later work.

1. **Qualify and provision the managed harness.** Add a declarative
   `AWS::BedrockAgentCore::Harness` and its execution role to the agent
   deployment. Frankfurt supports the harness. The selected PoC model profile
   is `eu.amazon.nova-lite-v1:0`, which uses EU geographic inference
   from Frankfurt. Pin the selected model or profile, prompt, and explicit
   MAVLink read-tool allowlist in deployment configuration. Expose the harness ARN and
   qualifier to the agent after MicroVM restoration. Scope the MicroVM role's
   `InvokeHarness` and required `InvokeAgentRuntime` permissions to the selected
   harness. Scope the separate harness role to the selected inference resources
   and required runtime services. Office continues to authenticate to the agent.
   [CloudFormation resource](https://docs.aws.amazon.com/AWSCloudFormation/latest/TemplateReference/aws-resource-bedrockagentcore-harness.html) · [Regional support](https://docs.aws.amazon.com/bedrock-agentcore/latest/devguide/agentcore-regions.html) · [Model geography](https://docs.aws.amazon.com/bedrock/latest/userguide/model-card-amazon-nova-lite.html) · [Harness IAM](https://docs.aws.amazon.com/bedrock-agentcore/latest/devguide/harness-security.html)

   The project's pinned AWS C++ SDK 1.11.913 contains the `bedrock-agentcore`
   client and its event-stream handlers. Add that client to the ARM64 agent
   build. Prove a round trip using synthetic telemetry, restored execution
   credentials and the same session ID across the tool handoff. Measure cold
   and warm latency and the effect on the existing release publisher's build
   budget. Explicitly disable managed Memory, configure bounded idle time and
   session lifetime, and check what the service records by default. Inspect
   traces and logs with synthetic markers. Enable live telemetry only after
   confirming that routine logs and traces exclude message and tool payloads.
   Record timings, counts and outcomes only. Verify follow-ups with Memory
   disabled and measure how quickly provider compute drains after disconnect.
   [Pinned build](../agent/CMakeLists.txt) · [Memory defaults](https://docs.aws.amazon.com/bedrock-agentcore/latest/devguide/harness-memory.html) · [Tracing and limits](https://docs.aws.amazon.com/bedrock-agentcore/latest/devguide/harness-operations.html)

2. **Expose typed observations from the current MAVLink peer.** Keep the
   selected autopilot's latest heartbeat and global position. For `armed`,
   decode the heartbeat's armed flag. A missing or expired heartbeat gives
   an unknown armed state. For `position`, decode latitude and longitude.
   Record monotonic receipt time and peer generation at ingress, before
   queueing. Decode and validate the common-dialect checksum, source system
   and component, and latitude/longitude ranges. The existing transport
   check validates MAVLink 2 framing only. Preserve the existing observation
   stream for QGroundControl. Invalidate the snapshot on disconnect, peer
   replacement, vehicle identity change or run end. Validate requested fields
   against the published tool schema and return availability per field.
   [Native receive path](../agent/src/core.cpp) · [MAVLink fields](https://mavlink.io/en/messages/common.html#GLOBAL_POSITION_INT)

   | Profile | Rule for reporting current position |
   | --- | --- |
   | Virtual quad | Require a connected current peer, selected autopilot heartbeat age below 2.5 seconds and position age below 2 seconds. Test both exact expiry boundaries. Camera state is independent. |
   | TBot | Initially report position unavailable. Qualify through passive observation at REDCON 2 and 1, recording source, estimate validity, heartbeat and position interarrival statistics during stable reception and link loss. Enable numeric answers only with a documented, tested maximum age based on that evidence. |

   Return degrees and sample age for the first release. Distinguish an
   unsupported profile, a missing estimate, a stale observation, and a lost
   peer. The quad configures its position stream at 5 Hz. The TBot defaults
   specify no corresponding rate. Keep altitude outside the initial answer.
   [Quad stream configuration](../devices/virtual-quad/runtime/arducopter.parm) · [TBot defaults](../devices/tbot/ardupilot/defaults.parm) · [Office freshness rules](../devices/virtual-quad/web/virtual-quad-flight.ts)

3. **Run one cancellable turn per admitted conversation.** Allocate a
   random UUID session ID bound locally to the verified subject, Thing,
   run, and admitted viewer generation. Keep provider I/O on a bounded worker
   outside the conversation event loop and device observation thread. Forward
   each user turn to the harness with the telemetry tool available. The model
   can answer directly or select fields to look up. For a tool call, assemble
   the streamed name, arguments, and `toolUseId`, wait for the `tool_use`
   handoff, validate the request, and return the matching `toolResult` in the
   same session. Resume the model to compose the final text. Permit bounded
   subsequent lookups when the first result prompts another question about the
   data. Apply a per-turn call limit and one overall deadline. Deduplicate
   repeated turn and tool-call IDs.
   [Current fixed responder](../agent/src/conversation_master.cpp) · [AWS inline continuation](https://docs.aws.amazon.com/bedrock-agentcore/latest/devguide/harness-tools.html)

   Deliver the model's answer with the observations it used. Retain those
   observations with the pending turn so numeric values, units, and sample
   times can be checked against the exact tool results. Ask the model to
   distinguish measured facts, unavailable fields, and inferences. Reject
   invalid or stale citations, and reject unavailable citations when they are
   offered as current evidence. Reject model-declared current claims without
   current evidence. These checks do not prove that the prose is supported or
   that the model classified every claim correctly. On an uncertain
   continuation, discard the provider session before the next explicit turn.
   On token expiry, run change, lost authority or disconnect, cancel outstanding
   work and discard late completions. Check viewer generation and turn ID
   before delivery.

4. **Negotiate Stage 2 in the existing Office chat.** Propose an optional
   `telemetry_v1` feature in `auth` and `ready` on
   `txing.conversation.v1`. Both sides must opt in. Older clients and
   agents retain Stage 1 text behavior. Keep the existing single pending turn
   and correlated `reply`. Add correlated `turn_error` for provider failure
   or timeout while a peer is healthy. Fixed error codes distinguish invalid
   model replies, unavailable evidence, provider failure, and interrupted work
   without sending provider or telemetry details. Mark that turn failed and
   allow a fresh operator message. An unavailable measurement is an answered turn.
   Loss of the run or peer still interrupts pending work.
   [Office protocol](../office/src/agent-conversation.ts) · [Office panel](../office/src/AgentChat.tsx)

   Office currently closes the entire conversation after ten seconds without
   a reply. Propose a 30-second **total** native budget across all tool calls and
   model continuations and a 35-second Office watchdog for the negotiated feature. Clip
   native work to the remaining authorization and run lifetime. Tune the
   budgets against cold and warm measurements before rollout.

5. **Qualify and roll out.** Cover telemetry decoding and stale generations,
   fragmented tool events, duplicate turns, denied and throttled calls,
   disconnect during continuation, and mixed Office/agent versions. Run the
   agent tests, Linux ARM64 package check, shared AWS tests and Office tests,
   lint and build. Deploy the harness and IAM, prove the synthetic round
   trip, publish the compatible agent, then publish Office. Rollback disables
   Stage 2 negotiation for subsequent connections and restores fixed replies.

   Exercise the four example questions above with varied wording and a
   change in fixture values between turns. Verify the model selected the fields,
   used current-turn evidence, and composed the replies. Include a mixed
   available/unavailable result and a definition answered without a tool call.
   On virtual quad, compare two independently observed positions at their
   sample times, including after the simulated position changes. Confirm
   an expired sample and a TBot without a qualified estimate produce distinct
   explanations. Repeat with the camera off at REDCON 2, QGroundControl
   observing, a second Office tab, and a replacement run while a turn is
   pending. Verify that every chat-originated uplink is an authorized parameter
   query and that the query lease is released. Record zero replayed
   turns, zero harness invocations for an empty chat, and bounded teardown
   for both compute lifecycles. Preserve aggregate qualification evidence in
   the implementation issues.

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
  answer to the speech service for voicing. The same telemetry evidence feeds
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

## Virtual-quad Live video and MAVLink MCP PoC

[PoC milestone #20](https://github.com/mparkachov/txing/milestone/20) ·
[Earlier AgentCore qualification #215](https://github.com/mparkachov/txing/issues/215)

The local macOS agent observes a registered virtual quad. The operator starts
and stops the simulator through the existing controls and closes Office before
the end-to-end camera check. The native foreground probe owns the OpenAI
session for that simulator activation. The simulator remains the authority for
readiness and control. The PoC scope is passive telemetry and video on virtual
quad. Flight, active parameter queries, and changes to Office, the managed
AgentCore harness, or production rollout are outside the experiment.
[Virtual quad lifecycle and agent observation](virtual-quadcopter-architecture.md#agent-observation)
· [MAVLink authority](contracts/board-mavlink.md#shared-local-and-webrtc-interfaces)

The local qualification runs `mavlink-mcp` 0.1.4 and OpenAI `tunnel-client`
v0.0.23 together in a disposable Linux ARM64 container. For simulator checks,
the agent's existing loopback UDP output reaches the MCP server through the
container port published on `127.0.0.1:14550`. The tunnel client connects to
Secure MCP Tunnel and invokes the MCP server over stdio. The Responses tool
configuration permits only `get_status` and
automatically approves that read. The agent runs in observation mode and the
MCP server runs with actuation disabled. Compare armed state and flight mode
with an independent MAVLink observer, and confirm zero lease acquisitions and
zero MAVLink frames forwarded upstream.
[Passive telemetry qualification](components/agent.md#virtual-quad-passive-mcp-qualification)
· [MAVLink MCP](https://pypi.org/project/mavlink-mcp/0.1.4/)
· [Secure MCP Tunnel](https://developers.openai.com/api/docs/guides/secure-mcp-tunnels)

The foreground `--live-poc telemetry|video` probe uses the pinned WebRTC SDK and
libcurl to negotiate a direct peer with `gpt-live-1.2`. The peer carries Opus
silence and the `oai-events` data channel. Video mode adds a send-only
H.264 track. The agent forwards the quad's existing
encoded access units through a bounded worker. It derives keyframe status from
the H.264 payload, translates the incoming RTP clock for the outgoing sender,
and resumes after a discontinuity at a usable keyframe with SPS and PPS.
Probe mode rejects combinations with manual control, cloud attachment, or
local chat. The session uses `store: false` and `include_input_audio: false`.
[Live session API](https://developers.openai.com/api/reference/resources/live/methods/create)
· [Native telemetry qualification](components/agent.md#native-gpt-live-telemetry-qualification)
· [Headless camera qualification](components/agent.md#headless-gpt-live-camera-qualification)
· [Visual delegation](https://developers.openai.com/api/docs/guides/live-delegation#add-images-and-visual-context)

Responses delegation uses `gpt-6-luna` by default. A standalone Luna request
first verifies the tunnel against fake and simulated telemetry. In telemetry
mode, a fixed typed status question then verifies the managed delegation and
the MCP result. For the camera check, GPT-Live delegates when it has a stable
view. A passing response describes an independently corroborated scene detail
omitted from the prompt and agrees with a current `get_status` result from the
same delegation. The native probe compares the answer to an operator-observed
landmark locally. A separate camera-withheld attempt in a fresh session leaves
the track empty and checks that the model acknowledges the missing view. Repeat
the positive headless case with `--live-poc-model astra` after Luna qualifies
direct simulator media. Use the same prompt, scene, direct media path, tunnel,
tools and pass criteria in the fresh Astra session.

Start a Live session only with fresh telemetry and, in video mode, ready
camera input. End the attempt within two minutes and close on telemetry loss,
required camera loss, simulator replacement, expiry or operator exit. Start
fresh MCP and Live sessions between attempts. Qualify negotiation, timestamps,
keyframe recovery, buffering and teardown with native tests. In live checks,
interrupt the tunnel and stop the simulator in separate attempts. Confirm
that unavailable data is reported and late results are discarded.

Check OpenAI project access and data settings using synthetic data before
sharing simulator media. Record versions, timings, usage, tool names and
outcomes, and retain failed attempts. Keep credentials, SDP, raw media,
transcripts and telemetry payloads out of routine logs and GitHub.
[OpenAI data controls](https://developers.openai.com/api/docs/guides/your-data)

### Direct simulator media

[#241](https://github.com/mparkachov/txing/issues/241) qualifies direct video
with Luna before the [Astra compatibility check](https://github.com/mparkachov/txing/issues/240).
The simulator media worker sends access units from its existing H.264 encoder
to GPT-Live on a separate WebRTC peer. That peer uses the encoder clock and
waits for a decodable keyframe after a discontinuity. The agent opens its
MAVLink observer and signaling connections, with zero incoming camera frames
in direct mode. The agent relay remains an explicit comparison mode.

A dedicated authenticated KVS data-only connection on `<Thing>-live-signaling` carries offers, answers,
and session status between the simulator and agent. The simulator owns the
WebRTC peer. The agent uses its OpenAI project key to create the Live session,
returns the SDP answer to the simulator, and observes and closes the session
over the Live sideband connection. Bind the exchange to the current simulator
activation and attempt, and expire it on signaling loss or activation
replacement. The agent supplies read-only telemetry through the same loopback
UDP and Secure MCP Tunnel path.
[Live sideband](https://developers.openai.com/api/reference/resources/live/sideband-websocket)

Qualify ICE connectivity from the simulator Lambda using synthetic input,
then run the headless Luna scenario, camera-withheld comparison, and
independent signaling, tunnel, and simulator interruption checks. Capture the
ICE route, camera frame counters at both endpoints, and the passive MAVLink
counters before Astra uses the direct path.

## Local Office chat through GPT-Live

The foreground Mac agent can select a Live/Luna turn handler for the existing
authenticated local Office conversation. Each typed status turn opens a fresh
GPT-Live session, passes the Office question to managed Responses delegation,
and uses Luna with the existing passive MCP tunnel. The agent correlates the
delegation, `get_status` result, and Luna answer before returning a text reply
and evidence to that Office turn. The turn follows the verified simulator
activation and fresh MAVLink heartbeat, and it closes on viewer disconnect or
deadline. This provider selects the read-only virtual-quad profile and exposes
only `get_status`.
[Local operation](components/agent.md#local-office-chat-with-gpt-live-and-luna) · [#242](https://github.com/mparkachov/txing/issues/242)

For the opt-in direct camera path, the Mac agent opens Live as soon as it
verifies REDCON 1 for the current simulator activation. It brokers SDP through
the authenticated KVS signaling channel while the simulator sends encoded
frames directly to GPT-Live. The agent receives zero camera frames. The camera
keeps streaming with Office closed, subject to the simulator readiness and
signaling lease. The agent reconnects after transport loss or session expiry
while the activation remains current.

In Office, Send adds a typed user item and requests a Luna response over Live
sideband. The agent matches the completed response and `get_status` evidence
to the pending turn before delivering a reply. Returning a turn leaves Live
open. Office disconnect cancels delivery of the pending turn. Per-turn
deadlines and activation checks prevent late results from crossing into a new
turn or simulator run.
[Direct camera in local Office chat](components/agent.md#direct-camera-in-local-office-chat) · [#245](https://github.com/mparkachov/txing/issues/245)

## Operations and rollout

Use the existing run deadline and REDCON 4 idle contract for all stages.
Closing a conversation releases its chat peer. The agent-owned direct camera
session follows simulator readiness and the signaling lease. Bound harness
session idle time and lifetime to limit residual compute if a client or agent
disappears. A provisioned signaling channel, TURN usage, model requests and
speech processing have distinct costs. Measure them separately from the
device observer. Record connection state, run and turn correlation, tool
outcome, latency and shutdown reason. Keep raw audio, transcripts, coordinates,
parameter values, tokens and SDP out of routine logs and shadows. Review managed harness memory,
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
