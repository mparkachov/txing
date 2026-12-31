# Virtual quadcopter architecture

`virtual-quad` is a cloud rig device type. An Office operator selects an
enlisted device, starts a disposable simulator, acquires control, flies using
onboard video, lands, and stops. The shared agent joins a ready simulator as
an observer and can acquire a manual control lease on request. Each session
starts with the same world and a fresh
disarmed aircraft. The operating and release procedures live in the
[device guide](../devices/virtual-quad/README.md).

## AWS footprint at REDCON 4

A stopped virtual quad has no dedicated running simulator or observer compute,
provisioned simulator concurrency, or simulator repair schedule. The Thing,
named shadows, signaling channels, release artifacts and logs remain. The
shared cloud rig census and agent controller retain their existing roles. KVS
can charge for signaling channels used earlier in the billing month.

## Component ownership

| Component | Responsibility |
| --- | --- |
| Cloud rig | Announces the enlisted device and authorizes Start when awake. |
| Device Lambda | Validates commands and conditionally updates the `simulation` shadow. The accepted Start invocation owns the simulator children and their health reports. |
| `simulation` shadow | Holds the session identity, owner, deadlines, readiness and correlated command result. Its version fences competing changes. |
| Witness | Projects committed Sparkplug DDATA into the `sparkplug` shadow. |
| Simulator | ArduCopter SITL and the media worker provide the camera, MAVLink and exclusive flight lease. |
| Office and agent | Consume the matching readiness projection and connect to the existing KVS channels. The agent retains its independent lifecycle. |

```mermaid
flowchart LR
    O[Office] -->|Start or Stop DCMD| C[Device Lambda]
    C <-->|Conditional updates and notifications| S[(Simulation shadow)]
    S -->|Shadow event| P[Projection invocation]
    P -->|DDATA| W[Witness]
    W -->|Sparkplug shadow| O
    S --> A[Agent controller]
    C --> R[SITL and media children]
    R <--> K[KVS video and MAVLink]
    O <--> K
    A <--> K
```

## Hosting and runtime

The Frankfurt ARM64 `provided.al2023` function uses the shared Lambda release
ZIP, which contains the bootstrap, supervisor, native simulator and media
dependencies. A Start invocation creates fresh scratch space, launches a wiped
and disarmed SITL, and owns both children. Lambda is configured for 900 seconds
and 3008 MiB. There is no simulator MicroVM, DynamoDB ledger, worker URL, grant
loop or recurring simulator repair invocation. The shared agent's hosting is
unchanged. [Lambda release boundary](aws-lambda-boundary.md)

ArduCopter owns dynamics, navigation, sensors and ground contact. The media
worker renders the truth pose into 640 × 360 video at 15 fps and shares the
native KVS sender for video and MAVLink. The simulator's per-device signaling
channels survive sessions. [Native camera](../devices/virtual-quad/runtime/camera.cpp)
· [Board video transport](components/board-video.md)

## Session lifecycle and readiness

Start and Stop use Sparkplug `DCMD.redcon` with the existing command UUID.
Start includes the observed terminal revision; Stop names the active session.
An awake rig and current assignment are required for Start. The Start
invocation accepts one command using a version-conditional `simulation` shadow
write before launching anything. A competing invocation cannot acquire that
session, and an earlier command or invocation cannot finish its replacement.

The supervisor reports local health every five seconds. A fresh heartbeat
makes simulation available; MAVLink signaling permits REDCON 2. Healthy
navigation, video and MAVLink make the session operational at REDCON 1 and
allow Office and the agent to connect. Health expires after 15 seconds; with
healthy SITL, media recovery has a 30-second bound. Committed simulation changes
trigger a separate projection invocation, which publishes DDATA for Witness.
The availability watermark and expiry fence older reports in both consumers.

The simulator distinguishes ICE configuration refresh from loss of the
signaling WebSocket. A master that was already serving its source can remain
available for up to ten seconds during an ICE refresh while the SDK reports
an open socket. This covers a slow viewer join within the existing ten-second
reconnect budget. Intermediate callbacks and retries cannot extend the window.
Startup and recovery require a connected master and fresh source evidence.
Disconnect, failed refresh, lost transport or expiry withdraws the affected
service. Source heartbeat, camera, navigation, health file, session and flight
lease checks run independently throughout. The 30-second recovery window
keeps the simulator process alive while the reported readiness can fall.

Viewer receipt is independent of device readiness. No viewer needs to be
present for the device to become ready. A single stalled viewer can lose
control and reconnect without invalidating the other peers. Loss of the
device video service with available MAVLink gives REDCON 2. Device MAVLink
loss gives REDCON 3 and withdraws agent eligibility.

Startup is bounded to 90 seconds, flight to 12 minutes and cleanup to 30
seconds inside the 900-second Lambda timeout. Stop changes the matching
session to `stopping`; the owner receives an IoT MQTT shadow notification,
closes the flight write gate, requests LAND if needed, reaps its children and
records REDCON 4. The owner reads the rig and simulation shadows after each
subscription, including reconnection, to catch changes missed while offline.
It pauses health renewal during a disconnect and allows up to ten seconds to
reconnect, bounded by the last readiness expiry. If recovery fails, the
workload shuts down. A rig sleep or changed assignment also stops the session.
Each rig shadow notification triggers a fresh assignment check. Missing
REDCON, node death or loss of the matching live rig still stops the workload.
[Witness commits a cloud rig refresh in one shadow update](sparkplug-lifecycle.md#cloud-rig-shadow-updates)
so the owner can require REDCON 1 throughout a routine census.

An asynchronous Lambda failure destination emits an EventBridge event whose
request ID can finalize only the invocation that owned the session. If that
event is lost, readiness expires and Office can issue a fresh Start after the
recorded invocation hard deadline. [Session implementation](../devices/virtual-quad/lambda/internal/session/)
· [Sparkplug lifecycle](sparkplug-lifecycle.md)

## Office and flight authority

The device adapter submits the correlated command through Office's shared
Sparkplug publishing and records lifecycle messages in the Session Log.
Failures also appear in the notification tray. The adapter supplies the current
phase's deadline to the shared Office navigation countdown and uses the shared
video panel and a separate MAVLink viewer. The rig catalog and
device header report service availability from the Sparkplug shadow. The
video overlay reports the browser's MAVLink heartbeat. Both routes apply the
session freshness check to REDCON. The agent indicator reads the actual agent
shadow and requires a matching live observer for the current ready session.

The MAVLink path uses the ordered, reliable `txing.mavlink.v1` data channel,
one complete MAVLink 2 frame per binary message and the common JSON lease
operations. The native sender uses the [shared SCTP timer](contracts/board-mavlink.md#sctp-recovery)
to recover missing packets within each peer connection. The simulator owns lease arbitration and the loopback write
gate inside the media worker. Viewers start read-only.
The browser enables flight commands with fresh telemetry and decoded video.
An explicit [Office takeover](components/office.md#operator-takeover) sends
`control.activate` with `takeover=true` regardless of cached ownership.
The simulator switches peer and increments the epoch under the same lock
used to forward frames. Pending writes, renewals, releases and disconnection
from the displaced peer cannot affect the new lease. The agent requests
`takeover=false` and cannot displace an owner.

Handoff bypasses the normal release path. It preserves the last uplink time
for delayed arm detection if the new owner disconnects. In airborne Guided
flight it sends a zero velocity and yaw rate target. It leaves the flight
mode unchanged. A handoff cannot retract commands already delivered to SITL.
The simulator bridge verifies readiness, peer identity, and lease epoch
before forwarding complete MAVLink 2 frames byte for byte to loopback SITL.
ArduCopter validates the frames and their commands. Office takes off through
Guided mode and normal ArduCopter arm checks, sends bounded velocity setpoints,
and requests hover when the controls center. The simulator requests EKF status
at 5 Hz to keep navigation health current during ArduCopter parameter transfers.
Release, peer loss, lease expiry,
media loss or Stop revoke writes and request LAND when the aircraft may be
airborne. Before granting another lease, the bridge waits for landed and
disarmed telemetry if it needs to confirm the effects of recent uplink.
[Flight authority implementation](../devices/virtual-quad/runtime/flight.cpp)
· [Shared MAVLink wire contract](contracts/board-mavlink.md)
· [Office operation](../devices/virtual-quad/README.md#flight-in-office)

## Agent observation

Fresh MAVLink readiness at REDCON 2 starts the virtual quad agent. The simulation
session ID identifies the activation. Chat and MAVLink observation can start at
REDCON 2. An ordinary observer opens video at REDCON 1 on the same run.
Its two device peers use KVS TURN. The hosted Live profile keeps its
video path entirely on the simulator. The agent budget and simulator shutdown deadline cap early hosting,
and the startup and flight deadlines bound runtime authority.
At REDCON 1, an explicit `--control` request can acquire a free lease using
the same operator path as TBot. The current lease holder keeps control until
operator takeover, release or revocation. A return to REDCON 2 revokes flight
authority and retains observation. Loss of assignment readiness, expiry, Stop
or replacement closes the peers and the controller retires the run.
Agent health is diagnostic and independent of simulator readiness.
[Agent shadow contract](contracts/agent-shadow.md)
· [Agent profiles](components/agent.md#profiles-and-lifecycle)

The hosted agent uses a separate data-only signaling
channel bound to the same simulator activation. The media worker feeds GPT-Live
from the existing encoder. The agent brokers SDP, observes Live over sideband,
and receives MAVLink for independent telemetry verification. Losing the signaling lease
retires the Live sender independently of the simulator's normal video service.
For [hosted Live](agent-conversation-architecture.md#one-hosted-session-across-camera-changes),
the sender can offer Opus, H.264 and the events channel before the first
camera frame. It keeps sending silence every 20 ms while H.264 is paused.
The agent includes `videoEnabled` and a monotonically increasing `videoEpoch`
in the activation-bound signaling messages. The sender echoes the epoch and
sets `videoStart` to zero until a new keyframe and fresh receiver progress
establish this view. The nonzero value identifies the first keyframe of the
current interval in the cumulative keyframe count. Delayed status from an
older epoch cannot enable a view.

At REDCON 2 or on source loss the sender clears the pending video queue
and receiver baseline. On recovery it waits for a new keyframe from the same
encoder, preserving the original media clock.

Continuous attempts use the same short signaling lease and remain
eligible for the active simulator session. Their sender uses authenticated
ICE consent checks on the selected pair, and stops sending if consent expires.
The simulator samples the video transceiver's RTCP receiver reports once per
second. A shared sender SDK patch exposes the extended highest received RTP
sequence number already parsed by the SDK. Progress means the remote endpoint
reported newer video packets. It cannot establish decoding or model processing.
Absent supported reports leave reception unverified. Once a report supplies a
baseline during active transmission, 15 seconds without forward progress retires only that direct peer
through the camera-loss path. This limit tolerates sparse reports while
bounding the use of stale receipt evidence. A replacement starts with no
inherited evidence. Sending frames and renewing signaling do not refresh it.
The device catalog provisions `<thing-id>-live-signaling` at enlistment.
The launcher binds the sender to the actual simulator session. The agent
reads the [delegation model](agent-conversation-architecture.md#chat-ready-on-first-appearance)
once per run. Its shadow separates direct receipt from agent video ingress.

At REDCON 1 a verified operator turn can invoke the
[simulator catalog](components/agent.md#office-chat) over the existing MAVLink
peer. Only the simulator grants control, arbitrates takeover and initiates
landing on authority loss. At REDCON 2 the agent uses passive status only.

## Release and verification

Build and publish the shared Lambda release, then apply the device stack in a
single REDCON 4 maintenance window. The [device guide](../devices/virtual-quad/README.md#build-and-publish-the-session-lambda)
owns packaging, qualification, cutover, rollback and live acceptance. The
permanent Thing and signaling channels remain in place.
