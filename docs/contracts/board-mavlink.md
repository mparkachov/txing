# Board MAVLink capability contract

The board MAVLink control protocol is shared by every board device type that
declares the `mavlink` capability. It is intentionally separate from the
device-owned MAVLink service and flight-controller configuration.

## Shared local and WebRTC interfaces

The board daemon owns peer identity, active-control authority, lease epochs,
takeovers, REDCON, and cloud state. A local MAVLink service owns only the
flight-controller transport. The KVS worker uses the daemon bridge for
control-channel configuration and peer lifecycle; opening a peer does not grant
control.

The authoritative local API definitions are:

- [`mavlink.proto`](../../devices/common/board/proto/txing/board/mavlink/v1/mavlink.proto)
  for `txing.board.mavlink.v1.BoardMavlink`.
- [`mavlink_bridge.proto`](../../devices/common/board/proto/txing/board/mavlink_bridge/v1/mavlink_bridge.proto)
  for `txing.board.mavlink_bridge.v1.BoardMavlinkBridge`.

MAVLink uses an independent ordered, reliable KVS/WebRTC data-only connection
with label `txing.mavlink.v1`. Each binary message is exactly one complete
MAVLink 2 frame, signed or unsigned. The board preserves those binary frames
byte-for-byte: it does not select a dialect, validate a dialect-specific CRC,
rewrite source or target IDs, or filter MAVLink message types. The flight
controller is the protocol authority and validates the tunneled frames.

The `<thing>-mavlink` signaling channel carries data only. The separate
`<thing>-board-video` channel carries video. Telemetry fans out to observer
peers through bounded queues so a slow peer does not stall the
flight-controller reader or another observer.

The worker serializes complete SDK data-channel sends for each MAVLink peer.
Binary telemetry and text control replies originate on different threads; the
pinned SDK shares mutable SCTP send metadata between calls. Closing a peer
blocks later channel binding, waits for in-flight sends, then joins the local
telemetry reader before freeing the SDK peer. Late callbacks cannot write to a
closed or replaced channel. This preserves the message type and bytes without
changing the control envelopes or lease rules.

An observer peer is receive-only. After it acquires the active-control lease,
the peer has a full bidirectional MAVLink tunnel; the lease is the only board
write gate. The small JSON control envelopes are solely the authority and
lease protocol, not a replacement for MAVLink. They remain defined in
[`mavlink-webrtc.schema.json`](../../devices/common/board/protocol/mavlink-webrtc.schema.json).

Control RPCs and uplink frame exchange are independent local gRPC calls. A
queued frame may reach authorization after release, lease expiry, or takeover.
The daemon drops frames carrying an inactive or stale epoch without closing
the observer stream or deleting the peer. The same connected peer can acquire
control again explicitly; stale frames remain blocked after that acquisition.

The native worker initializes the WebRTC SDK once for its process lifetime.
Video and MAVLink keep independent signaling sessions, but share the SDK's
SRTP, SCTP, and thread-pool runtime. Replacing or stopping one session must not
deinitialize the runtime used by the other. Startup failures stop and join the
control thread before the worker exits.

### SCTP recovery

The board worker, virtual quad and agent use the same pinned KVS SDK.
Each process drives the SDK's threadless usrsctp timers once per elapsed
interval using a monotonic clock. The timer belongs to the SDK lifetime.
Closing a peer drains timer callbacks for that socket while other peers keep
their transport state. SDK shutdown joins the timer thread before finishing
usrsctp.

SCTP can retransmit a missing packet on the same connection even when no
later messages arrive. This does not renew a control lease, extend Office
freshness deadlines or replay commands on a replacement connection. Check
the current lease and epoch when processing delayed traffic. Video delivery
and ICE connectivity alone cannot establish that MAVLink messages are fresh.

The native `txing-sctp-recovery` test passes packets between real SDK
sessions in memory. It interrupts telemetry, retires a peer with outstanding
data and drops a final reply with no subsequent traffic. The virtual quad
package build runs the same test on Linux ARM64.

### Camera failure

On a camera or video failure, the worker stops the video session to drain its
viewer-count READY callbacks, then publishes video ERROR before releasing the
camera. Camera cleanup can wait on removed hardware and must not delay video
unavailability or peer closure. The independent MAVLink loop remains available
until the worker is stopped; restoring video requires a supervised restart
with a functioning camera. Failure-stage markers distinguish video closure,
camera release entry and camera release completion without exposing media or
credentials.

## Hosted agent authority

The agent receives MAVLink over an independent WebRTC peer. It copies
telemetry locally for passive `get_status` and checks the result against its
own current heartbeat. Neither verification nor an Office status question
requires an active lease. TBot never connects the model to an uplink.

On the simulator, active tool traffic additionally requires a verified
assignment, live simulator evidence, current authenticated conversation
and turn, the correct target and an exclusive device lease. The agent asks
with `takeover=false`. Manual clients and tools cannot use each other's
grants. A successful armed turn can retain the lease for up to 60 seconds
awaiting the next question. The bridge denies new commands during that gap.
Disconnect, cancellation, timeout, a changed epoch or stale evidence retires
the old work. The previous owner cannot reclaim control by replaying a message.
[Agent architecture](../agent-conversation-architecture.md#tools-and-control)

## Office operation and safety semantics

Office presents two operator modes for every MAVLink-capable board:

- **View only** is the default. A connected peer can observe telemetry but
  cannot transmit control frames.
- **Control** starts only after the operator acquires the active-control lease.
  The [explicit Office action](../components/office.md#operator-takeover)
  requests `takeover=true` regardless of cached
  owner information, so a human can displace another controller without first
  refreshing the page.
  After the lease grant, Office selects Manual mode and sends an ordinary Arm
  command as part of its Control action. It then sends `MANUAL_CONTROL` at 10 Hz,
  including neutral frames while the controller input is centered. ArduRover uses `y`
  for steering and `z` for throttle. The client marks unused axes invalid.
  Arm state and Manual/Hold selection are flight-controller details,
  not separate Office control modes. [Office controller mapping](../components/office.md#mavlink-controller)

Office starts its observer peer only when the Sparkplug projection reports
`capability.mavlink=true`. A negotiation that does not open the data channel
within 20 seconds closes its peer and signaling resources and uses the existing
reconnect backoff (1 second, doubling up to 10 seconds). Capability loss or route
changes cancel pending negotiations and close established peers. A reconnect
returns to View only; acquiring or taking over control remains an explicit
operator action.

An established Office peer with no received messages for fifteen seconds is
closed and replaced through that existing recovery path. A control-request
timeout also closes the session instead of letting later button clicks reuse
the same unresponsive channel. Late messages from the retired session cannot
restore authority or update its flight state. Failed acquisition is never
automatically replayed; the next takeover requires another explicit action on
the recovered connection. Ordinary Manual/Arm preparation and release after
preparation failure retain their existing semantics.

This Office behavior is a client policy only. It limits what Office sends but
does not constrain other active MAVLink clients using the same data channel.
Such a client may use the full MAVLink 2 protocol and any dialect supported by
the attached flight controller.

The five-second active-control lease remains the authority boundary. Releasing
control, closing the active peer, or lease expiry immediately requests neutral,
Hold, and ordinary disarm. A 500 ms gap in accepted `MANUAL_CONTROL` frames is
only a drive-input watchdog: it requests neutral without releasing the lease,
changing mode, or disarming. This makes an idle control session equivalent to
released keys while preserving the established observer/control model.

On graceful daemon shutdown, the daemon closes the local frame stream and
requests neutral, Hold, and ordinary disarm through a separate bounded call to
the MAVLink service. The shutdown request has a deadline independent of the
daemon's canceled runtime context.

`txing.mavlink.v1`, the one-frame-per-binary-message representation, JSON
operation names, error codes, and the descriptor's legacy
`cyberbrick-mavlink-control-json-v1` text-message value are wire values. They
must not change when another board device adopts the capability.

## Device-owned profile

Each device type owns its own MAVLink descriptor/status schemas, `mavlink`
named-shadow schema and default, fixtures, and manifest entry. A MAVLink device
must declare `resources.mavlink.channelName = "{device_id}-mavlink"` and must
not declare `mcp`; catalog validation rejects declaring both.

MAVLink arm state is independent flight-safety state. It remains visible in the
device's MAVLink status, but it neither gates REDCON nor changes board-video
availability. A healthy local transport, fresh flight-controller heartbeat,
and ready MAVLink KVS master establish MAVLink availability. REDCON 1 requires
ready MAVLink and video, and REDCON 2 can retain control while video is
unavailable. Lifecycle requests change device availability. Arming follows the
client's explicit control action and the flight controller's safety checks.

The pinned MAVLink 2 `common` C/C++ and TypeScript generated bindings, their
license, golden vector, and regeneration verifier are shared at
[`devices/common/board/mavlink`](../../devices/common/board/mavlink/). Run:

```sh
just common::board::mavlink::test-bindings
just common::board::mavlink::regeneration-check
```

The bindings support the Office manual-driving client; they are not a tunnel
allowlist. A device's runtime service naming, flight-controller transport, and
hardware ownership remain in that device's implementation and release work.
