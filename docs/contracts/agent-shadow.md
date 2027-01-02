# Cloud agent shadow

The `agent` capability owns the `agent` named shadow for cloud operational
diagnostics. TBot and virtual quad opt in through their manifest capability
lists. Provisioning and discharge use the same declared
capability-to-shadow mapping as other capabilities. The
[TBot schema](../../devices/tbot/aws/agent-shadow.schema.json) and
[virtual quad schema](../../devices/virtual-quad/aws/agent-shadow.schema.json)
define the fields for each device type. See the [stopped default](../../devices/tbot/aws/default-agent-shadow.json)
and [running example](../../devices/tbot/aws/fixtures/agent-shadow.json) for
the common execution fields. The shadow has no desired state or command interface.

## Ownership and interpretation

The C++ controller is the sole operational writer. Provisioning may create a
missing stopped default; re-enlistment preserves existing payloads. Manual
initial replacement is described in the [agent guide](../components/agent.md#legacy-retirement).
Cloud runtimes expose status for controller sampling and verify current
assignment/lifecycle themselves; they do not update the shadow or invoke an old
readiness controller. Local runs log locally and never write this shadow.
Runtime IAM must grant no `agent` shadow write permission.

| Reported field | Meaning |
| --- | --- |
| `run.id` | Opaque controller-persisted launch identity, allocated before launch and reused for ambiguous-launch retries |
| `run.microvmId` | Hosting service identity, present once known; not a device identity or authentication credential |
| `run.readinessProfile` | `live-mcp` identifies each hosted assignment from reservation onward. Missing chat evidence leaves this run unavailable in Office. |
| `run.release` | Exact immutable agent release version in `MAJOR.MINOR.PATCH` form; replacements do not silently change existing runs |
| `activation.id`, `startedAt`, `deadline` | Persistent device activation and its absolute cloud execution limit; shared by all replacement runs |
| `lifecycle.state` | `stopped`, `starting`, `running`, `stopping`, `expired`, or `error`; describes cloud execution rather than WebRTC readiness |
| `lifecycle.verifiedAt` | Time the controller last verified authoritative device lifecycle and current assignment; required when starting/running |
| `endpoint` | Authenticated HTTPS base URL for the current running MicroVM; no raw UDP/IP fields, credentials, or attachment token |
| `runtime.runId`, `sampledAt` | Identity and receipt time of the controller's fresh runtime sample |
| `runtime.mavlink.state`, `lastError` | Independent MAVLink connection state and actionable operation/error detail |
| `runtime.video.state`, `framesReceived`, `lastFrameAt`, `lastError` | Independent video state, cumulative encoded frames delivered to the operator in this run, last frame receipt time, and its error |
| `runtime.chat` | [Hosted readiness](#hosted-chat-readiness) for the current run, including independent direct video reception |
| `runtime.control.state`, `lastError` | `observing`, `acquiring`, `held`, or `lost`; sampled session authority, not a grant to the reader |
| `lastError` | Controller/launch/lifecycle error; does not replace individual connection/control errors |
| `controller` | Durable reconciliation state: last verified projection version, source timestamp and activity, last inactive observation time, the start of any controller verification outage, and the current run's activation, phase, and exact non-secret launch request |
| `controller.stopRequestedAt` | First stopping-write time for the current run; repeated writes retain it so witness's two-minute repair grace cannot be postponed |
| `controller.lastRunId` | Most recently reserved run, retained after clearing the assignment. A replacement within the same activation changes this ID. |
| `controller.pendingCleanup` | Unresolved superseded launch IDs. Each scoped repair can clear only its own entry. Absent when empty. |
| `lastShutdown` | Most recent [verified shutdown](#verified-shutdown) of an assigned run. Retained across new reservations. |

Times are integer Unix epoch seconds in UTC except for fields ending in `Ms`,
which use Unix milliseconds. `sampledAt` is the controller's
sample receipt time; it must not be refreshed by replaying a cached response.
`lastFrameAt` is wall-clock receipt time for diagnostics, not the presentation
timestamp delivered by the operator interface. Counters reset with `run.id`.
Errors retain useful operation context without credentials, tokens, or signed
URLs. A healthy MAVLink connection must not erase a video error, or vice versa.
The launch request may contain only operational configuration and identities;
it must never contain credentials, an attachment token, or another secret.
The MicroVM launch `clientToken` is an idempotency identity, not an
authentication token; it is the same non-secret opaque ID stored as `run.id`.

Nullable fields may be absent: AWS IoT applies null updates as property deletion.
The default includes explicit nulls for initialization; its stored response may
contain only `lifecycle.state=stopped`. Consumers treat missing nullable fields
as null, not as retained values. Service `metadata`, `version`, `timestamp`, and
`clientToken` may accompany the payload. Partial update requests are not full
schema documents.

## Verified shutdown

The controller writes `state.reported.lastShutdown` in the same version-conditional
update that clears `run`, `endpoint`, `runtime` and the run's controller fields.
It rechecks the activation, run and host identities after the provider read.
Conflicts require a fresh read. Normal updates omit the record. A new record
explicitly deletes optional fields that no longer apply because IoT merges
nested properties.

| Field | Meaning |
| --- | --- |
| `activationId`, `runId` | Identities of the retired assignment, even if a new activation has already arrived |
| `microvmId` | Required for a known host |
| `requestedAt` | First persisted stop request when present. A host can exit independently. |
| `terminatedAtMs` | Provider termination time when returned by AWS, with millisecond precision |
| `verifiedAt` | Controller time after confirming the outcome |
| `reason` | Observed context at verification, one of `device_inactive`, `activation_expired`, `activation_replaced`, `controller_stop`, `host_terminated` or `hosting_cutoff` |
| `outcome` | `terminated` requires a matching GetMicrovm result of `TERMINATED`. `absence_verified` requires `hosting_cutoff` and a conclusive scoped inventory after the saved hosting limit for an unidentified launch. It has no host ID or termination time. |

A termination request, `TERMINATING`, a missing host response and a lost
launch response all leave shutdown unconfirmed. A superseded ambiguous
launch blocks confirmation until its separate cleanup succeeds. After a
successful receipt write the controller emits an `agent_shutdown_verified`
event to its log with the Thing name and the fields above. The shadow holds
one receipt. The log provides history without launch payloads, endpoints,
credentials or conversation content.

For [Office](../components/office.md#verified-shutdown), the live device
projection must report REDCON 4 and explicit agent inactivity. Its version
and source timestamp must match the controller's verified inactive observation.
Require a stopped lifecycle, no current assignment, pending cleanup, authority
or unresolved error, and a receipt matching both `activation.id` and
`controller.lastRunId`. On the virtual quad the stopped simulation's last
session must match the projected session and the receipt's activation.
A controller-confirmed inactive device with no activation, reservation or
receipt can sleep without a launch. The initial stopped default alone provides
no such confirmation. A receipt remains valid while the identity and
projection still match. It never grants authority or renews an activation.

## Lifecycle, authorization, and fencing

`starting` reserves run/release identity and an activation before a launch.
`running` means the controller verified cloud execution and its assignment;
connections can independently be disconnected, connecting, connected, or in
error. An endpoint is allowed only for a running run with a known MicroVM ID.
Temporary media/telemetry loss belongs to session recovery, not process
replacement. The fixture deliberately shows video failure with MAVLink intact.

`stopping`, `stopped`, `expired`, and `error` expose no usable endpoint. A final
run/sample may remain for diagnosis, explicitly tied to its original identity
and timestamp; it cannot establish present control or connectivity. Expiry
retains the activation record and deadline so a repair pass cannot restart the
same activation. Total cloud execution is at most fifty minutes from activation
under the [session duration limit](../components/agent.md#session-duration),
including retries, replacements, and publication. A new TBot budget requires
a verified inactive-to-active transition. A new virtual-quad budget requires
a verified new simulator session ID.

The controller accepts an activation budget of 1–3000 seconds, defaulting to
3000. It changes only newly created
activations; replacing a run, publishing or changing configuration leaves an
existing activation's ID/start/deadline intact. The shadow requires no new
configuration field: the saved absolute deadline remains authoritative. See the
[agent validation guide](../components/agent.md#validation-and-known-limitations).

A fenced launch with no known MicroVM ID remains reserved for its activation.
A later directly observed and unexpired TBot activation may supersede that unknown
reservation with a conditionally persisted new run. The old request is never
retried; late results cannot alter the replacement, and the controller retains
scoped recovery for the superseded launch. Assignment revocation leaves compute
recovery pending. Runs with a known MicroVM ID retain that identity
until terminal state is confirmed. Virtual quad also retains an unidentified
reservation across session changes. The controller binds an identifiable orphan
to its fenced reservation before termination. If no VM identity becomes known,
the repair pass waits for the pinned hosting lifetime to elapse and checks for
unassigned live VMs in the saved image before clearing the reservation.

For TBot, the controller must directly observe verified inactive and then active states
to recognize a later transition. If the inactive interval is missed, it retains
the expired activation and fails closed until another such transition is
observed. An incomplete or unreadable projection is not evidence of inactivity.
Witness retains no separate activation history for repair.
An initially active projection without an earlier inactive observation also
fails closed. The controller rejects missing, repeated or older Sparkplug
source timestamps as transition evidence, including old last-will timestamps;
the shadow's own version alone cannot rule out a replayed source message. The
budget begins at the ready transition's Sparkplug source time, capped by
Witness's recorded ingest time. Replay retains the original transition time.
If the deadline has already passed when the controller verifies the event, the
activation expires without starting a VM.

For virtual quad, fresh MAVLink readiness at REDCON 2 is sufficient to launch.
The controller and runtime verify the simulation shadow and matching Sparkplug
projection at REDCON 2 or 1. Both sources must identify the same session, and
the Sparkplug payload timestamp must meet the readiness watermark. An early
run keeps its original hosting deadline through REDCON 1. Runtime authority is
bounded by the startup deadline while the simulator is starting and by the
flight deadline once it is operational. The runtime stops at readiness expiry
even if another shadow read fails. A rapid restart establishes a new activation
through its matching session ID.

The controller must compare the current run and activation before every write,
use version-conditional shadow updates, and resample after conflicts. Samples
must match `runtime.runId == run.id` and the currently assigned MicroVM. Changing
run identity clears the old endpoint and sample before publishing the new run.
Late responses from superseded runs cannot restore either. Orphan termination
and launch reconciliation remain controller responsibilities.

The independent [Witness shutdown watch](../components/witness.md#agent-shutdown-watch)
receives one-time checks for the recorded Thing, activation and run. Its stop-only
authority uses a verified off agent shadow or an expired persisted deadline after
the grace period. The controller remains the operational shadow writer and launch
authority.

The JSON Schema checks structure and lifecycle/endpoint constraints. Dynamic
identity equality, monotonic deadlines, elapsed time, freshness, and conditional
write authorization are enforced and tested by the controller/runtime. A valid
JSON document alone proves none of them.

Readers retain both identity and freshness. Shadow `timestamp` is not evidence
that every nested status was sampled then. Attachment discovery must verify
current assignment, active device lifecycle, unexpired deadline, and live
authenticated endpoint rather than trusting a stored URL or sample alone.
The runtime polls authority every two seconds and stops after fifteen seconds
without verification. Stale assignment or shutdown releases control and denies
usable attachment. Attachment uses short-lived, port-scoped AWS authentication,
one manual attachment, and the existing cloud session/lease.
The controller stores `controller.unverifiedSince` when its own verification
first fails. On a later pass after fifteen seconds of continuous failure, it
fences the run unless authenticated status for that exact running assignment
proves that the runtime has verified its authority within fifteen seconds,
including the time spent fetching status. This evidence can only defer a stop;
it cannot authorize a launch or endpoint or extend the activation. A successful
controller verification clears the timer. It is independent of the last
controller sweep, optional in older records, and never represents an inactive
edge. A clock reversal across a persisted failure interval fences the run.

## Device and Office boundaries

The registry declares `agent` for supported device types. The rig publishes
`capability.agent` for TBot at born REDCON 1 or 2. The simulator controller
publishes it for virtual quad when MAVLink is ready at REDCON 2 or 1. The
`agent` shadow records actual cloud execution and errors. Device readiness
determines REDCON and flight authority. Missing or invalid availability is
unverified. Explicit false or registry capability removal revokes execution.
Office reads the `agent` shadow for every device declaring `agent`. The
green badge on both the rig card and device header requires that Sparkplug
reports eligibility and the agent shadow identifies a verified `running` run
with an unexpired activation deadline. Virtual quad also requires the matching
fresh simulator session. Office treats lifecycle verification aged 135 seconds
or more as unavailable. Controller follow-ups are rounded to the next minute,
and EventBridge Scheduler can deliver within that minute; the remaining margin
allows processing and Office polling. A missed or delayed verification can leave
the badge available for longer, while the agent independently checks its run
and device authority before accepting conversation work.
The badge can show a running agent at REDCON 2 with the camera off. Debug shows
the MAVLink and video connection states and control ownership separately.
Both device types also require the chat proof below. Older assignments without a readiness profile remain unavailable in Office.
The [yellow badge](../components/office.md#capability-badges) indicates a
transition. It cannot grant chat access, preserve eligibility or confirm shutdown.

### Hosted chat readiness

For `run.readinessProfile=live-mcp` the controller still publishes the
running assignment and endpoint during startup. The attachment service
needs that endpoint before it can accept the grant. The controller verifies
the same active assignment and projects only these fields from authenticated
runtime status into `state.reported.runtime.chat`.

| Field | Contract |
| --- | --- |
| `available` | True after an internal GPT-Live delegation to the configured model returns one successful passive `get_status` and the answer and tool agree with fresh independent MAVLink. Requires a serving conversation endpoint, live session, sideband, valid MCP grant and current telemetry. |
| `live.state` | `connecting`, `connected` or `disconnected`. Connected includes the control channel. |
| `live.videoConnected` | Boolean. True when the current direct video interval has receiver progress and fresh samples. Independent of Office playback and optional for chat. |
| `model.id`, `model.state` | Pinned API identifier when configured. Verification state is `pending`, `verified` or `failed`. |
| `mcp.state` | `starting`, `granted`, `verified` or `failed`. Installing a credential alone establishes only `granted`. |
| `verifiedAt`, `reason` | Unix seconds of the current proof while available. Otherwise a bounded reason identifies configuration, service, tool, connection or verification issues. |

Both badges and the chat panel require a matching `runtime.runId`, current
activation, verified dependencies and `runtime.sampledAt` less than 15
seconds old. The controller samples health independently of the verification
question. When lifecycle events are quiet, the [assigned MicroVM requests a
check](../cloud-agent-event-driven-architecture.md#health-checks-during-a-quiet-run)
once the sample is five seconds old. Only a fresh authenticated status response
can advance `sampledAt`. The request cannot renew `lifecycle.verifiedAt` or
the model proof. The 135-second limit still applies to lifecycle evidence.
Proof expires on a dependency loss or replacement. Recovery needs a fresh
passive check. A camera transition alone preserves the proof.

In the [hosted Live profile](../agent-conversation-architecture.md#one-hosted-session-across-camera-changes),
`runtime.video.framesReceived` counts agent ingress and stays zero. The
device sends directly to GPT-Live. Receiver feedback establishes packet
progress. Independently corroborate the model's description to verify scene
understanding. Keep tokens, bindings, media, transcripts, telemetry values
and provider payloads out of the shadow. See the [schema](../../devices/virtual-quad/aws/agent-shadow.schema.json).

### Control ownership

Observation is the default for TBot and virtual quad. Explicit control
acquires a free device lease with `takeover=false` and permits full MAVLink,
including pre-arm traffic, in native operation and over cloud attachment.
The session retains control across arm, disarm and re-arm. Client inactivity,
disconnect, WebRTC or lease loss, lifecycle shutdown, and process shutdown
release control. Another grant requires a fresh request. See the
[agent design](../components/agent.md), [virtual quadcopter lifecycle](../virtual-quadcopter-architecture.md#session-lifecycle-and-readiness)
and [board protocol](board-mavlink.md).

A virtual-quad MCP turn and a manual attachment contend for a free lease.
Each has independent send and release authority. TBot exposes passive status
to the model only. An explicit Office takeover supersedes any controller.
A control sample is informational and cannot authorize a command.
