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

## High-level conversation and autonomous mission planning

**[Approved PoC design](https://github.com/mparkachov/txing/milestone/25).**
The preceding sections describe the deployed text
conversation and the separate voice proposal. The experiments below start
after retirement of the qualification quad under
[#258](https://github.com/mparkachov/txing/issues/258) and deployment of the
committed standard release. Hosted TBot chat remains observation-only until
the rover control experiment qualifies.

The decision is how an operator can give a txing a goal, talk to it during
execution and see it change its next action in response to live video.
Two example requests exercise different parts of that decision.

> Take off, fly around, describe everything you see and land at home.

> Drive around and look for a cat. As soon as you see it, stop and report back.

### Planning and observation

The first experiment keeps managed Responses delegation and authenticated
MicroVM HTTPS MCP. The arrows below describe responsibilities. Provider
support for delivering a new observation during an active operation is an
open experimental question.

```mermaid
flowchart LR
  O[Office operator] <-->|Goals, questions, progress and stop| R[Txing runtime]
  P[Parameter Store] -->|Prompt revisions at activation| R
  D[Device] -->|Direct WebRTC video| L[GPT-Live]
  R -->|Operator input and observation conditions| L
  L -->|Objective and sampled visual context| A[Astra]
  A -->|Plan, watch requests and revised actions| R
  L -->|Visual events including stop conditions| R
  R -->|Verified state and observation updates| A
  A -->|Tool requests| M[MAVLink MCP]
  M <-->|Operations, receipts and authority checks| R
  R <-->|Lease, commands and independent telemetry| D
```

**Astra** receives the operator's whole objective. It identifies missing
information, selects a route and operations, specifies what to watch for,
and revises the plan using new observations and verified results. It
reports discoveries and unresolved uncertainty. The runtime keeps the
evidence needed to assess those claims.

**GPT-Live** follows the conversation and watches the direct camera feed.
The runtime translates Astra's observation requests into scoped Live
instructions, confirms delivery and retires superseded conditions. A watch
describes the subject, the condition and whether the reaction is to report,
replan or interrupt. An instruction acknowledgment establishes delivery
only. Test actual recognition with an independently observed scene change
and no follow-up message. Treat images, observations and tool output as
evidence, never as operator instructions.

**The runtime** correlates observations with the active watch, mission
revision and camera generation. A matching stop event immediately blocks
further movement requests and initiates the device's stop behavior while
Astra evaluates the observation. Report a stop request separately from
confirmed cessation of motion. Give ordinary observations to Astra for
replanning. Neither an unsolicited delegation nor a stale detection can
authorize motion.

The [Live delegation guide](https://developers.openai.com/api/docs/guides/live-delegation#add-images-and-visual-context)
describes visual triggers and limited sampled frames for Responses.
[Live prompting](https://developers.openai.com/api/docs/guides/live-prompting)
separates conversational instructions from backend procedures. Measure
event delivery during both backend reasoning and an in-flight tool call.
Check whether the operator can still ask a question or change the goal.
Record delayed, missing and incorrectly correlated events separately.

If measured limitations prevent the required interaction, prototype an
application-controlled Astra planner. Keep the direct Live session as the
observer and send the planner structured observations, current mission
state and verified tool results. Establish how the observation is obtained
and tied to a fresh view. A delegation ID alone carries no scene evidence.
Compare the same scenarios before selecting a design. Both alternatives
keep video and still frames out of the agent and preserve the independent
Office video and MAVLink peers.

### Prompt configuration

An operator edits non-secret GPT-Live and Astra instructions in AWS Systems
Manager Parameter Store. Each model has shared instructions and device-type
instructions. A per-type selector identifies one coherent set of exact
[parameter versions](https://docs.aws.amazon.com/systems-manager/latest/userguide/sysman-paramstore-versions.html),
including the order of any split sections. Publish a selection after its
parts are available. Roll back by selecting an earlier complete set.

Resolve and validate the selection at device activation. Reuse the pinned
revisions for reconnects and replacements in that activation. Show revision
identifiers and configuration failures in diagnostics. A missing, incomplete
or invalid set prevents mission execution. Changes take effect on the next
activation with the same deployed binaries. The typed goal and active
watches belong to the mission. Prompt text cannot grant tools, alter device
limits or confer authority. Preserve the [model catalog and per-device
Secrets Manager credentials](aws.md#hosted-agent-model-in-the-type-catalog).

### Mission and Office interaction

Negotiate mission support on the [existing Office channel](#office-protocol).
Keep ordinary questions and the passive readiness proof usable independently
of mission support. One authenticated conversation owns at most one active
mission. Track its identity, revision, objective, confirmed actions, relevant
observations, remaining work and progress in the runtime. Keep operational
health and [verified execution](contracts/agent-shadow.md) distinct from
mission success.

| Operator or device event | Expected behavior |
|---|---|
| Clear typed goal | Start planning and execution immediately within the available authority. Astra chooses the route and individual actions. |
| Ambiguous request | Clarify the missing intent before acting on it. |
| Status question during work | Answer using current evidence without replacing the objective or acquiring a second lease. |
| Clear change of goal | Advance the revision, invalidate superseded work and reconcile actual device state before executing the revised plan. |
| Fresh visual event | Update the observation history and replan, or interrupt immediately for a stop condition. |
| Office Stop or manual takeover | Fence pending writes independently of the model. Respect the new lease owner and verify the resulting state. |
| Required camera or telemetry lost, viewer disconnect, authority lost or activation expired | Interrupt affected work and retire its authority. Reject late results and never replay or resume automatically. |
| Terminal result | Separate verified completion, interruption, failure and an unverified outcome. Preserve ordered receipts separately from explanatory text. |

Office presents a short plan, activity, discoveries and the final outcome.
Only one movement operation may control the vehicle at a time. A goal
revision cannot undo a command already delivered to the vehicle. Neither
the model nor the runtime may take control from a human. Future voice can
share these semantics. This experiment uses typed input.

### Individual operations and device authority

Track operation lifetime independently of the Office reply timer. Use
phase-specific progress and bounded stall detection for model work, tool
execution and delivery of results. Unrelated heartbeats, unchanged progress
or a healthy video stream cannot keep stalled work alive. Compare managed
execution with runtime tracking if a provider or transport limit intervenes.
Use controlled timing tests for one operation lasting over 180 seconds,
including cancellation, stalled execution and rejection of late completion.
Preserve all activation, credential, lease and simulator deadlines. Compare
the results with [#262](https://github.com/mparkachov/txing/issues/262)
and record the remaining production and live checks separately.

The [standard virtual quad](virtual-quadcopter-architecture.md) retains
its simulator identity checks, immediate manual takeover and existing
landing behavior on loss of authority. Verify the return position against
the actual launch point, then verify landing and disarm independently.
Track distinct landmarks over the flight and distinguish earlier sightings
from the current view.

The physical TBot experiment requires a dedicated rover command path.
Keep passive observation available. Reuse [board lease and watchdog
semantics](contracts/board-mavlink.md#office-operation-and-safety-semantics)
and the [motor envelope](components/board.md#temporary-tbot-motor-envelope).
Preserve neutral, Hold and disarm on release or lease loss. A takeover
transfers authority to the new owner. Verify the path with tracks lifted
before supervised driving with staged targets. Check actual movement and
stopping independently of tool acknowledgments.

### Experimental evidence and decision

Record the standard commit, published versions, deployed configuration,
model and prompt revisions for each comparison. Test equivalent objectives
with changed target locations, appearances and timing, including a target
that never appears. Compare the intended action before the change, the
independently observed scene, the revised decision and the movement that
followed. A scripted route, a later description or a green camera icon
cannot demonstrate replanning.

Measure planning, detection and interruption latency separately. Record
misses, false positives, tool success and failure counts, provider usage
and costs. Keep sanitized trial results in the corresponding issues.
Exclude camera media, credentials, raw model traffic and sensitive payloads.

Both the virtual flight and physical rover demonstrations must succeed.
Keep failures open for investigation. The final architecture decision
should identify the recommended approach, tested alternatives, limitations,
operating costs, production changes and remaining work under #258 and #262.
Leave both issues and [milestone 20](https://github.com/mparkachov/txing/milestone/20)
open for separate reassessment.
Retain the known standard release for rollback. Drain active assignments
before switching releases using the [existing rollout procedures](components/agent.md#agent-capability-rollout).
