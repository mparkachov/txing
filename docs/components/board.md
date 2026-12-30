# Board

The board is the device-side Raspberry Pi. It is power-switched by the MCU, runs
the root-owned Go daemon plus native workers under OpenRC, and publishes
board-owned runtime state. Unit exposes board MCP for motion control; TBot and
Cyberbrick use the MAVLink contract documented below.

One implementation serves every board device type. Device-specific daemons and
workers are built from `devices/common/board/`; the KVS master is one
device-neutral `txing-board-kvs-master` artifact. Its installed service supplies
the worker identity, capability profile, and bridge sockets at runtime. This
runbook therefore covers every device type.

Every command block in this document is written to be pasted verbatim, with no
placeholders to substitute by hand. The one value that varies is the device
type, carried in `TXING_DEVICE`. Set it once in the shell you are pasting into:

```sh
export TXING_DEVICE=tbot            # or: unit, cyberbrick
```

[Confirm OS Baseline](#2-confirm-os-baseline) writes it into the board's
`/root/.profile`, so board shells keep it across the reboots the install
performs. On the operator machine, set it in the shell you work from.
[Generate And Copy Daemon Config](#4-generate-and-copy-daemon-config) adds
`THING_ID` and `BOARD_HOST` for the two commands that need them.

`<device>` still appears in the reference listings above the install steps, where
the blocks describe the *shape* of a path or an artifact name rather than
something to run. Nothing in a `sh` block uses it.

Boards run Alpine Linux with OpenRC. The operating-system baseline below covers
the current and frozen board paths.

## Operating-system baseline

Boards run Alpine Linux with OpenRC. Build and release board binaries on
Alpine. Keep the existing Debian smoke check scoped to executing static
artifacts. Debian and systemd build paths, packages, and compatibility work
are frozen. To receive current releases, reimage a Debian board to Alpine.

The KVS master is musl-dynamic against stock Alpine libcamera, so camera updates
are Alpine-only. A Debian board stays pinned to its last Debian-built KVS master
and cannot receive a current board release or local gRPC contract update. The
static daemon and hardware worker do not change that rule. An Alpine branch
upgrade pairs the new board apk repositories with a KVS release built for
that branch.

The Debian/systemd material in [Board (Debian, frozen)](./board-debian-frozen.md)
is retained solely for existing boards. It is not a supported path for the
current protocol. This decision applies only to the board; the rig and macOS
development paths have independent OS baselines.

## Hosted agent video

TBot provisioning writes `TXING_LIVE_SIGNALING_CHANNEL` to the daemon
environment and scopes KVS master access to the matching registered channel.
For an existing MAVLink TBot, re-enlist the Thing and [refresh its daemon
role](#refresh-the-daemon-role) from the operator machine. During the board
maintenance window, set `TXING_LIVE_SIGNALING_CHANNEL=<thing-id>-live-signaling`
once in the root-owned `daemon.env`, replacing `<thing-id>` with the registered
Thing name. Preserve the existing certificate, calibration and
`TXING_DAEMON_CAPABILITIES=board,mavlink,video`. Install the matching Alpine
KVS master with its JSON-C dependency as part of the TBot upgrade.
The worker uses a separate signaling peer at REDCON 2 and the existing
encoder at REDCON 1. Devices without `agent` keep their ordinary viewers.
[Board media contract](../contracts/board-video-bridge.md#direct-live-viewer)
· [Agent rollout](agent.md#agent-capability-rollout)

## Device Types

Every value that differs between device types is listed here. Nothing else in
this document is device-specific.

| Value | `unit` | `tbot` | `cyberbrick` |
| --- | --- | --- | --- |
| Daemon binary | `txing-unit-daemon` | `txing-tbot-daemon` | `txing-cyberbrick-daemon` |
| KVS master binary | `txing-board-kvs-master` | `txing-board-kvs-master` | `txing-board-kvs-master` |
| Hardware worker binary | `txing-unit-hardware-worker` | none | none |
| MAVLink binary | not applicable | `txing-tbot-mavlink` | `txing-cyberbrick-mavlink` |
| ArduPilot binary/defaults | not applicable | `txing-tbot-ardupilot`, production defaults, and an opt-in diagnostic logging overlay | `txing-cyberbrick-ardupilot` and `txing-cyberbrick-ardupilot.defaults.parm` |
| Daemon config directory | `/root/.config/txing/unit-daemon` | `/root/.config/txing/tbot-daemon` | `/root/.config/txing/cyberbrick-daemon` |
| Hardware worker socket | `/run/txing-unit-hardware-worker/unit-hardware.sock` | not applicable | not applicable |
| MCP adapter id | `dev.txing.unit.Daemon` | not applicable | not applicable |
| MAVLink socket | not applicable | `/run/txing-tbot-mavlink/tbot-mavlink.sock` | `/run/txing-cyberbrick-mavlink/cyberbrick-mavlink.sock` |
| Device release version file | `release/versions/unit` | `release/versions/tbot` | `release/versions/cyberbrick` |
| Device release tag prefix | `unit-v` | `tbot-v` | `cyberbrick-v` |
| Device manifest | `devices/unit/manifest.toml` | `devices/tbot/manifest.toml` | `devices/cyberbrick/manifest.toml` |
| Shadow schemas and defaults | `devices/unit/aws/` | `devices/tbot/aws/` | `devices/cyberbrick/aws/` |

The daemon derives its values from the device type injected at build time. The
shared KVS master instead reads `TXING_KVS_WORKER_NAME`,
`TXING_BOARD_VIDEO_BRIDGE_SOCKET_PATH`, `TXING_MAVLINK_BRIDGE_SOCKET_PATH`, and
the daemon capability profile at service start. All device types install the
same KVS bytes from `release/versions/kvs-master` / `kvs-master-v*`.

Operator commands are device-owned, matching the MCU commands:

```sh
just ${TXING_DEVICE}::board::alpine-build
just ${TXING_DEVICE}::board::alpine-smoke
just unit::board::hardware-test-native
just tbot::board::mavlink-build-alpine
just cyberbrick::board::mavlink-build-alpine
```

Board operations that do not depend on the device type stay common-owned, the
same way `just mcu::check` is the shared MCU preflight:

```sh
just common::board::proto-gen           # regenerate the daemon's gRPC bindings
just common::board::kvs-test-native     # test the shared KVS master
```

## Local Protocol Contracts

The daemon, KVS master, MAVLink service, and Unit hardware worker talk to each
other over local Unix sockets using device-independent gRPC packages, defined once in
`devices/common/board/proto/txing/board/`:

- `txing.board.board_video.v1.BoardVideoBridge` — the daemon serves it; the KVS
  master calls it for worker config, credentials, video state, and MCP
  forwarding. Contract: [Board video bridge](../contracts/board-video-bridge.md).
- `txing.board.hardware.v1.BoardHardware` — the Unit hardware worker serves it; the
  daemon calls it for actuator readiness, `cmd_vel`, and stop requests.
  Contract: [Hardware worker](../contracts/unit-hardware-worker.md).
- `txing.board.mavlink.v1.MAVLink` — the TBot and Cyberbrick MAVLink services
  serve it; the daemon reads flight-controller status and requests bounded safe
  states. Contract: [Board MAVLink capability](../contracts/board-mavlink.md).
- `txing.board.mavlink_bridge.v1.MAVLinkBridge` — the daemon serves it; the KVS
  master calls it for the independent MAVLink WebRTC data peer. Contract:
  [Board MAVLink capability](../contracts/board-mavlink.md).

None of these packages carries a device name. Unit upgrades its three common
binaries as a set. TBot and Cyberbrick upgrade daemon, KVS, MAVLink, and
ArduPilot/defaults as a set; see [Maintenance](#maintenance) for why a partial
upgrade is the worst failure this board has.

## Runtime Responsibilities

The following hardware/MCP responsibilities apply to Unit:

- publish the `board` named shadow
- publish the `video` named shadow mirror
- publish retained video descriptor/status topics under
  `txings/<device_id>/video/*`
- publish retained MCP descriptor/status topics under
  `txings/<device_id>/mcp/*`
- publish retained v2 capability state for `board`, `mcp`, and `video`
- serve the local BoardVideoBridge gRPC socket for native KVS worker config,
  temporary credentials, video state, and MCP forwarding
- connect to the local UnitHardware gRPC socket for actuator readiness,
  `cmd_vel` application, and local motor stop requests
- subscribe to Sparkplug `DCMD.redcon` and halt locally on `redcon=4`
- enforce MCP active-control ownership for actuator tools
- send hardware stop requests on active-control expiry, session close,
  transport switch, REDCON `4`, and daemon shutdown
- neutralize motors inside the hardware worker on command expiry, explicit stop,
  shutdown, and hardware errors

TBot and Cyberbrick use MAVLink rather than MCP. ArduPilot exclusively owns
their motor outputs; the supervised local MAVLink service owns their loopback
flight-controller connection; the daemon remains the sole authority for
WebRTC sessions, epochs, leases, REDCON, safe-state requests, and retained
publication. The shared KVS master runs a separate data-only MAVLink peer
before and independently of camera/video setup. Neither device provides an
MCP or hardware-worker fallback.

## REDCON Contract

The ladder is declared per device type in `devices/<device>/manifest.toml`.
For Unit:

- `REDCON 4`: the device transport is confirmed commandable and the device is in the sleep state.
- `REDCON 3`: the device transport is confirmed commandable and MCU-controlled wakeup power/D1 is enabled.
- `REDCON 2`: board and MCP are available; video is unavailable or not ready.
- `REDCON 1`: board, MCP, and video are available.

For TBot and Cyberbrick, MAVLink replaces MCP. REDCON2 requires board and MAVLink;
REDCON1 additionally requires ready video. MAVLink arm state remains independent
flight-safety state and never changes video availability or REDCON.

The board publishes retained v2 capability state for `board`, the
device-specific control capability, and `video`. `txing-sparkplug-manager`
consumes that retained state directly for REDCON projection. When the device
transport confirms REDCON `4` / `power=false`, Sparkplug projection clears board-owned capabilities
and does not reuse stale retained board state on the next wake; fresh board
daemon state must arrive before the device's control capability can become
available again.

## Retained AWS IoT Topics

Board MQTT clients follow the [AWS IoT MQTT policy](../aws.md#iot-mqtt). Dynamic
freshness signals are retained with a MQTT 5 Message Expiry Interval equal to
`TXING_CAPABILITY_TTL_SECONDS`, which defaults to `150` seconds:

- `txings/<device_id>/capability/v2/state`
- `txings/<device_id>/video/status`

The device-specific control status is retained separately: Unit uses
`txings/<device_id>/mcp/status`; TBot and Cyberbrick use
`txings/<device_id>/mavlink/status`.

The daemon refreshes these dynamic status and capability topics at
`TXING_HEARTBEAT_SECONDS`, which defaults to `60` seconds. Named shadows are
durable read models and are updated only at startup, shutdown, or a semantic
state transition; an unchanged periodic heartbeat does not rewrite them.

Descriptor topics are retained discovery/config records and must not expire:

- `txings/<device_id>/video/descriptor`

The corresponding Unit MCP and TBot/Cyberbrick MAVLink descriptor topics use the
same retention rule.

Existing retained AWS IoT messages that were published before expiry was added
are replaced only when the daemon republishes the same topic. Orphaned old
retained topics, or topics for devices that no longer publish, require manual
AWS IoT retained-message cleanup if they matter operationally.

## Runtime Interfaces

### Board Shadow

The board-owned named shadow is a reported-only read model:

```json
{
  "state": {
    "reported": {
      "power": true,
      "wifi": {
        "online": true,
        "ipv4": "192.168.1.25",
        "ipv6": "2001:db8::25"
      }
    }
  }
}
```

Notes:

- `reported.power=false` is best-effort clean shutdown state only.
- stale `power=true` or `wifi.online=true` is not authoritative after a hard
  power cut.

### Video

Current video is headless AWS Kinesis Video Streams WebRTC:

- signaling channel: `<device_id>-board-video`
- browser route: `/<town>/<rig>/<device>/video`
- retained topics:
  - `txings/<device_id>/video/descriptor`: retained, no expiry
  - `txings/<device_id>/video/status`: retained dynamic state, expires after
    `TXING_CAPABILITY_TTL_SECONDS`
- named shadow mirror: `video`
- worker binary: `txing-board-kvs-master`

The native worker owns camera capture, H.264 encode, AWS KVS master behavior,
WebRTC peer connections, and data-channel transport. The Go daemon owns
worker configuration, KVS temporary credentials, readiness interpretation,
retained state publication, MCP/MAVLink business logic, and actuator policy.

The daemon and native worker communicate through the local
BoardVideoBridge gRPC contract:
[docs/contracts/board-video-bridge.md](../contracts/board-video-bridge.md).
The proto source is
`txing.board.board_video.v1`.

By default the daemon asks the native worker to use KVS dual-stack endpoints
and IPv6-preferred TURN behavior. `TXING_KVS_DISABLE_IPV4_TURN=true` is a
validation override, not the normal runtime setting.

The worker reports coarse state through `ReportVideoState`. `READY` means the
worker is ready enough for the daemon to advertise video availability; it is
not a media-quality guarantee or a control-transport readiness signal.

The shared board video contract is documented in
[Board video](./board-video.md).

### Unit Motion Hardware

Motion commands use strict ROS `Twist`/`cmd_vel` semantics. The daemon owns MCP
active-control, epoch validation, REDCON handling, and all cloud publication.
The root-owned `txing-<device>-hardware-worker` owns motor hardware devices,
calibration, differential tank mixing, PWM/GPIO output, local hardware
readiness, and motor neutralization.

The daemon is a gRPC client and the worker is a gRPC server on the local Unix
domain socket:

```text
/run/txing-<device>-hardware-worker/<device>-hardware.sock
```

The worker API is `txing.board.hardware.v1.BoardHardware`:

- `GetStatus`
- `ApplyVelocity`
- `Stop`

Every `ApplyVelocity` carries a canonical `deadline_unix_ms`. v1 accepts only
`linear.x` and `angular.z`; non-zero unsupported `Twist` axes are rejected.
The worker may clamp command deadlines to its configured watchdog timeout. If
the worker is unavailable or reports not ready, the daemon rejects actuator MCP
tools as unavailable after active-control validation.

The hardware worker contract is documented in
[docs/contracts/unit-hardware-worker.md](../contracts/unit-hardware-worker.md).

### MCP

MCP protocol version is `2026-05-19`.

Current tool surface:

- `control.get_state`
- `control.activate`
- `control.renew_active`
- `control.release_active`
- `cmd_vel.publish`
- `cmd_vel.stop`
- `robot.get_state`

Dynamic transport rules:

- REDCON `1`: MCP is WebRTC data-channel only on the board video KVS media
  session, with label `txing.mcp.v1`.
- REDCON `2`: MCP is MQTT JSON-RPC only.
- MQTT MCP requests are rejected while the daemon advertises WebRTC-only MCP.
- If WebRTC MCP fails while WebRTC-only MCP is advertised, browser control stays
  unavailable until the daemon publishes an MQTT-only descriptor.
- Legacy descriptors without `transports` parse as MQTT-only.

Video-ready descriptor shape:

```json
{
  "serviceId": "mcp",
  "mcpProtocolVersion": "2026-05-19",
  "transports": [
    {
      "type": "webrtc-datachannel",
      "priority": 10,
      "sessionKind": "media",
      "signaling": "aws-kvs",
      "channelName": "<device_id>-board-video",
      "region": "<aws-region>",
      "label": "txing.mcp.v1"
    }
  ]
}
```

Video-unavailable descriptor shape:

```json
{
  "serviceId": "mcp",
  "mcpProtocolVersion": "2026-05-19",
  "transports": [
    {
      "type": "mqtt-jsonrpc",
      "priority": 100,
      "topicRoot": "txings/<device_id>/mcp"
    }
  ]
}
```

### Active Control

The daemon maintains one active control slot. Many MCP sessions may observe,
but only the active session may execute actuator tools.

`control.activate` arguments:

```json
{
  "actor": "txing-web",
  "takeover": true
}
```

Rules:

- no active owner: `control.activate` succeeds
- same session already active: returns current active state
- another session active and `takeover` is not `true`: returns active-control
  busy
- another session active and `takeover: true`: stops motors, increments
  `epoch`, replaces the active owner, and publishes status
- displaced sessions remain connected as observers
- `renew_active`, `release_active`, `cmd_vel.publish`, and `cmd_vel.stop` all
  enforce session and epoch

`robot.get_state` and retained MCP status include active-control owner metadata:

```json
{
  "activeControl": {
    "sessionId": "session-id",
    "actor": "txing-web",
    "transport": "webrtc-datachannel",
    "sinceMs": 1770000000000,
    "expiresAtMs": 1770000005000,
    "epoch": 42
  }
}
```

## Runtime Configuration

Deployed boards use root-owned config:

```text
/root/.config/txing/<device>-daemon/daemon.env
/root/.config/txing/<device>-daemon/AmazonRootCA1.pem
/root/.config/txing/<device>-daemon/SFSRootCAG2.pem
/root/.config/txing/<device>-daemon/certificate.arn
/root/.config/txing/<device>-daemon/certificate.pem.crt
/root/.config/txing/<device>-daemon/private.pem.key
/root/.config/txing/<device>-daemon/public.pem.key
/root/.config/txing/<device>-daemon/services/txing-*
```

`daemon.env` is an environment file rendered from
`devices/common/daemon.env.template`. It uses plain `KEY=value` lines so the
daemon and device-owned OpenRC services can consume the same root-owned file.
Unit's hardware worker consumes its motor settings; TBot ArduPilot consumes
only its three raw motor-envelope settings. The `services/` directory contains
the complete board OpenRC catalog; installation copies only the services for
the selected device type.
Certificate paths are omitted by default; the daemon derives colocated paths
from the loaded `daemon.env` directory. For manual shell export, use
`set -a; . /root/.config/txing/<device>-daemon/daemon.env; set +a`.

For daemon settings exposed as CLI flags, precedence is the explicit flag,
process environment, `daemon.env`, then the default. Preserve that order when
adding or changing settings.

Default runtime inputs include:

- `AWS_REGION`
- `TXING_DAEMON_CAPABILITIES`
- `TXING_BOARD_VIDEO_CHANNEL_NAME`
- `TXING_KVS_PREFER_IPV6`
- `TXING_KVS_DISABLE_IPV4_TURN`
- `TXING_HARDWARE_WORKER_TIMEOUT_MS`
- `TXING_MOTOR_*`
- CloudWatch log configuration

Local socket paths are deliberately not among them.
`TXING_BOARD_VIDEO_BRIDGE_SOCKET_PATH` and
`TXING_HARDWARE_WORKER_SOCKET_PATH` remain accepted as overrides, but the
generated `daemon.env` does not set them: each binary compiles
device-correct defaults and falls back to them when unset, so sockets follow
the installed binaries instead of the identity bundle. This keeps a bundle
generated for one device type from breaking another device's binaries, which
matters while boards run mixed combinations during the Debian-to-Alpine
transition.

Unit motor calibration supports per-track output trim through the shared
`daemon.env` file. Values are numeric percentages in `(0, 100]`; omit the `%`
sign. For example, if straight driving drifts left because the right track is
stronger, reduce the right side:

```text
TXING_MOTOR_LEFT_TRACK_POWER_PERCENT=100
TXING_MOTOR_RIGHT_TRACK_POWER_PERCENT=98
```

Unit track power trim is board-local physical calibration. User-facing
`motion.leftSpeed` and `motion.rightSpeed` report the untrimmed logical
command. The worker maps that logical command into the configured raw motor
range, applies per-track trim, and keeps every nonzero physical output within
`TXING_MOTOR_CMD_RAW_MIN_SPEED` and `TXING_MOTOR_CMD_RAW_MAX_SPEED`.

TBot instead treats `TXING_MOTOR_RAW_MAX_SPEED`,
`TXING_MOTOR_CMD_RAW_MIN_SPEED`, and `TXING_MOTOR_CMD_RAW_MAX_SPEED` as a
temporary per-track battery-current envelope in its final ArduPilot sysfs PWM
path. It does not use Unit track trim or other hardware-worker motor settings.

The default video channel is `<thing_id>-board-video`. The default bridge
socket path is `/run/txing-<device>-daemon/board-video-bridge.sock` and the
default hardware worker socket is
`/run/txing-<device>-hardware-worker/<device>-hardware.sock`, both compiled into the
board binaries. Existing boards with an older generated `daemon.env` must
remove leading `export ` prefixes for systemd `EnvironmentFile=`
compatibility and add `TXING_HARDWARE_WORKER_TIMEOUT_MS`; generated config
files are not overwritten by binary upgrades. Older files that still carry
`TXING_BOARD_VIDEO_BRIDGE_SOCKET_PATH` or `TXING_HARDWARE_WORKER_SOCKET_PATH`
should have those lines deleted so the compiled defaults apply. Existing boards must also add
`TXING_MOTOR_LEFT_TRACK_POWER_PERCENT=100` and
`TXING_MOTOR_RIGHT_TRACK_POWER_PERCENT=100` if their Unit `daemon.env` predates
track power trim. The daemon ignores `TXING_MOTOR_*`; Unit values are consumed
by `txing-unit-hardware-worker`, while TBot's three raw envelope values are
exported only to `txing-tbot-ardupilot`.
## OS And ABI Contract

- Alpine Linux aarch64 on a supported Raspberry Pi board, **sys install**
  (`setup-disk -m sys`), with device apk repositories on the stable branch of
  the Raspberry Pi image. Alpine supplies the kernel and camera packages.
- Default Alpine stack: apk, ifupdown-ng + wpa_supplicant + udhcpc
  networking, busybox ntpd time sync, OpenRC init. No systemd and no
  NetworkManager on the board.
- The Go daemon and MAVLink service build with `CGO_ENABLED=0`. The Unit
  hardware worker and device ArduPilot executables link statically on Alpine.
  Their aarch64 ELF files have no `PT_INTERP` and no shared-library dependency.
- The KVS master is the only musl-dynamic binary: it shows the
  `/lib/ld-musl-aarch64.so.1` interpreter, fully resolved `ldd` output, and
  links the `libcamera.so.*` and `libcamera-base.so.*` SONAMEs supplied by that
  branch. Verify the release on the actual board before enabling its services.
- A supported video board exposes the Raspberry Pi `rpi/vc4` libcamera
  pipeline for an attached supported CSI camera and the BCM2835 H.264 encoder
  at `/dev/video11`. Alpine aarch64 alone does not imply those capabilities.
  Linking the KVS master against libcamera is therefore necessary but not
  sufficient for video. Camera capture additionally requires the Raspberry Pi
  pipeline handler, IPA module, and sensor tuning files
  (`libcamera-raspberrypi`), a running udev daemon for libcamera's enumerator
  (`eudev`), camera configuration in `/boot/usercfg.txt`, and the
  `bcm2835-codec` and `bcm2835-isp` kernel modules. None of these are implied
  by the build container's package set or by `ldd` linkage checks, and every
  one of them fails as the same KVS master error,
  `configured camera index is not available`. See
  [Confirm OS Baseline](#2-confirm-os-baseline),
  [Enable Udev](#2a-enable-udev), and
  [Enable PWM Overlay And Camera](#5-enable-pwm-overlay-and-camera).
- The KVS master verifies the AWS signaling endpoint against a single trust
  anchor and cannot use Alpine's full `/etc/ssl/certs/ca-certificates.crt`
  bundle: the SDK's TLS layer follows the server-presented chain and a
  140-cert bundle fails (`X509_V_ERR = 20`) where the one Starfield Services
  Root CA G2 that AWS chains to succeeds. The daemon config bundle ships that
  anchor as `SFSRootCAG2.pem` alongside `AmazonRootCA1.pem`, and the KVS
  service points the binary at it through `TXING_KVS_SYSTEM_CA_CERT_PATH`. The
  daemon's own MQTT TLS is separate and uses `AmazonRootCA1.pem`.
- Local and CI builds resolve the current stable Alpine ARM64 image at the
  start of the build. The KVS release notes record the selected Alpine version,
  image digest, and libcamera package. Use a Raspberry Pi image from the same
  stable branch. See [Maintenance](#maintenance) for existing boards.

## Release Artifacts

Unit installs its daemon and hardware worker from its device release stream.
TBot and Cyberbrick install daemon, MAVLink, and ArduPilot/defaults from their
device release streams. All install the exact same KVS master from the
independent `kvs-master-v*` stream.

```text
# Unit
txing-unit-daemon-linux-aarch64.tar.gz
txing-unit-hardware-worker-linux-aarch64.tar.gz

# TBot
txing-tbot-daemon-linux-aarch64.tar.gz
txing-tbot-mavlink-linux-aarch64.tar.gz
txing-tbot-ardupilot-linux-aarch64.tar.gz

# Cyberbrick
txing-cyberbrick-daemon-linux-aarch64.tar.gz
txing-cyberbrick-mavlink-linux-aarch64.tar.gz
txing-cyberbrick-ardupilot-linux-aarch64.tar.gz

# Shared board KVS master
txing-board-kvs-master-linux-aarch64.tar.gz
```

Every daemon, KVS, MAVLink, and hardware-worker archive contains its one
root-level executable. The TBot and Cyberbrick ArduPilot archives each contain
their device-specific executable and tracked defaults file. For TBot, they are
`txing-tbot-ardupilot`, `txing-tbot-ardupilot.defaults.parm`, and the opt-in
`txing-tbot-ardupilot.diagnostic.parm` logging overlay; for
Cyberbrick, they are `txing-cyberbrick-ardupilot` and
`txing-cyberbrick-ardupilot.defaults.parm`. TBot and Cyberbrick OpenRC load
their defaults on every tmpfs-backed boot. Boards use root's persistent mise
config and install tree:

```text
/root/.config/mise/conf.d/txing-<device>-daemon.toml
/root/.local/share/mise/installs/txing-<device>-daemon/latest/txing-<device>-daemon
/root/.local/share/mise/installs/txing-board-kvs-master/latest/txing-board-kvs-master
/root/.local/share/mise/installs/txing-unit-hardware-worker/latest/txing-unit-hardware-worker
/root/.local/share/mise/installs/txing-tbot-mavlink/latest/txing-tbot-mavlink
/root/.local/share/mise/installs/txing-tbot-ardupilot/latest/txing-tbot-ardupilot
/root/.local/share/mise/installs/txing-tbot-ardupilot/latest/txing-tbot-ardupilot.defaults.parm
/root/.local/share/mise/installs/txing-tbot-ardupilot/latest/txing-tbot-ardupilot.diagnostic.parm
/root/.local/share/mise/installs/txing-cyberbrick-mavlink/latest/txing-cyberbrick-mavlink
/root/.local/share/mise/installs/txing-cyberbrick-ardupilot/latest/txing-cyberbrick-ardupilot
```

Root-owned `mise` configs use `version_prefix = "<device>-v"` for device
artifacts and `version_prefix = "kvs-master-v"` for the shared KVS artifact, so
each `latest` resolves within its owning release stream. This release model is forward-only;
replace old board configs manually if they do not include the component prefix. Service starts are offline by design:
restarting an OpenRC service does not install or upgrade tools, invoke mise,
or call GitHub. If a board needs new binaries, follow
[Maintenance](#maintenance).

TBot and Cyberbrick each build ArduRover from the shared disposable upstream
checkout at `devices/common/board/ardupilot/`, with initialized submodules and
one device's hardware definition and patch stack. Use a clean checkout per
device build. If patches drift or another device's changes remain applied,
discard the checkout manually and clone again. Keep patches, defaults, and
OpenRC services in the owning device tree.

The executable, defaults and matching source archive ship in the same device
release. Record the upstream commit and include the patched checkout,
submodules, upstream license, and build instructions in the source archive.
Install the binary and defaults on the board. TBot's current runtime steps are in
[TBot MAVLink runtime](#tbot-mavlink-runtime). Cyberbrick's current runtime
installation and operational steps are in
[Cyberbrick runtime](#cyberbrick-runtime).

`assert-board-musl.sh` checks linkage. The release smoke checks run the static
daemon and worker/service with `--version` on Debian and the selected Alpine. The
KVS master runs on Alpine, and ArduPilot gets an Alpine `--help` check. Verify
AWS signaling and camera enumeration separately on the board with its camera
attached. [Camera troubleshooting](#camera-does-not-enumerate)

## Fresh Board Install

Assumptions:

- A supported Raspberry Pi board (for example a Pi Zero 2 W or Pi 3) with an
  attached supported CSI camera when KVS video is required
- Current stable Alpine Linux aarch64 Raspberry Pi image with a matching
  published shared KVS release
- AWS resources and the target thing already exist
  (`just aws::deploy` once per stack, then
  `just aws::deploy-device <raspi-rig-id> <device> <name>`)
- daemon environment/certificate archive has been generated on the operator
  machine

### 1. Create The Card And Sys Install

Prepare the card so the board comes up on Wi-Fi with ssh reachable, and drive
the rest of the install remotely. Nothing here is generated: the files in
`devices/common/board/card/` are the files as they land on the card.

Before writing the card, check the newest `kvs-master-v*` release notes on the
operator workstation. Set `KVS_TAG` to the release tag you plan to install.

```sh
gh release view "${KVS_TAG:?set the kvs-master-v* release tag}" --json body --jq .body
```

The `Alpine version` in the notes must have the same major and minor numbers
as the current stable Raspberry Pi image. When Alpine advances to a new stable
branch, publish a new immutable `kvs-master` release with a version bump before
provisioning a board on that branch. The workflow automatically selects the
current stable build image. See [Release artifacts](../artifacts.md).

Write the Alpine Raspberry Pi **aarch64** disk image (`.img.gz`) with Raspberry
Pi Imager. If the image is absent from Imager's OS list, select *Use custom*
and open the verified download. [Alpine downloads](https://alpinelinux.org/downloads/)

Two things to get right in Imager:

- **Skip the OS customisation prompt.** Its hostname, Wi-Fi, and ssh settings are
  written in a Raspberry Pi OS format that Alpine ignores. Answer no; the files
  below do that job.
- **Use a card larger than the image.** `unattended.sh` creates the root
  partition in the free space that is left, so a card with nothing spare cannot
  convert to a sys install.

Re-insert the card. The FAT boot partition mounts on its own; everything below
goes in its root.

Then copy these onto the root of the FAT boot partition:

| File | Where from | Edit |
| --- | --- | --- |
| `headless.apkovl.tar.gz` | [macmpi/alpine-linux-headless-bootstrap](https://github.com/macmpi/alpine-linux-headless-bootstrap) | no, used unmodified |
| `wpa_supplicant.conf` | `devices/common/board/card/` | SSID, passphrase, `country=` |
| `authorized_keys` | `devices/common/board/card/` | your operator public key |
| `interfaces` | `devices/common/board/card/` | no, pins the board to `wlan0` |
| `unattended.sh` | `devices/common/board/card/` | `HOSTNAME`; `TIMEZONE` defaults to `Europe/Berlin` |
| `opt-out` | `devices/common/board/card/` | no, empty by design |

The apkovl is a standard Alpine overlay tarball and there is nothing to change
inside it. The rest of the configuration is supplied by the plain files beside
it, which it reads off the boot partition on first boot: it brings up
networking, starts sshd, and installs the operator key.

Three things that bite, all of which produce a board that looks dead in the same
way:

- `wpa_supplicant.conf` must have **LF line endings**. Saved with CRLF it is
  silently ignored and the board comes up with no Wi-Fi, which is
  indistinguishable from a wrong passphrase.
- Supply `authorized_keys`. Without it the bootstrap leaves root reachable over
  ssh with **no password**, which is not acceptable on a deployment network.
- `country=` must match where the board runs, or the regulatory domain can
  disable the channel the access point is on.

Keep your edited copies outside the repository: they carry the Wi-Fi passphrase.
They carry base OS setup only, so a lost card carries no device identity and no
cloud access; AWS credentials, daemon config, and release material stay in the
manual steps below.

Boot the board. `unattended.sh` runs as root once networking is up and takes the
board the rest of the way on its own: it enables the community repository,
upgrades packages, installs the fixed runtime package baseline, creates the
root partition in the free space after the boot FAT, runs `setup-alpine` for
the sys install, and reboots into it. No console login and no interactive
setup.

It stops after the OS baseline. Release binaries, udev runlevel setup, camera
configuration, device configuration, and services remain manual steps below,
performed over ssh.

Two properties worth knowing, because they decide whether a bad run is
recoverable:

- **The Wi-Fi configuration and operator key are written onto the new root
  explicitly**, and the script refuses to reboot unless they are present along
  with the `networking`, `wpa_supplicant`, and `sshd` runlevel links. The overlay
  is applied to the tmpfs root of the diskless boot and is *not* applied again
  once the board boots from `mmcblk0p2`, so anything that existed only because
  the overlay was unpacked would otherwise be gone. A board that fails this check
  stays up on the diskless boot, which is reachable; one that rebooted without it
  would need physical recovery.
- **The installed root boots read-only.** Use `root-rw` over SSH when you need
  to change the configuration.

Re-running is safe: if `/dev/mmcblk0p2` already holds a filesystem the script
refuses to repartition and exits, so an interrupted attempt cannot destroy a
board that already converted.

Once the board comes back on the network, confirm it landed where it should
before continuing:

```sh
mount | grep ' / '        # /dev/mmcblk0p2 ... ro   (persistent sys install)
rc-status default | grep -E 'networking|wpa_supplicant|sshd'
sshd -T | grep -iE 'passwordauth|permitrootlogin'
mise --version             # installed by the card, on root's PATH
```

`sshd -T` prints the *effective* configuration. It must show
`permitrootlogin prohibit-password` and `passwordauthentication no`: the image
ships with an empty root password, so a board that accepts password logins over
Wi-Fi is open.

`mise` and the fixed Alpine runtime package baseline are installed by the card
before its first reboot. Everything past that baseline -- udev runlevel setup,
camera configuration, release binaries, daemon config, and services -- is still
a manual step below.

The board boots **read-only**, with `/tmp`, `/var/tmp`, and `/var/log`
on tmpfs, `/etc/resolv.conf` pointed at udhcpc's runtime
output, and the `root-rw` / `root-ro` aliases installed for `root`. Run
`root-rw` before the steps below: apk installs, mise installs, daemon config,
and OpenRC changes all need a writable root. `root-ro` puts it back, and
[Final Reboot Check](#8-final-reboot-check) is the last step.

While the board is still on the diskless boot, check
`/var/log/txing-unattended.log` for installer progress and errors. The script
copies the log to `/root/txing-unattended.log` on the persistent root before
rebooting.

Continue over ssh from [Confirm OS Baseline](#2-confirm-os-baseline).

If you would rather drive base setup by hand instead, the same answers are:

```sh
setup-alpine
```

Answers that matter for a board:

- hostname: any stable name; board identity is the thing id carried in the
  daemon config, the hostname is cosmetic
- interface: `wlan0` with the deployment Wi-Fi SSID and passphrase
  (setup-alpine configures ifupdown-ng + wpa_supplicant + udhcpc), or `eth0`
  with a wired adapter
- NTP client: `busybox` ntpd
- timezone: `Europe/Berlin`
- SSH server: `openssh`, with the operator public key installed for `root` so
  the remaining steps can run over SSH
- disk mode: `none` (the sys install target partition is created next)

The Raspberry Pi image boots diskless from the FAT partition. Convert the
same card to a persistent sys install:

```sh
apk add cfdisk e2fsprogs
cfdisk /dev/mmcblk0
setup-disk -m sys /dev/mmcblk0p2
```

In `cfdisk`, create one Linux partition (`/dev/mmcblk0p2`) in the free space
after the boot FAT partition and write the table before quitting. After
`setup-disk` finishes, point the boot FAT at the new root filesystem if
`setup-disk` did not already do it:

```sh
mount -o remount,rw /media/mmcblk0p1
grep -q 'root=/dev/mmcblk0p2' /media/mmcblk0p1/cmdline.txt \
  || sed -i 's|$| root=/dev/mmcblk0p2|' /media/mmcblk0p1/cmdline.txt
```

After reviewing the successful result, reboot manually into the sys install.

All remaining steps run as `root` on the sys install while the root
filesystem is still writable. `setup-disk -m sys` writes a UUID-based
`/etc/fstab` and mounts the boot FAT at `/boot` (not `/media/mmcblk0p1`, which
only existed during the diskless boot above); steps 5 and 7 use `/boot` and
those UUIDs.

### 2. Confirm OS Baseline

This is the first step over ssh. Make the root writable and record the device
type, so every later block on this board pastes as written — including after the
reboots below, because `/root/.profile` survives them:

```sh
root-rw
export TXING_DEVICE=tbot            # or: unit, cyberbrick
grep -qxF "export TXING_DEVICE=$TXING_DEVICE" /root/.profile \
  || echo "export TXING_DEVICE=$TXING_DEVICE" >> /root/.profile
echo "device type: $TXING_DEVICE"
```

This is the only value you edit by hand on the board; every block below reads it,
so a typo surfaces immediately as a wrong binary name rather than quietly later.
[Generate And Copy Daemon Config](#4-generate-and-copy-daemon-config) sets two
more on the *operator* machine.

`root-rw` is an alias the card installed in `/root/.profile`. On a board built by
hand the root is not read-only yet, so it reports `not found` and the rest of the
block runs unaffected.

First, the `community` repository. This one line is needed only on a board
brought up by hand, where `setup-alpine` enables `main` alone while libcamera,
grpc, and re2 ship in `community`. On a card-provisioned board `unattended.sh`
already wrote both over https, so it changes nothing — run it anyway, it is
harmless either way:

```sh
sed -i 's|^#\(http.*/community\)$|\1|' /etc/apk/repositories
```

The card installs the fixed runtime package baseline into the persistent root
before its first reboot. Confirm it before moving on, because everything
downstream assumes it:

```sh
apk info -e libstdc++ libcamera libcamera-raspberrypi eudev grpc protobuf iproute2 json-c \
  | sort | tr '\n' ' '; echo
cat /etc/alpine-release /etc/apk/repositories
uname -r
apk list --installed linux-rpi libcamera libcamera-raspberrypi
apk info --who-owns "/lib/modules/$(uname -r)/modules.builtin"
```

All eight named runtime packages must be listed. Confirm both network
repositories use the image's stable branch and the running kernel's module
tree belongs to the installed `linux-rpi` package. If the kernel and module tree
differ, check the Raspberry Pi boot partition before proceeding.

`iproute2` supplies `ss`, used below to confirm that ArduPilot's MAVLink
endpoint is restricted to `127.0.0.1:14550` both before and after the local
MAVLink service connects.

The dev packages provide the shared libraries the musl-dynamic KVS master
needs at runtime. Run the [KVS compatibility check](#check-kvs-compatibility)
against the installed packages before enabling services.

The shared KVS master uses `libjson-c` on all board types. New cards include
it through `json-c-dev`. On an existing Alpine board, install `json-c` during
writable-root maintenance before upgrading KVS, even if the device has no
agent capability.

`libcamera-raspberrypi` and `eudev` are **runtime-only** requirements that the
build-container package set does not imply, and neither is pulled in as a
dependency of anything above:

- `libcamera-dev` pulls in the shared libraries the KVS master links against.
  The Raspberry Pi pipeline
  handler, the `ipa_rpi_vc4.so` IPA module, and the per-sensor tuning files in
  `/usr/share/libcamera/ipa/rpi/vc4/` live in `libcamera-raspberrypi`. Without
  it libcamera starts normally and enumerates zero cameras.
- libcamera links `libudev.so.1` and therefore uses its **udev** device
  enumerator, not the sysfs fallback. apk satisfies `so:libudev.so.1` with
  `eudev-libs` alone, which is the shared library and not the daemon; with no
  udev running, libcamera queries an empty database and again enumerates zero
  cameras while `/dev/media0` works normally. `eudev` supplies the daemon,
  wired into the `sysinit` runlevel in
  [Enable Udev](#2a-enable-udev).

Both failures surface identically and misleadingly, as
`configured camera index is not available` from the KVS master — the error the
capturer raises when the requested camera index exceeds the enumerated camera
count, which is `0`. `v4l-utils` is not required at run time; it provides
`media-ctl` for the diagnostics in
[Camera Does Not Enumerate](#camera-does-not-enumerate).

### 2a. Enable Udev

Alpine's `setup-alpine` leaves the board on busybox `mdev`. libcamera needs a
udev database, so switch device management to udev before starting the device
runtime. `setup-udev` from `alpine-conf` is not present on all Alpine images;
wire the services directly, which is equivalent and image-independent:

```sh
for s in udev udev-trigger udev-settle; do
  rc-update add "$s" sysinit
  rc-service "$s" start
done
```

Verify:

```sh
for s in udev udev-trigger udev-settle; do
  rc-update show sysinit | grep -qxF "$s" || {
    echo "$s is not enabled in sysinit" >&2
    exit 1
  }
  rc-service "$s" status
done

UDEV_DEVICE_COUNT="$(udevadm info --export-db | grep -c '^P:')"
echo "udev database entries: $UDEV_DEVICE_COUNT"
test "$UDEV_DEVICE_COUNT" -ge 100 || {
  echo 'udev database is not populated; rerun udev-trigger' >&2
  exit 1
}
```

All three services must be enabled in `sysinit` and report `started`; the
device count must be at least 100 (normally in the hundreds). `udev-trigger`
is the one that matters and the one easiest to skip:
`udevd` alone starts happily with an **empty database**, and libcamera reads the
database rather than the devices, so it enumerates zero cameras while
`/run/udev` exists, `rc-service udev status` says `started`, and `/dev/media0`
behaves perfectly. Do not use `ls -d /run/udev` as the check — see
[Camera Does Not Enumerate](#camera-does-not-enumerate).

The three services must land in **`sysinit`**, not `default`: device
enumeration has to complete before the txing services start, and `sysinit`
placement is also what makes this survive the read-only-root reboot in
[Configure Read-Only Root](#7-configure-read-only-root). A board where video
works before a reboot and fails after it is almost always udev left in the
wrong runlevel.

### 3. Install Mise

The card's `unattended.sh` already installed `mise` into `/root/.local/bin` and
added it to `/root/.profile`, so `mise --version` works on a freshly provisioned
board. This section is the reference for what it did, and for boards being
brought up by hand.

`mise` ships as a static musl binary and installs on Alpine unchanged:

```sh
mkdir -p "$HOME/.local/bin"
curl https://mise.run | sh
if ! grep -qxF 'export PATH="$HOME/.local/bin:$PATH"' "$HOME/.profile" 2>/dev/null; then
  echo 'export PATH="$HOME/.local/bin:$PATH"' >> "$HOME/.profile"
fi
/root/.local/bin/mise --version
```

### 4. Generate And Copy Daemon Config

On the operator machine, set the thing id and the board's ssh host once, then
paste:

```sh
export TXING_DEVICE=tbot            # or: unit, cyberbrick
export THING_ID=...                 # the AWS IoT thing id for this board
export BOARD_HOST=...               # hostname or address you ssh to

just aws::cert "$THING_ID"
scp "certs/${THING_ID}/${THING_ID}-daemon-config.tgz" \
  "root@${BOARD_HOST}:/tmp/${THING_ID}-daemon-config.tgz"
```

On the board, `TXING_DEVICE` is already set from step 2. `THING_ID` is not — it
is needed only to name the archive that was just copied in, so read it off the
file rather than typing it a second time into a second shell. Remount only
`/` so the uploaded archive stays visible in `/tmp`:

```sh
mount -o remount,rw /
CONFIG_DIR="$HOME/.config/txing/${TXING_DEVICE}-daemon"
CONFIG_TGZ="$(ls -1t /tmp/*-daemon-config.tgz | head -1)"
echo "installing $CONFIG_TGZ into $CONFIG_DIR"

install -d -m 700 "$CONFIG_DIR"
tar --no-same-owner -xzf "$CONFIG_TGZ" -C "$CONFIG_DIR"
chmod 700 "$CONFIG_DIR"
chmod 600 "$CONFIG_DIR/daemon.env"
chmod 600 "$CONFIG_DIR/certificate.arn"
chmod 600 "$CONFIG_DIR/certificate.pem.crt"
chmod 600 "$CONFIG_DIR/private.pem.key"
chmod 600 "$CONFIG_DIR/public.pem.key"
chmod 644 "$CONFIG_DIR/AmazonRootCA1.pem"
chmod 644 "$CONFIG_DIR/SFSRootCAG2.pem"
for service in \
  txing-unit-hardware-worker \
  txing-unit-daemon \
  txing-tbot-ardupilot \
  txing-tbot-mavlink \
  txing-tbot-daemon \
  txing-kvs-master \
  txing-cyberbrick-ardupilot \
  txing-cyberbrick-mavlink \
  txing-cyberbrick-daemon; do
  test -x "$CONFIG_DIR/services/$service"
done
rm -f "$CONFIG_TGZ"
```

The `echo` before the install is deliberate: `ls -1t` picks the newest matching
archive, so on a board that has been reprovisioned it is worth seeing which one
was chosen before it is unpacked over the live config.

`AmazonRootCA1.pem` is the daemon's MQTT trust root; `SFSRootCAG2.pem` is the
Starfield Services Root CA G2 that the KVS master's signaling TLS verifies
against (see [OS And ABI Contract](#os-and-abi-contract)). Both are fetched
from AWS's public repository by `just aws::cert` and shipped in the bundle.
Every board bundle also contains the complete OpenRC service catalog under
`services/`. KVS has one common service-owned script. The runtime section
installs it under the selected device type's OpenRC name and copies only the
other relevant scripts into `/etc/init.d`.

`daemon.env` is rendered from
`devices/common/daemon.env.template` and uses plain `KEY=value`
lines so both the daemon and the hardware worker init script can consume the
same root-owned file. Certificate paths are omitted by default; the daemon
derives colocated paths from the loaded `daemon.env` directory. For manual
shell export, use
`set -a; . /root/.config/txing/${TXING_DEVICE}-daemon/daemon.env; set +a`.
Motor calibration, including
`TXING_MOTOR_LEFT_TRACK_POWER_PERCENT`/`TXING_MOTOR_RIGHT_TRACK_POWER_PERCENT`
track trim, follows the board contract above.

#### Refresh the daemon role

After re-enlistment, run the following command on the operator machine.
It updates the existing role's device policy using the same registered
capabilities as certificate provisioning. It leaves the board's files and
certificate unchanged.

```sh
just ${TXING_DEVICE}::board::role-policy "$THING_ID"
```

Verify that KVS master access covers only this Thing's board video channel,
its MAVLink channel when it declares `mavlink`, and its Live signaling channel
when it declares `agent`. Office chat remains on the agent's separate channel.

### 5. Enable PWM Overlay And Camera

Both of these need a reboot to take effect, so they come before the services
rather than after. The hardware worker looks for `/sys/class/pwm/pwmchip0` at
every start and the KVS master enumerates cameras at every start; if the
services come up first, both fail on hardware that is merely not configured yet,
and the logs from that first start have to be read past rather than trusted.
Complete this step before [installing the device runtime and OpenRC services](#6-install-device-runtime-and-openrc-services)
so you can verify the services against the board's configured hardware.

After `setup-disk -m sys`, the boot FAT partition is mounted at `/boot` (the
`/media/mmcblk0p1` mount only exists during the diskless boot in step 1).
Alpine's managed `/boot/config.txt` explicitly says not to modify it because a
bootloader upgrade replaces it. Its `include usercfg.txt` line makes
`/boot/usercfg.txt` the persistent operator configuration file. Refuse to
continue if that include is absent rather than writing to managed `config.txt`:

```sh
grep -qxF 'include usercfg.txt' /boot/config.txt || {
  echo '/boot/config.txt must include usercfg.txt; do not modify config.txt' >&2
  exit 1
}

case "${TXING_DEVICE:?run step 2 first, or export TXING_DEVICE}" in
  unit|tbot)
    PWM_OVERLAY='dtoverlay=pwm-2chan,pin=12,func=4,pin2=13,func2=4'
    ;;
  cyberbrick)
    PWM_OVERLAY='dtoverlay=pwm-2chan'
    ;;
  *)
    echo "unsupported board device type: $TXING_DEVICE" >&2
    exit 1
    ;;
esac

sed -i '/^dtoverlay=pwm-2chan/d' /boot/usercfg.txt
echo "$PWM_OVERLAY" >> /boot/usercfg.txt
grep -qxF "$PWM_OVERLAY" /boot/usercfg.txt
```

The `pwm-2chan.dtbo` overlay ships in Alpine's `raspberrypi-bootloader`
content already present on the boot FAT partition. The kernel exposes its two
channels as `pwmchip0` channels 0 and 1 regardless of which header pins the
overlay assigns. Unit and TBot motor controllers are wired to GPIO 12 and 13,
so they require the explicit `pin`/`func` parameters above. Unit's hardware
worker and TBot's ArduPilot defaults use those PWM channels with direction GPIO
5 and 6. Cyberbrick uses the overlay defaults, GPIO 18 for PWM0 and GPIO 19
for PWM1, and has no direction GPIO configuration. Do not substitute the
Cyberbrick default overlay on Unit or TBot: the motor controller receives no
PWM signal.

`/sys/class/pwm/pwmchip0` appears only after a reboot; until then the Unit
hardware worker or TBot ArduPilot cannot drive the tracks. The camera changes
below need a reboot too, so the single one at the end of this step covers both.

Enable firmware autodetection for the connected supported CSI camera and the
two kernel modules needed by the current KVS video path. These settings belong
in `usercfg.txt`; nothing in the base Alpine image enables them:

```sh
grep -qxF 'camera_auto_detect=1' /boot/usercfg.txt ||
  echo 'camera_auto_detect=1' >> /boot/usercfg.txt

for m in bcm2835-codec bcm2835-isp; do
  grep -qx "$m" /etc/modules || echo "$m" >> /etc/modules
done
```

`camera_auto_detect=1` makes the firmware probe the CSI sensor over I²C and
load the matching overlay. A successful boot exposes the sensor and a
`unicam-image` node; its `/dev/videoN` number can vary. If autodetection misses
the camera, identify the sensor, set `camera_auto_detect=0` in `usercfg.txt`,
add the sensor's overlay, and reboot. Raspberry Pi Camera Module v2.1 uses
`dtoverlay=imx219` and Camera Module 3 uses `dtoverlay=imx708`. If the sensor
identity is uncertain, power down the board before checking the camera or
reseating the CSI cable. [Raspberry Pi camera configuration](https://www.raspberrypi.com/documentation/accessories/camera-software.html#configuration)

The two modules cover the rest of the pipeline and neither autoloads:

- `bcm2835-codec` registers the V4L2 H.264 encoder at `/dev/video11`, which
  the KVS master opens by that hard-coded path. Missing, the capturer fails
  with `failed to open V4L2 H.264 encoder` *after* the camera opens
  successfully.
- `bcm2835-isp` registers the ISP nodes (`/dev/video13`–`/dev/video16`,
  `/dev/video20`–`/dev/video23`) and its own media devices. libcamera's
  `rpi/vc4` pipeline handler needs an ISP media device in addition to Unicam,
  so without it enumeration returns zero cameras even when the sensor probes
  correctly.

Reboot after this step and confirm before continuing:

```sh
ls /dev/video* /dev/media*
for d in /sys/class/video4linux/*; do echo "$(basename $d) -> $(cat $d/name)"; done
dmesg | grep -iE 'imx|ov5647|unicam|codec'
```

Expect the sensor subdev named for the attached module (for example
`imx219` or `ov5647`), one `unicam-image` node at any `/dev/videoN`, and the
BCM2835 H.264 encoder at `/dev/video11`. Expect a `unicam` media controller
plus codec and ISP media controllers; their count and numbering vary by
Raspberry Pi model and kernel probe order.

Confirm the PWM chip appeared as well, since the services in the next step
depend on it:

```sh
ls -d /sys/class/pwm/pwmchip0
```

Resolve anything missing here before continuing.
[Camera Does Not Enumerate](#camera-does-not-enumerate) works down the video
pipeline in order; a missing `pwmchip0` means the overlay line did not land in
the firmware-read `usercfg.txt`.

The reboot also reseals the root filesystem read-only on a card-provisioned
board, so the next step starts by making it writable again.

### 6. Install Device Runtime And OpenRC Services

Everything above this point is a prerequisite of what follows, and each one fails
later and confusingly if skipped: missing apk packages surface as a wall of
`Error loading shared library` from a binary that is actually correct, and an
untriggered udev surfaces as `configured camera index is not available` from a
camera that is actually working. Confirm all of it in one paste first:

```sh
printf 'step 2  packages: '
apk info -e libstdc++ libcamera libcamera-raspberrypi eudev grpc protobuf iproute2 json-c \
  | sort | tr '\n' ' '; echo

printf 'step 2a runlevel:\n'
for s in udev udev-trigger udev-settle; do
  rc-update show sysinit | grep -qF "$s" || {
    echo "$s is not enabled in sysinit" >&2
    exit 1
  }
  rc-service "$s" status
done

printf 'step 2a database: '
command -v udevadm >/dev/null || {
  echo 'udevadm absent - eudev not installed, do step 2 first' >&2
  exit 1
}
UDEV_DEVICE_COUNT="$(udevadm info --export-db | grep -c '^P:')"
echo "$UDEV_DEVICE_COUNT"
test "$UDEV_DEVICE_COUNT" -ge 100 || {
  echo 'udev database is not populated; rerun udev-trigger' >&2
  exit 1
}

printf 'step 5  hardware: '
ls -d /sys/class/pwm/pwmchip0 /dev/video11 2>&1 | tr '\n' ' '; echo
for d in /sys/class/video4linux/video*; do
  [ "$(cat "$d/name")" = unicam-image ] && echo "camera: /dev/$(basename "$d")"
done

printf 'step 2  device:   %s\n' "${TXING_DEVICE:?run step 2 first}"
```

Each line names the step that fixes it:

| Line | Expected |
| --- | --- |
| `step 2 packages` | all eight named |
| `step 2a runlevel` | each of `udev`, `udev-trigger`, and `udev-settle` reports `status: started` |
| `step 2a database` | at least `100` (normally hundreds) |
| `step 5 hardware` | `pwmchip0`, the H.264 encoder at `video11`, and one `camera:` line |
| `step 2 device` | `unit`, `tbot`, or `cyberbrick` |

These fail in a chain, so fix them in step order: without step 2's package
baseline there is no `eudev`, so step 2a's `rc-update add udev sysinit` fails
too and one missing package shows up as three broken lines. Fixing it here costs
minutes; found later it is a wall of `Error loading shared library` from a
correct binary, or `configured camera index is not available` from a working
camera.

#### Check KVS compatibility

After `mise install` and before enabling OpenRC services, confirm the
installed KVS version is the release checked in step 1 and that its libraries
resolve on this board.

```sh
KVS=/root/.local/share/mise/installs/txing-board-kvs-master/latest/txing-board-kvs-master
"$KVS" --version &&
  KVS_LIBS="$(ldd "$KVS")" &&
  printf '%s\n' "$KVS_LIBS" | grep -E '^[[:space:]]*libcamera\.so\.[^[:space:]]+ => /usr/lib/' &&
  printf '%s\n' "$KVS_LIBS" | grep -E '^[[:space:]]*libcamera-base\.so\.[^[:space:]]+ => /usr/lib/' &&
  printf '%s\n' "$KVS_LIBS" | grep -E '^[[:space:]]*libjson-c\.so\.[^[:space:]]+ => /usr/lib/'
```

All three library lines must appear. If the check fails, resolve the release and
Alpine package mismatch before starting any services.

#### Unit runtime

The following runtime install is for **Unit**. It installs the Unit daemon, KVS
master, and hardware worker. TBot uses [TBot MAVLink runtime](#tbot-mavlink-runtime)
below; Cyberbrick uses [Cyberbrick runtime](#cyberbrick-runtime). Both `"0s"` settings exist
because a board installs first-party releases minutes after they are published,
which is exactly the case each default is tuned against:

- `minimum_release_age` opts out of mise's 24-hour supply-chain filter. Left at
  the default, `latest` resolves to nothing and mise warns about a date filter.
- `fetch_remote_versions_cache` opts out of caching the remote version list. Left
  at a non-zero window, a release published inside that window is invisible:
  `mise upgrade` reports *All tools are up to date* and stays on the old
  version, with no warning and nothing in `mise ls-remote` to suggest a newer
  release exists. This matches `rig/install-mise-tools.sh`. On a board still
  carrying a cached window, `mise cache clear` forces the re-read.

The reboot at the end of the previous step brought the root back up **read-only**
on a card-provisioned board, so make it writable again before anything here
writes a file. `root-rw` covers the rest of this step and step 7; it is
idempotent, so running it on an already-writable root is harmless.

```sh
: "${TXING_DEVICE:?run step 2 first, or export TXING_DEVICE}"
case "$TXING_DEVICE" in
  unit) ;;
  *)
    echo 'This runtime block applies only to Unit; use the TBot or Cyberbrick runtime.' >&2
    exit 1
    ;;
esac
root-rw

install -d -m 700 /root/.config/mise/conf.d /root/.local/share/mise
cat >/root/.config/mise/conf.d/txing-${TXING_DEVICE}-daemon.toml <<EOF
[settings]
fetch_remote_versions_cache = "0s"
minimum_release_age = "0s"

[tool_alias]
txing-${TXING_DEVICE}-daemon = "github:mparkachov/txing"
txing-board-kvs-master = "github:mparkachov/txing"
txing-${TXING_DEVICE}-hardware-worker = "github:mparkachov/txing"

[tools.txing-${TXING_DEVICE}-daemon]
version = "latest"
version_prefix = "${TXING_DEVICE}-v"
asset_pattern = "txing-${TXING_DEVICE}-daemon-linux-aarch64.tar.gz"

[tools.txing-board-kvs-master]
version = "latest"
version_prefix = "kvs-master-v"
asset_pattern = "txing-board-kvs-master-linux-aarch64.tar.gz"

[tools.txing-${TXING_DEVICE}-hardware-worker]
version = "latest"
version_prefix = "${TXING_DEVICE}-v"
asset_pattern = "txing-${TXING_DEVICE}-hardware-worker-linux-aarch64.tar.gz"
EOF

MISE_TRUSTED_CONFIG_PATHS=/root/.config/mise \
  /root/.local/bin/mise install \
    txing-${TXING_DEVICE}-daemon@latest \
    txing-board-kvs-master@latest \
    txing-${TXING_DEVICE}-hardware-worker@latest
```

The `: "${TXING_DEVICE:?...}"` guard is the first line of every block from here
on that writes files. With `TXING_DEVICE` unset these heredocs would otherwise
expand to paths like `txing--daemon` and write plausible-looking rubbish, so the
blocks refuse to start instead.

Check the resolved binaries before writing the services. Every binary must
report the release version; the static daemon and hardware worker must show
no shared-library dependencies (musl `ldd` refuses them or lists only the
loader), and the musl-dynamic KVS master must use the musl interpreter and
resolve all shared libraries:

```sh
case "${TXING_DEVICE:?export the board device type}" in
  unit) ;;
  *)
    echo 'Use the TBot or Cyberbrick runtime instructions below.' >&2
    exit 1
    ;;
esac
INSTALLS=/root/.local/share/mise/installs
DAEMON="$INSTALLS/txing-${TXING_DEVICE}-daemon/latest/txing-${TXING_DEVICE}-daemon"
KVS="$INSTALLS/txing-board-kvs-master/latest/txing-board-kvs-master"
WORKER="$INSTALLS/txing-${TXING_DEVICE}-hardware-worker/latest/txing-${TXING_DEVICE}-hardware-worker"

/root/.local/bin/mise list
"$DAEMON" --version
"$KVS" --version
"$WORKER" --version
ldd "$DAEMON" || true
ldd "$WORKER" || true
```

Run [Check KVS compatibility](#check-kvs-compatibility) before continuing.

`INSTALLS`, `DAEMON`, `KVS`, and `WORKER` are plain shell variables, not
exported: nothing the daemon reads may leak in from an operator shell, for the
reason given in [Video Never Reaches READY](#video-never-reaches-ready). Every
later block that needs them redeclares them, so each stays self-contained after
a reconnect.

Confirm the KVS signaling anchor provisioned with the daemon config is
present and names the expected root:

```sh
openssl x509 -in "/root/.config/txing/${TXING_DEVICE}-daemon/SFSRootCAG2.pem" \
  -noout -subject
```

The subject must name `Starfield Services Root Certificate Authority - G2`.
The KVS service points its TLS at this file through
`TXING_KVS_SYSTEM_CA_CERT_PATH` (set in the init script below), because the
SDK cannot verify the signaling chain against the full OS bundle. This anchor
is stable (valid to 2037).

Install the selected device's OpenRC init scripts from the daemon config bundle.
There is no OpenRC equivalent of
unit's `txing-unit.target`; each service is enabled individually and OpenRC
dependencies order them hardware worker, then daemon, then KVS master. The
daemon owns the board-video bridge socket; the KVS master connects to it as a
separate service. The hardware worker owns the BoardHardware socket; the
daemon connects to it as a client and degrades if it is unavailable. All
three services run under `supervise-daemon`, which restarts them on failure
with bounded respawn limits. The daemons exit cleanly on the default
supervise-daemon stop signal.

```sh
: "${TXING_DEVICE:?run step 2 first, or export TXING_DEVICE}"
SERVICE_DIR=/root/.config/txing/${TXING_DEVICE}-daemon/services
install -m 755 \
  "$SERVICE_DIR/txing-${TXING_DEVICE}-hardware-worker" \
  /etc/init.d/txing-${TXING_DEVICE}-hardware-worker
install -m 755 "$SERVICE_DIR/txing-${TXING_DEVICE}-daemon" /etc/init.d/txing-${TXING_DEVICE}-daemon
install -m 755 "$SERVICE_DIR/txing-kvs-master" /etc/init.d/txing-${TXING_DEVICE}-kvs-master
for s in hardware-worker daemon kvs-master; do
  service=txing-${TXING_DEVICE}-$s
  sh -n "/etc/init.d/$service"
done
```

Silence means the three installed scripts are syntactically valid. The binary
checks immediately above already confirmed their commands exist. Then enable
and start them, dependencies first:

```sh
rc-update add txing-${TXING_DEVICE}-hardware-worker default
rc-update add txing-${TXING_DEVICE}-daemon default
rc-update add txing-${TXING_DEVICE}-kvs-master default
rc-service txing-${TXING_DEVICE}-hardware-worker restart
rc-service txing-${TXING_DEVICE}-daemon restart
rc-service txing-${TXING_DEVICE}-kvs-master restart
```

Verify:

```sh
rc-status default
for s in hardware-worker daemon kvs-master; do
  rc-service txing-${TXING_DEVICE}-$s status
done
for s in hardware-worker daemon kvs-master; do
  echo "== $s"
  tail -n 160 /var/log/txing-${TXING_DEVICE}-$s.log
done
```

Expected:

- all three services are `started` and stay up under `supervise-daemon`
- the daemon's local OpenRC log (`/var/log/txing-<device>-daemon.log`)
  captures stdout/stderr, including startup/fatal errors, but can otherwise be
  quiet. Confirm a stable single daemon PID, the bound bridge socket and fresh
  retained capability state. The current Go runtime has CloudWatch helper
  code/configuration but does not wire a log writer into `RunRuntime`; an empty
  local file is not proof of CloudWatch delivery
- the daemon binds `/run/txing-<device>-daemon/board-video-bridge.sock`
- the hardware worker binds
  `/run/txing-<device>-hardware-worker/<device>-hardware.sock`
- the worker logs version and local actuator readiness. `PWM chip path does not
  exist` is a **failure** here, not a pending step: the overlay went in at
  [Enable PWM Overlay And Camera](#5-enable-pwm-overlay-and-camera) and the
  board has rebooted since
- MQTT connects and retained `board`, dynamic `mcp`, and `video` state is
  published (visible in CloudWatch)
- the KVS master reaches READY over the bridge, because the camera was enabled
  in the previous step. `configured camera index is not available` followed by
  supervise-daemon retiring it to `failed` is expected only when no camera is
  physically attached; with one attached it is a fault, and
  [Camera Does Not Enumerate](#camera-does-not-enumerate) works down the
  pipeline
- REDCON can reach `1` after Sparkplug projection sees fresh `board`, `mcp`,
  and `video` capability state

#### TBot MAVLink runtime

TBot starts ArduPilot, the local MAVLink service, the daemon, and the shared
KVS master in that order. ArduPilot is the exclusive DRV8835 owner. Its
MAVLink endpoint is loopback-only; Office reaches it only through the separate
`<thing>-mavlink` WebRTC data peer. TBot has no MCP, hardware-worker, or
automatic fallback path. Keep the chassis lifted and motor power isolated
until the physical-acceptance milestone authorizes motion.

For a clean-card reinstall of an already-enlisted TBot, use its existing
valid certificate/configuration bundle with the MAVLink capabilities. The
existing Thing and rig association carry over. Check the bundle's service
scripts against the source commits recorded in the release notes for the
installed TBot and shared KVS releases. Copy any updated scripts from those
commits into the board's service catalog before installing them into OpenRC.
The [ArduPilot service script](../../devices/tbot/ardupilot/openrc/txing-tbot-ardupilot)
must export the three motor envelope values to the installed ArduPilot binary.
For the first MAVLink cutover, apply the catalog and IAM changes, re-enlist
the TBot against its existing rig, and create the matching bundle on the
operator workstation:

```sh
: "${RIG_THING_ID:?set the existing raspi rig Thing ID}"
: "${THING_ID:?set the existing TBot Thing ID}"
: "${TBOT_DEVICE_NAME:?set the existing TBot registry name (attributes.name; usually tbot)}"
just aws::deploy

# deploy-device's third argument is the registry name, not a Thing ID.
# Its result must keep the existing Thing ID and report "created": false.
just aws::deploy-device "$RIG_THING_ID" tbot "$TBOT_DEVICE_NAME"

# aws::cert refuses to overwrite local material. Move the old local bundle
# aside before creating and installing the fresh one by the steps below.
just aws::cert "$THING_ID"
```

Copy the TBot's bundle to the clean card before installing its runtime.
On the operator workstation:

```sh
: "${BOARD_HOST:?set the TBot hostname or address}"
scp "certs/${THING_ID}/${THING_ID}-daemon-config.tgz" \
  "root@${BOARD_HOST}:/tmp/${THING_ID}-daemon-config.tgz"
```

On the TBot, unpack it into the TBot-specific configuration directory. Remount
only `/` so the uploaded archive stays visible in `/tmp`. A clean card has
exactly one matching archive in `/tmp`:

```sh
mount -o remount,rw /
set -- /tmp/*-daemon-config.tgz
test "$#" -eq 1 && test -f "$1" || {
  echo 'expected exactly one daemon-config archive in /tmp' >&2
  exit 1
}
CONFIG_TGZ=$1
CONFIG_DIR=/root/.config/txing/tbot-daemon

install -d -m 700 "$CONFIG_DIR"
tar --no-same-owner -xzf "$CONFIG_TGZ" -C "$CONFIG_DIR"
chmod 700 "$CONFIG_DIR"
chmod 600 "$CONFIG_DIR/daemon.env" \
  "$CONFIG_DIR/certificate.arn" \
  "$CONFIG_DIR/certificate.pem.crt" \
  "$CONFIG_DIR/private.pem.key" \
  "$CONFIG_DIR/public.pem.key"
chmod 644 "$CONFIG_DIR/AmazonRootCA1.pem" "$CONFIG_DIR/SFSRootCAG2.pem"
rm -f "$CONFIG_TGZ"
```

Install a matching forward-only TBot daemon, MAVLink, ArduPilot/defaults, and
shared KVS release together with the TBot daemon bundle. Its `daemon.env`
must declare `TXING_DAEMON_CAPABILITIES=board,mavlink,video`; do not reuse a
pre-cutover MCP bundle. Use the checked service catalog for the four scripts
below.

On a clean card, the common setup has installed the `mise` executable but not
the TBot runtime tools. In one writable-root window, configure and install the
three matching `tbot-v*` artifacts plus the shared `kvs-master-v*` artifact:

```sh
: "${TXING_DEVICE:?run step 2 first, or export TXING_DEVICE}"
case "$TXING_DEVICE" in
  tbot) ;;
  *)
    echo 'This runtime block applies only to TBot.' >&2
    exit 1
    ;;
esac
root-rw
install -d -m 700 /root/.config/mise/conf.d /root/.local/share/mise
cat >/root/.config/mise/conf.d/txing-tbot-runtime.toml <<'EOF'
[settings]
fetch_remote_versions_cache = "0s"
minimum_release_age = "0s"

[tool_alias]
txing-tbot-daemon = "github:mparkachov/txing"
txing-board-kvs-master = "github:mparkachov/txing"
txing-tbot-mavlink = "github:mparkachov/txing"
txing-tbot-ardupilot = "github:mparkachov/txing"

[tools.txing-tbot-daemon]
version = "latest"
version_prefix = "tbot-v"
asset_pattern = "txing-tbot-daemon-linux-aarch64.tar.gz"

[tools.txing-board-kvs-master]
version = "latest"
version_prefix = "kvs-master-v"
asset_pattern = "txing-board-kvs-master-linux-aarch64.tar.gz"

[tools.txing-tbot-mavlink]
version = "latest"
version_prefix = "tbot-v"
asset_pattern = "txing-tbot-mavlink-linux-aarch64.tar.gz"

[tools.txing-tbot-ardupilot]
version = "latest"
version_prefix = "tbot-v"
asset_pattern = "txing-tbot-ardupilot-linux-aarch64.tar.gz"
EOF

MISE_TRUSTED_CONFIG_PATHS=/root/.config/mise \
  /root/.local/bin/mise install \
    txing-tbot-daemon@latest \
    txing-board-kvs-master@latest \
    txing-tbot-mavlink@latest \
    txing-tbot-ardupilot@latest

/root/.local/bin/mise list
```

The `0s` settings disable mise's local release age and version cache limits.
If `latest` still lags a published release, follow the
[TBot upgrade procedure](#maintenance).
The ArduPilot archive installs both its executable and
tracked defaults file; it does not install an ArduPilot source checkout.

Run [Check KVS compatibility](#check-kvs-compatibility) before installing or
enabling the TBot services.

On the board, install the owned scripts and remove the obsolete TBot hardware
worker script before enabling the new default runlevel. The exact `rm` target
is deliberate: it cannot affect Unit's worker or any other OpenRC service.

```sh
root-rw
SERVICE_DIR=/root/.config/txing/tbot-daemon/services
for service in txing-tbot-ardupilot txing-tbot-mavlink txing-tbot-daemon txing-kvs-master; do
  test -x "$SERVICE_DIR/$service"
done

install -m 755 "$SERVICE_DIR/txing-tbot-ardupilot" /etc/init.d/txing-tbot-ardupilot
install -m 755 "$SERVICE_DIR/txing-tbot-mavlink" /etc/init.d/txing-tbot-mavlink
install -m 755 "$SERVICE_DIR/txing-tbot-daemon" /etc/init.d/txing-tbot-daemon
install -m 755 "$SERVICE_DIR/txing-kvs-master" /etc/init.d/txing-tbot-kvs-master
for service in txing-tbot-ardupilot txing-tbot-mavlink txing-tbot-daemon txing-tbot-kvs-master; do
  sh -n "/etc/init.d/$service"
done

rc-service txing-tbot-hardware-worker stop || true
rc-update del txing-tbot-hardware-worker default || true
rm -f /etc/init.d/txing-tbot-hardware-worker
test ! -e /etc/init.d/txing-tbot-hardware-worker
```

ArduPilot storage takes precedence over the supplied defaults. Before the
first boot of the cutover release, retain old storage under a distinct name so
`SERIAL1`, the synthetic IMU, skid-steer functions, and safety settings are
loaded from the current defaults:

```sh
rc-service txing-tbot-ardupilot stop || true
STORAGE=/var/tmp/txing-tbot-ardupilot/storage
if test -f "$STORAGE/Rover.stg"; then
  test ! -e "$STORAGE/Rover.stg.pre-mavlink-cutover" || {
    echo 'existing MAVLink-cutover storage backup; inspect it before continuing' >&2
    exit 1
  }
  mv "$STORAGE/Rover.stg" "$STORAGE/Rover.stg.pre-mavlink-cutover"
fi
```

Enable and start the services in ownership order. OpenRC also encodes this as
ArduPilot → MAVLink → daemon → KVS master, so a supervised restart preserves
the same order:

```sh
for service in txing-tbot-ardupilot txing-tbot-mavlink txing-tbot-daemon txing-tbot-kvs-master; do
  rc-update add "$service" default
done
rc-service txing-tbot-ardupilot restart
rc-service txing-tbot-mavlink restart
rc-service txing-tbot-daemon restart
rc-service txing-tbot-kvs-master restart
```

##### Temporary TBot motor envelope

The current TBot battery is a prototype limitation. ArduPilot reads only these
three existing values from `/root/.config/txing/tbot-daemon/daemon.env` at
startup:

```text
TXING_MOTOR_RAW_MAX_SPEED=480
TXING_MOTOR_CMD_RAW_MIN_SPEED=100
TXING_MOTOR_CMD_RAW_MAX_SPEED=200
```

The sysfs PWM backend applies the envelope to each track after ArduRover
mixing, including differential turns. Neutral is zero duty and every
nonneutral output is limited to approximately 20.833%–41.667% duty. This
reduces current demand by limiting the commanded duty. Its guarantee applies
to commands handled by the PWM backend. To make a temporary manual
override, disarm the rover, isolate motor power, make the board root writable,
and edit only those three plain `KEY=value` lines. They must be nonnegative
integers with `raw maximum > 0`, `command minimum < command maximum`, and
`command maximum <= raw maximum`. The service refuses a missing file or missing
key; ArduPilot then rejects malformed or out-of-range values without enabling
motor output.

Record the existing values before editing, then restart only ArduPilot while
the tracks remain unpowered:

```sh
grep -E '^TXING_MOTOR_(RAW_MAX_SPEED|CMD_RAW_MIN_SPEED|CMD_RAW_MAX_SPEED)=' \
  /root/.config/txing/tbot-daemon/daemon.env
rc-service txing-tbot-ardupilot restart
rc-service txing-tbot-ardupilot status
```

The operator must restore the tracked values after a temporary experiment and
must not use Unit track-power trim to tune TBot. This workaround is removed in
a separate approved change when the battery/power design supports the intended
full motor range.

Verify that no unsigned MAVLink listener is exposed beyond loopback and that
the former motor owner cannot return:

```sh
for service in txing-tbot-ardupilot txing-tbot-mavlink txing-tbot-daemon txing-tbot-kvs-master; do
  rc-service "$service" status
done
test ! -e /etc/init.d/txing-tbot-hardware-worker
test ! -S /run/txing-tbot-hardware-worker/tbot-hardware.sock
ss -uanp | grep -F '127.0.0.1:14550'
if ss -uanp | grep -Fq '0.0.0.0:14550'; then
  echo 'MAVLink must not listen on all network interfaces' >&2
  exit 1
fi
test -S /run/txing-tbot-mavlink/tbot-mavlink.sock
test -S /run/txing-tbot-daemon/mavlink-bridge.sock
tail -n 160 /var/log/txing-tbot-ardupilot/ardupilot.log
tail -n 160 /var/log/txing-tbot-mavlink.log
```

The MAVLink service reconnects to ArduPilot and reports link/heartbeat status
to the daemon. The daemon advertises MAVLink only after that local status is
ready and the independent KVS control peer is ready; it does not require an
Office peer or working camera/video session. On active WebRTC control-channel
loss, release, or active-control lease expiry, it requests neutral, Hold, and
ordinary disarm. While the active lease remains held, a 500 ms gap in
`MANUAL_CONTROL` is only a drive-input watchdog: it requests neutral without
changing mode or disarming, so an idle controller remains ready for its next
arrow-key input. Shutdown and REDCON 4 also make bounded neutral, Hold, and
disarm attempts.

Production disables ArduPilot's DataFlash file backend: `/var/log` is a
16 MiB tmpfs and ArduPilot reserves 8 MiB of free space before it can log.
Console output remains at `/var/log/txing-tbot-ardupilot/ardupilot.log`.

For a short diagnostic session, leave the root filesystem read-only and create
the explicit, volatile diagnostic marker before starting ArduPilot. It layers
the packaged diagnostic defaults over the production defaults, enables
comprehensive DataFlash file logging, and uses the existing 96 MiB `/var/tmp`
tmpfs. The profile is inherited by supervision but is not persisted: stopping
the service consumes the marker, and a reboot also returns to production
logging automatically.

```sh
rc-service txing-tbot-ardupilot stop
install -d -m 0755 /var/tmp/txing-tbot-ardupilot
: >/var/tmp/txing-tbot-ardupilot/diagnostic-logging.enabled
rc-service txing-tbot-ardupilot start
rc-service txing-tbot-ardupilot status
df -h /var/tmp/txing-tbot-ardupilot
ls -lh /var/tmp/txing-tbot-ardupilot/logs
```

The diagnostic log is volatile and captures only the current boot. Stop the
service before returning to the ordinary profile; `stop_post` removes the
marker:

```sh
rc-service txing-tbot-ardupilot stop
test ! -e /var/tmp/txing-tbot-ardupilot/diagnostic-logging.enabled
rc-service txing-tbot-ardupilot start
```

Return the root filesystem to read-only and reboot manually after the services
remain healthy. On reconnect, confirm `mount | grep ' / '` reports `ro`, then
repeat the kernel/package, KVS, OpenRC, and loopback checks. With motor power
isolated, verify MAVLink heartbeat and live camera video in Office at REDCON 1.
For a first cutover, deploy the matching Office source after board validation.
After the forward-only cutover is proven,
manually remove the obsolete retained TBot MCP topics and named shadow; no
release, installer, or AWS command performs that cleanup automatically.

#### Historical TBot direct-QGroundControl proof of concept

This retained record describes the pre-cutover manual ArduPilot proof. It is
not a supported runtime or a rollback path: do not follow its hardware-worker
handoff steps on a MAVLink TBot. The current TBot runtime is the section above.

Keep motor power isolated before installing or starting this service. The
unsigned MAVLink endpoint is permitted only on a trusted isolated LAN.

Install the TBot release asset through a separate root-owned mise entry. This
installs the executable and defaults from `tbot-v*`; it does not install an
ArduPilot source checkout:

```sh
root-rw
install -d -m 700 /root/.config/mise/conf.d /root/.local/share/mise
cat >/root/.config/mise/conf.d/txing-tbot-ardupilot.toml <<'EOF'
[settings]
fetch_remote_versions_cache = "0s"
minimum_release_age = "0s"

[tool_alias]
txing-tbot-ardupilot = "github:mparkachov/txing"

[tools.txing-tbot-ardupilot]
version = "latest"
version_prefix = "tbot-v"
asset_pattern = "txing-tbot-ardupilot-linux-aarch64.tar.gz"
EOF

MISE_TRUSTED_CONFIG_PATHS=/root/.config/mise \
  /root/.local/bin/mise install txing-tbot-ardupilot@latest

ARDUPILOT=/root/.local/share/mise/installs/txing-tbot-ardupilot/latest/txing-tbot-ardupilot
DEFAULTS=/root/.local/share/mise/installs/txing-tbot-ardupilot/latest/txing-tbot-ardupilot.defaults.parm
test -x "$ARDUPILOT"
test -r "$DEFAULTS"
"$ARDUPILOT" --help >/dev/null
```

The board configuration bundle carries the complete service catalog. For an
already provisioned board, obtain the updated catalog through the normal
operator bundle process, then copy only the new service entry; do not unpack a
new bundle over the existing `daemon.env` or certificates. Install and inspect
the TBot service, but do not enable it:

```sh
SERVICE_DIR=/root/.config/txing/tbot-daemon/services
install -m 755 "$SERVICE_DIR/txing-tbot-ardupilot" /etc/init.d/txing-tbot-ardupilot
sh -n /etc/init.d/txing-tbot-ardupilot

rc-update show default | grep -F txing-tbot-hardware-worker
if rc-update show default | grep -Fq txing-tbot-ardupilot; then
  echo 'txing-tbot-ardupilot must not be in the default runlevel' >&2
  exit 1
fi
rc-service txing-tbot-hardware-worker status
if rc-service txing-tbot-ardupilot status >/dev/null 2>&1; then
  echo 'txing-tbot-ardupilot must be stopped before manual ownership transfer' >&2
  exit 1
fi
```

ArduPilot persistent storage takes precedence over the supplied defaults. Before
the first start of the current TBot ArduPilot release, retain the old storage
file under a distinct name. This is required for the `SERIAL1` UDP endpoint,
the synthetic IMU, current skid-steer outputs, and ArduPilot's
`ARMING_SKIPCHK` parameter (which replaced `ARMING_CHECK`):

```sh
rc-service txing-tbot-ardupilot stop
STORAGE=/var/tmp/txing-tbot-ardupilot/storage
if test -f "$STORAGE/Rover.stg"; then
  test ! -e "$STORAGE/Rover.stg.pre-tbot-defaults" || {
    echo 'existing TBot-defaults storage backup; inspect it before continuing' >&2
    exit 1
  }
  mv "$STORAGE/Rover.stg" "$STORAGE/Rover.stg.pre-tbot-defaults"
fi
```

To give the lifted, secured chassis to ArduPilot, keep motor power isolated,
disarm any previous controller, then stop and verify the hardware worker before
starting ArduPilot. Confirm both tracks are stationary before continuing; never
run both motor owners:

```sh
rc-service txing-tbot-hardware-worker stop
if rc-service txing-tbot-hardware-worker status >/dev/null 2>&1; then
  echo 'hardware worker did not stop; do not start ArduPilot' >&2
  exit 1
fi
test -c /dev/gpiochip0 || {
  echo '/dev/gpiochip0 is required for the TBot direction outputs' >&2
  exit 1
}

rc-service txing-tbot-ardupilot start
rc-service txing-tbot-ardupilot status
ss -uanp | grep -F '127.0.0.1:14550'
```

`txing-tbot-ardupilot` exposes `udpin:127.0.0.1:14550` through Linux `SERIAL1`,
the normal telemetry UART. `SERIAL0` is the process console and is disabled for
MAVLink by the defaults, so the UDP endpoint is the sole GCS backend. Connect
QGroundControl only after the service reports started, verify telemetry and
parameter download, and keep the chassis lifted and secured before energizing
motor power. In particular, confirm `ARMING_SKIPCHK` is `-1` and both
`SERVO1_FUNCTION` and `SERVO2_FUNCTION` are `73` and `74` respectively before
an arm attempt; any earlier `Compass`, `3D Accel calibration`, or steering and
throttle pre-arm warning shows that retained parameters still override the
TBot defaults. The GCS-link failsafe is `FS_GCS_ENABLE=1`, `FS_TIMEOUT=1`, and
`FS_ACTION=2` (Hold); do not change it during powered acceptance. Its storage,
terrain, and console output are recreated under
`/var/tmp/txing-tbot-ardupilot/` and `/var/log/txing-tbot-ardupilot/`; they are
ephemeral on the board's tmpfs mounts. Production disables ArduPilot's
DataFlash file backend because `/var/log` is a 16 MiB tmpfs. Do not change
motor, relay, or failsafe defaults during this proof of concept. `Failed to get GPIO memory map` in the
ArduPilot log identifies an obsolete TBot artifact that still selects the
legacy Raspberry Pi GPIO mapper; stop it and install the current release.

QGroundControl discovers a vehicle only after MAVLink `HEARTBEAT` frames; a
`STATUSTEXT` frame alone is not a connection. If the UDP probe receives
`Beginning INS calibration. Do not move vehicle` but never a heartbeat, the
board is running an artifact without the TBot synthetic-IMU backend. Stop it
and install the current TBot release before retrying.

To return to normal control, first disarm in QGroundControl and isolate motor
power. Stop and verify ArduPilot before restoring and verifying the hardware
worker:

```sh
rc-service txing-tbot-ardupilot stop
if rc-service txing-tbot-ardupilot status >/dev/null 2>&1; then
  echo 'ArduPilot did not stop; do not restore the hardware worker' >&2
  exit 1
fi

rc-service txing-tbot-hardware-worker start
rc-service txing-tbot-hardware-worker status
tail -n 160 /var/log/txing-tbot-hardware-worker.log
```

After the worker reports local actuator readiness, return the root filesystem
to read-only and reboot manually. On reconnect, prove that boot has restored
the normal owner and has not started ArduPilot:

```sh
rc-update show default | grep -F txing-tbot-hardware-worker
if rc-update show default | grep -Fq txing-tbot-ardupilot; then
  echo 'ArduPilot is unexpectedly enabled at boot' >&2
  exit 1
fi
rc-service txing-tbot-hardware-worker status
if rc-service txing-tbot-ardupilot status >/dev/null 2>&1; then
  echo 'ArduPilot is unexpectedly running after reboot' >&2
  exit 1
fi
```

#### Cyberbrick runtime

Cyberbrick starts ArduPilot, MAVLink, the daemon, and KVS master in that order.
ArduPilot is the only PWM owner. There is no
direction GPIO, 20 kHz H-bridge mode, MCP compatibility shim, or
hardware worker. Keep the rover lifted and motor power isolated until the
separate physical-acceptance work is approved.

Provision the MAVLink KVS resource and IAM policy from the operator
workstation before touching the board. The current base stack must deploy
successfully first, then generate a fresh Cyberbrick bundle:

```sh
: "${TXING_AWS_STACK:?export the selected stack prefix}"
: "${THING_ID:?export the Cyberbrick Thing id}"
just aws::deploy
just aws::cert "$THING_ID"
```

Copy and unpack `<thing-id>-daemon-config.tgz` to
`/root/.config/txing/cyberbrick-daemon/`. Its `mavlink` capability and role
authorize both `<thing-id>-board-video` and `<thing-id>-mavlink`.

In one writable-root window, install the three `cyberbrick-v*` artifacts and
the shared `kvs-master-v*` artifact together:

```sh
export TXING_DEVICE=cyberbrick
root-rw
install -d -m 700 /root/.config/mise/conf.d /root/.local/share/mise
cat >/root/.config/mise/conf.d/txing-cyberbrick-runtime.toml <<'EOF'
[settings]
fetch_remote_versions_cache = "0s"
minimum_release_age = "0s"

[tool_alias]
txing-cyberbrick-daemon = "github:mparkachov/txing"
txing-board-kvs-master = "github:mparkachov/txing"
txing-cyberbrick-mavlink = "github:mparkachov/txing"
txing-cyberbrick-ardupilot = "github:mparkachov/txing"

[tools.txing-cyberbrick-daemon]
version = "latest"
version_prefix = "cyberbrick-v"
asset_pattern = "txing-cyberbrick-daemon-linux-aarch64.tar.gz"
[tools.txing-board-kvs-master]
version = "latest"
version_prefix = "kvs-master-v"
asset_pattern = "txing-board-kvs-master-linux-aarch64.tar.gz"
[tools.txing-cyberbrick-mavlink]
version = "latest"
version_prefix = "cyberbrick-v"
asset_pattern = "txing-cyberbrick-mavlink-linux-aarch64.tar.gz"
[tools.txing-cyberbrick-ardupilot]
version = "latest"
version_prefix = "cyberbrick-v"
asset_pattern = "txing-cyberbrick-ardupilot-linux-aarch64.tar.gz"
EOF

MISE_TRUSTED_CONFIG_PATHS=/root/.config/mise \
  /root/.local/bin/mise install \
    txing-cyberbrick-daemon@latest \
    txing-board-kvs-master@latest \
    txing-cyberbrick-mavlink@latest \
    txing-cyberbrick-ardupilot@latest
```

The ArduPilot archive supplies both the executable and its defaults file;
no source checkout is installed on the board.

Run [Check KVS compatibility](#check-kvs-compatibility) before enabling the
Cyberbrick services.

Install the Cyberbrick OpenRC services from the daemon config bundle. They
order ArduPilot, MAVLink,
daemon, then KVS master. KVS depends on the daemon, not MAVLink directly,
so video/camera faults cannot stop the control transport.

```sh
SERVICE_DIR=/root/.config/txing/cyberbrick-daemon/services
install -m 755 \
  "$SERVICE_DIR/txing-cyberbrick-ardupilot" \
  /etc/init.d/txing-cyberbrick-ardupilot
install -m 755 \
  "$SERVICE_DIR/txing-cyberbrick-mavlink" \
  /etc/init.d/txing-cyberbrick-mavlink
install -m 755 \
  "$SERVICE_DIR/txing-cyberbrick-daemon" \
  /etc/init.d/txing-cyberbrick-daemon
install -m 755 "$SERVICE_DIR/txing-kvs-master" /etc/init.d/txing-cyberbrick-kvs-master
for s in ardupilot mavlink daemon kvs-master; do
  service=txing-cyberbrick-$s
  sh -n "/etc/init.d/$service"
done
```

Enable the complete service set, verify it, then return the root to
read-only:

```sh
for s in ardupilot mavlink daemon kvs-master; do
  rc-update add "txing-cyberbrick-$s" default
  rc-service "txing-cyberbrick-$s" restart
done
rc-status default
for s in ardupilot mavlink daemon kvs-master; do
  rc-service "txing-cyberbrick-$s" status
done
test ! -e /etc/init.d/txing-cyberbrick-hardware-worker
test ! -e /root/.local/share/mise/installs/txing-cyberbrick-hardware-worker
! rc-status default | grep -F txing-cyberbrick-hardware-worker
ss -uanp | grep -F '127.0.0.1:14550'
! ss -uanp | grep -F '0.0.0.0:14550'
grep -F -- '--defaults' /etc/init.d/txing-cyberbrick-ardupilot
grep -Fx 'FS_GCS_TIMEOUT 1' /root/.local/share/mise/installs/txing-cyberbrick-ardupilot/latest/txing-cyberbrick-ardupilot.defaults.parm
grep -Fx 'SERVO1_FUNCTION 73' /root/.local/share/mise/installs/txing-cyberbrick-ardupilot/latest/txing-cyberbrick-ardupilot.defaults.parm
grep -Fx 'SERVO2_FUNCTION 74' /root/.local/share/mise/installs/txing-cyberbrick-ardupilot/latest/txing-cyberbrick-ardupilot.defaults.parm
root-ro
sync
```

Use `ss -a`, not `ss -l`, for this check. ArduPilot initially binds the
`udpin:` endpoint, then connects that UDP socket to the first sender after the
MAVLink service transmits. At that point `ss -lunp` hides the healthy connected
socket. The expected steady state is two loopback `ESTAB` rows: ArduPilot at
`127.0.0.1:14550` and the MAVLink service at an ephemeral local port, each
pointing at the other. Empty ArduPilot and MAVLink stdout logs are normal when
neither process has an error to report.

After reviewing the successful checks, reboot manually. It is deliberately
separate from the copy-paste block.

After reconnecting, repeat the service, local-UDP, defaults, and no-worker
checks. Deploy Office through its normal Cloudflare Pages Git deployment
only after that reboot. Finally, use the AWS IoT console to manually delete
the obsolete `<thing-id>` named `mcp` shadow and clear retained
`txings/<thing-id>/mcp/descriptor` and `txings/<thing-id>/mcp/status`
messages with zero-byte retained publishes. No automated cleanup or
compatibility publication is retained.

### 7. Configure Read-Only Root

The card's `unattended.sh` already applied everything in this section: the
read-only fstab, the tmpfs mounts, the `resolv.conf` handling, and the aliases.
It is kept here as the reference for what that configuration is and why, and for
boards being brought up by hand.

The runtime is compatible with read-only root as long as these paths stay
writable on tmpfs:

- `/tmp`
- `/var/tmp`
- `/var/log`

The native KVS worker keeps the signaling cache in memory and does not depend
on the SDK default `.SignalingCache_v1` file. busybox ntpd keeps no drift file,
so it needs no writable state of its own on a read-only root.

Make `/etc/resolv.conf` point at udhcpc's runtime resolver output before
switching root to read-only. With a regular file on read-only root, udhcpc
cannot refresh resolver configuration after boot and DNS may fail even when
the network is otherwise online:

```sh
echo 'RESOLV_CONF="/run/resolv.conf"' >> /etc/udhcpc/udhcpc.conf
rm -f /etc/resolv.conf
ln -s /run/resolv.conf /etc/resolv.conf
readlink /etc/resolv.conf
rc-service networking restart
getent hosts example.com
```

`setup-disk -m sys` already wrote a UUID-based fstab with the root ext4 at `/`
and the boot FAT at `/boot`. Reuse those two lines rather than reading `blkid`
and retyping UUIDs: device names change with layout, and the specs already in
the file are known to match the disk the board booted from. Set both to `ro` and
add the tmpfs mounts:

```sh
ROOT_SPEC="$(awk '$2 == "/" && $1 !~ /^#/ { print $1; exit }' /etc/fstab)"
BOOT_SPEC="$(awk '$2 == "/boot" && $1 !~ /^#/ { print $1; exit }' /etc/fstab)"
test -n "$ROOT_SPEC" || echo "no / entry in /etc/fstab"
test -n "$BOOT_SPEC" || echo "no /boot entry in /etc/fstab"
printf 'root=%s\nboot=%s\n' "$ROOT_SPEC" "$BOOT_SPEC"

cp /etc/fstab /etc/fstab.before-ro
cat >/etc/fstab <<EOF
${ROOT_SPEC}  /      ext4  ro,noatime  0 1
${BOOT_SPEC}  /boot  vfat  ro,noatime  0 2
tmpfs  /tmp             tmpfs  nosuid,nodev,mode=1777,size=32M      0 0
tmpfs  /var/tmp         tmpfs  nosuid,nodev,exec,mode=1777,size=96M 0 0
tmpfs  /var/log         tmpfs  nosuid,nodev,mode=0755,size=16M      0 0
EOF
cat /etc/fstab
```

This is the same derivation `unattended.sh` performs, so a board provisioned by
the card and one sealed by hand end up with byte-identical fstabs. Check the
printed `root=` and `boot=` are both `UUID=`-prefixed before continuing: an empty
one means the fstab was not written by `setup-disk` and the new file would mount
nothing.

The RPi firmware reads `config.txt`/`cmdline.txt` from the FAT before Linux
mounts it, so a read-only `/boot` does not affect boot; `root-rw` remounts it
writable for later overlay or kernel changes.

Useful shell aliases:

```sh
cat >> /root/.profile <<'EOF'
alias root-rw='mount -o remount,rw /; mount -o remount,rw /boot; umount /var/tmp 2>/dev/null; umount /tmp 2>/dev/null'
alias root-ro='rm -rf /var/tmp/* /tmp/* ; sync; mount -o remount,ro /boot ; mount -o remount,ro / ; mount /tmp ; mount /var/tmp'
EOF
```

Operational rules:

- do apk installs, `mise` installs/updates, daemon config changes, and
  OpenRC init script changes while root is writable
- switch back to read-only only after runtime binaries, native workers, and
  config files are in place
- the services run as root with `HOME=/root`
- AWS-backed services depend on net and wait for clock synchronization so TLS
  validation does not race NTP
- Unit's hardware worker neutralizes motors internally; supervise-daemon restart
  latency is supervision only, not the motion-control safety layer
- ArduPilot storage, terrain, and logs are under `/var/tmp/txing-cyberbrick-ardupilot/`
  and `/var/log/txing-cyberbrick-ardupilot/`. Both are tmpfs-backed, so content
  from a previous boot does not survive; persistent ArduPilot state is out of
  scope.

### 8. Final Reboot Check

Seal the root, then reboot manually once you are ready to begin the
post-reboot checks:

```sh
root-ro
```

The following generic check is for Unit. TBot and Cyberbrick operators use the
post-reboot checks in their respective runtime sections instead.

After reconnecting to a Unit board:

```sh
INSTALLS=/root/.local/share/mise/installs

mount | grep ' / '
rc-status default
for s in udev udev-trigger udev-settle; do
  rc-update show sysinit | grep -qxF "$s" || {
    echo "$s is not enabled in sysinit" >&2
    exit 1
  }
  rc-service "$s" status
done
UDEV_DEVICE_COUNT="$(udevadm info --export-db | grep -c '^P:')"
echo "udev database entries: $UDEV_DEVICE_COUNT"
test "$UDEV_DEVICE_COUNT" -ge 100 || {
  echo 'udev database is not populated; rerun udev-trigger' >&2
  exit 1
}
for s in hardware-worker daemon kvs-master; do
  rc-service txing-${TXING_DEVICE}-$s status
done
for s in hardware-worker daemon kvs-master; do
  echo "== $s"
  tail -n 160 /var/log/txing-${TXING_DEVICE}-$s.log
done
/root/.local/bin/mise list
for b in daemon hardware-worker; do
  "$INSTALLS/txing-${TXING_DEVICE}-$b/latest/txing-${TXING_DEVICE}-$b" --version
done
"$INSTALLS/txing-board-kvs-master/latest/txing-board-kvs-master" --version
readlink /etc/resolv.conf
getent hosts example.com
```

Expected:

- root filesystem is read-only
- `/etc/resolv.conf` points at `/run/resolv.conf` and DNS resolves through
  udhcpc
- the daemon and KVS master start under OpenRC and stay up without a source
  checkout and without network access to GitHub; the KVS master also autostarts
  and completes signaling but stays up only with a camera attached
- the selected device's hardware worker is enabled and owns its motor hardware
- the daemon has a stable PID, the bound bridge socket and fresh retained
  board/video and profile-specific control state. Its local stdout/stderr can
  be quiet; verify actual log delivery instead of assuming CloudWatch receives
  operational events
- `udev`, `udev-trigger`, and `udev-settle` are each enabled in `sysinit`,
  report `started`, and have a populated database after the reboot; this is
  required for libcamera to enumerate the camera on a cold boot rather than
  only in the session where the modules were loaded by hand

With a camera attached, confirm the full video path end to end:

```sh
KVS="/root/.local/share/mise/installs/txing-board-kvs-master/latest/txing-board-kvs-master"

rc-service txing-${TXING_DEVICE}-kvs-master stop
"$KVS" --camera-probe
rc-service txing-${TXING_DEVICE}-kvs-master start
grep -E 'TXING_KVS_READY|TXING_KVS_ERROR' /var/log/txing-${TXING_DEVICE}-kvs-master.log
```

`--camera-probe` is capture-only: it exercises camera enumeration, capture,
and H.264 encoding without opening a KVS session, which separates camera
faults from AWS faults. Under the service, `TXING_KVS_READY` is emitted on the
first encoded keyframe and is the same event that reports `READY` over the
bridge and raises the `video` capability; REDCON reaches `1` shortly after.
Do not treat the generic service checks as a video pass: this section is
complete only when the direct probe prints `TXING_KVS_CAMERA_PROBE_OK` and the
restarted service logs `TXING_KVS_READY`.

Motor movement on both PWM channels is the remaining first bring-up
confirmation. Record deviations as milestone findings instead of patching
around them.

## Troubleshooting

### Camera Does Not Enumerate

The KVS master reports `configured camera index is not available` whenever the
requested camera index is not below the enumerated camera count. With the
default index `0` this means libcamera enumerated **no** cameras, and it is
the single error for every distinct cause below. `ldd` linkage checks and
`--version` all pass in each case, so work down the pipeline in order:

```sh
ls /dev/video* /dev/media*
for d in /sys/class/video4linux/*; do echo "$(basename $d) -> $(cat $d/name)"; done
ls /usr/lib/libcamera/ipa/ | grep rpi
ls /usr/share/libcamera/ipa/rpi/vc4/ | head
rc-status sysinit | grep -i udev
udevadm info --export-db | grep -c '^P:'
LIBCAMERA_LOG_LEVELS=*:DEBUG \
  "/root/.local/share/mise/installs/txing-board-kvs-master/latest/txing-board-kvs-master" \
  --camera-probe 2>&1 | tail -40
```

| Symptom | Cause | Fix |
| --- | --- | --- |
| No sensor in `dmesg`, no `unicam-image` node | camera is not configured or detected | confirm `usercfg.txt` is included, enable `camera_auto_detect=1`, then use the connected camera's explicit overlay if needed ([step 5](#5-enable-pwm-overlay-and-camera)) |
| `unicam-image` at any number, no `/dev/video11` | `bcm2835-codec` not loaded or board lacks the required encoder | add to `/etc/modules`; a board without `bcm2835-codec-encode` at `video11` is not supported by the current KVS worker |
| Unicam and codec media controllers, no ISP media controller | `bcm2835-isp` not loaded | add to `/etc/modules` ([step 5](#5-enable-pwm-overlay-and-camera)) |
| No `ipa_rpi_vc4.so`, no `vc4/` tuning dir | `libcamera-raspberrypi` missing | the current card's package baseline was not applied; reprovision from a current card |
| All of the above present, no udev services in `sysinit` | no udev daemon, or a daemon with an empty database | confirm the package baseline, then complete [step 2a](#2a-enable-udev) |

**Do not test udev with `ls -d /run/udev`.** It is a false negative: the
directory exists as soon as `udevd` starts, and `rc-service udev status` reports
`started`, while the *database* stays empty until `udev-trigger` replays the
existing devices as uevents. libcamera reads the database, so in that state it
enumerates zero cameras on a board where every check above passes and udev
looks healthy. This is why [Enable Udev](#2a-enable-udev) starts `udev-trigger`
as well as `udev`, and why all three services belong in `sysinit`. The two
checks that do not lie are the runlevel listing — `udev`, `udev-trigger`, and
`udev-settle` all `started` — and the device count from
`udevadm info --export-db`, which is zero or near-zero on an untriggered
database and in the hundreds on a populated one. `rc-service udev-trigger start`
repopulates it immediately, and its `Populating /dev with existing devices
through uevents` line is the fix taking effect.

The debug trace is decisive. `Unable to acquire a Unicam instance` from
`rpi/vc4` means the pipeline handler ran but matched no Unicam media device —
either the sensor/overlay or ISP/tuning pieces are missing, or the enumerator
is empty because udev never populated its database. libcamera may also probe
other pipeline handlers; treat their decline messages as diagnostic noise. The
supported-path test is a successful `--camera-probe`, not a particular
Raspberry Pi model's handler message.

Confirm the media device layer independently of libcamera with `media-ctl`,
which reads the devices directly and does not use udev:

```sh
for m in /dev/media*; do echo "== $m"; media-ctl -d $m -p | head -8; done
```

A healthy supported board shows a `unicam` media controller plus codec and ISP
media controllers. Their device numbers and count vary by board and kernel. If
`media-ctl` shows a working `unicam` while libcamera still enumerates nothing,
the fault is in libcamera's enumeration (`udev` or `libcamera-raspberrypi`),
not in the kernel or the sensor.

### KVS Worker Stops During Initialization

On MAVLink-capable boards, video and control initialize independently but
share the SDK's process-wide SRTP, SCTP, and thread-pool runtime. Shared KVS
master releases before `0.18.2` can race those initializations and report
`initKvsWebRtc(): ... 0x5b000005` (`STATUS_SRTP_INIT_FAILED`). A video-session
construction failure can then abort with `terminate called without an active
exception` because its control thread was not joined. After OpenRC exhausts
its respawn limit, the service is stopped while the last video and MAVLink
shadows still say `starting`.

Check the worker itself; `video.descriptor.serverVersion` identifies the daemon
and does not identify the shared KVS binary:

```sh
rc-service txing-${TXING_DEVICE}-kvs-master status
tail -n 100 /var/log/txing-${TXING_DEVICE}-kvs-master.log
/root/.local/share/mise/installs/txing-board-kvs-master/latest/txing-board-kvs-master --version
```

Publish `kvs-master-v0.18.2` or later and follow the device's complete
[maintenance procedure](#maintenance). The worker now initializes the SDK
once, holds it until process exit, and joins its control thread on every
startup exception. Restarting the old binary alone does not remove the race.

### Video Never Reaches READY

If the KVS master logs repeated `GetWorkerConfig failed: ... connect failed`
against the bridge socket, the worker cannot reach the daemon and never gets
as far as the camera. The daemon binds the bridge socket at startup and only
when `video` is in `TXING_DAEMON_CAPABILITIES`:

```sh
grep -E 'CAPABILITIES|SOCKET_PATH' "/root/.config/txing/${TXING_DEVICE}-daemon/daemon.env"
ls -l /run/txing-${TXING_DEVICE}-daemon/ /run/txing-${TXING_DEVICE}-hardware-worker/
pid=$(pgrep -f "txing-${TXING_DEVICE}-daemon" | head -1)
tr '\0' '\n' < /proc/$pid/environ | grep SOCKET_PATH
```

An empty `/run/txing-<device>-daemon/` with a healthy daemon means `video`
is absent from the capability list, or the daemon bound a path other than the
one the KVS service dials. The same applies to the hardware worker: a daemon
logging `connect to hardware worker: context deadline exceeded` against a
bound worker socket means the two resolved different paths.

`daemon.env` deliberately does **not** set `TXING_BOARD_VIDEO_BRIDGE_SOCKET_PATH`
or `TXING_HARDWARE_WORKER_SOCKET_PATH`. Every binary compiles device-correct
defaults and falls back to them when unset, so sockets follow the installed
binaries. A `SOCKET_PATH` line in a board's `daemon.env` is therefore a
red flag: it usually means the file was generated before this default was
adopted, or was hand-edited. Remove the line and restart rather than
compensating elsewhere — in particular, do not pin these paths with `export`
in the OpenRC `start_pre()` blocks, which reintroduces by hand exactly the
per-device coupling the defaults remove.

The `/proc/<pid>/environ` read is the authoritative check: it shows what the
running daemon resolved, including anything an init script exported, rather
than what a config file claims.

Both failure modes can be quiet. The daemon's local file captures process
stdout/stderr, but the current Go runtime does not wire its CloudWatch helpers
into startup. An empty `/var/log/txing-<device>-daemon.log` proves neither
successful cloud logging nor absence of a runtime problem. Check actual PIDs,
sockets, retained state and worker output.

For an unreachable TBot that loses its tmpfs logs on power cycling, use the
[persistent outage-capture procedure](../tbot-outage-capture.md). It covers
normal wake/SSH recovery, a writable-root diagnostic window, existing system
and service logs on storage, a Mac-side copy, startup order and evidence
retrieval after reboot.

For #171's captured Wi-Fi SDIO DMA fault, see the
[diagnosis and bounded mitigation](../tbot-wifi-outage.md). It includes
read-only SSH capture and an operator-run 25 MHz clock trial with verification
and restoration; neither the trial nor the candidate PIO bypass is a verified
TBot fix.
The operator closed #171 after confirming a later battery power loss and
REDCON 4 transition. Battery hardware follow-up is handled in another system;
the linked record preserves the earlier kernel and trial evidence.

### Restart Order

Unit service restarts have a required order, dependencies first:

```sh
rc-service txing-${TXING_DEVICE}-hardware-worker restart
rc-service txing-${TXING_DEVICE}-daemon restart
rc-service txing-${TXING_DEVICE}-kvs-master restart
```

**Restarting the daemon always requires restarting the KVS master after it.**
A daemon restart resets its video state to `starting` and recreates the bridge
socket, but the KVS master emits `READY` only once per session, latched on the
first encoded keyframe. It keeps streaming to AWS while the daemon believes
video never came up, so the `video` capability stays false, REDCON falls back
to `2`, and MCP reports the WebRTC data channel as unavailable. State reporting
over the bridge is best-effort and logs nothing when it fails, so the only
symptom is video silently never becoming ready.

Restarting the Unit hardware worker or the KVS master alone is safe and needs
no daemon restart: the daemon dials the worker per request and does not cache
failed connections. *Upgrading* one of them alone is not safe; see
[Maintenance](#maintenance).

TBot restarts ArduPilot, MAVLink, daemon, and KVS in ownership order. Do not
substitute a hardware-worker restart, even if an obsolete executable remains
on disk:

```sh
rc-service txing-tbot-ardupilot restart
rc-service txing-tbot-mavlink restart
rc-service txing-tbot-daemon restart
rc-service txing-tbot-kvs-master restart
```

## Maintenance

Board update during a writable-root maintenance window. Publish a new
immutable `<device>-vX.Y.Z` release for changed device-specific binaries and a
`kvs-master-vX.Y.Z` release for KVS changes first.

For Unit, upgrade the daemon, hardware worker, and KVS master together in one
window, as the `mise upgrade` below does. They speak the device-independent
`txing.board.*` gRPC packages to each other over local sockets, and those
contracts move as a set. A partial upgrade that leaves one binary on an older
release is the worst failure mode this board has: the mismatched pair never
connects, so **video stays down and motion control stops responding with no
local error**. The KVS master retries a bridge that never answers and the
daemon reports the failure to CloudWatch rather than the console, so `rc-status`
shows every service running and the board looks healthy from the console while
being useless. If video or control is missing after an upgrade, record all
three `--version` outputs before investigating anything else. Their versions
can differ because the shared KVS master has its own release stream.

Run `apk upgrade` and `mise upgrade` in the same maintenance window after
checking that the KVS release was built for the target Alpine branch. Keep
device repositories on their configured stable branch until a coordinated
branch upgrade. Check the release notes using the same preflight as a
[fresh install](#1-create-the-card-and-sys-install). A release tag's version
orders it within the Txing release stream, while the Alpine version in its
notes identifies the OS branch it was built against.

Check both release streams before installing so the required runtime protocol
updates are present:

```sh
gh release list --limit 5 | grep "^${TXING_DEVICE}-v"
gh release list --limit 20 | grep '^kvs-master-v'
```

`libstdc++.so.6` or `libgcc_s.so.1` among the missing libraries means something
else: those sonames are stable across Alpine branches, so their absence means
the card's package baseline was not applied, not a release mismatch.

```sh
INSTALLS=/root/.local/share/mise/installs
DAEMON="$INSTALLS/txing-${TXING_DEVICE}-daemon/latest/txing-${TXING_DEVICE}-daemon"
KVS="$INSTALLS/txing-board-kvs-master/latest/txing-board-kvs-master"
WORKER="$INSTALLS/txing-${TXING_DEVICE}-hardware-worker/latest/txing-${TXING_DEVICE}-hardware-worker"

root-rw
apk update
apk upgrade
MISE_TRUSTED_CONFIG_PATHS=/root/.config/mise \
  /root/.local/bin/mise upgrade \
    txing-${TXING_DEVICE}-daemon \
    txing-board-kvs-master \
    txing-${TXING_DEVICE}-hardware-worker
"$DAEMON" --version
"$KVS" --version
"$WORKER" --version
ldd "$DAEMON"
ldd "$WORKER"
sync
```

Repeat [Check KVS compatibility](#check-kvs-compatibility) before rebooting.

TBot upgrades its device release and shared KVS release as one maintenance
set. Do not perform a component-only TBot upgrade or reintroduce the hardware
worker. OpenRC scripts are configuration-bundle files, not mise assets: when a
TBot release changes one, install the matching script from that release's
checked-out source (or the administratively staged service catalog) before
restarting it. Do not run `aws::cert` merely to refresh a script; that command
creates a new device certificate.

```sh
root-rw
apk update
apk upgrade
MISE_TRUSTED_CONFIG_PATHS=/root/.config/mise \
  /root/.local/bin/mise upgrade \
    txing-tbot-daemon \
    txing-board-kvs-master \
    txing-tbot-mavlink \
    txing-tbot-ardupilot
```

Compare the selected versions in `/root/.local/bin/mise list` with the
published releases. If `mise upgrade` reports everything up to date but the
selected KVS version is older, check the two `0s` settings above and run
`/root/.local/bin/mise cache clear`. If the release list still lags, verify the
ARM64 assets and Alpine compatibility on GitHub. Set `TBOT_VERSION` and
`KVS_VERSION` to the verified numeric versions without the tag prefixes.
Install the complete set in the same maintenance window.

```sh
MISE_TRUSTED_CONFIG_PATHS=/root/.config/mise \
  /root/.local/bin/mise install \
    "txing-tbot-daemon@${TBOT_VERSION:?set the verified TBot version}" \
    "txing-board-kvs-master@${KVS_VERSION:?set the verified KVS version}" \
    "txing-tbot-mavlink@$TBOT_VERSION" \
    "txing-tbot-ardupilot@$TBOT_VERSION"
```

Verify the binaries at the OpenRC `latest` paths against the published
archives before restarting. An older installation can remain listed.

Run [Check KVS compatibility](#check-kvs-compatibility). The TBot ArduPilot
service uses `/var/tmp` for its working directory and storage. The mount
can stay busy when `root-rw` tries to unmount it. Preserve that mount and
its contents. The stock `root-ro` alias clears both temporary directories,
so skip that alias during a live TBot upgrade.

Restore any missing temporary mounts from the board's `fstab` before
restarting the services. Check the kernel and boot files after package
updates, then remount the card read-only.

```sh
(
  set -e
  for path in /tmp /var/tmp; do
    if ! awk -v p="$path" '$2 == p { found=1 } END { exit !found }' /proc/mounts; then
      mount "$path"
    fi
    awk -v p="$path" '$2 == p && $3 == "tmpfs" { ok=1 } END { exit !ok }' /proc/mounts
  done
  for s in ardupilot mavlink daemon kvs-master; do
    rc-service "txing-tbot-$s" restart
  done
  sync
  mount -o remount,ro /boot
  mount -o remount,ro /
  awk '$2 == "/" || $2 == "/boot" || $2 == "/tmp" || $2 == "/var/tmp" { print $2,$3,$4 }' /proc/mounts
)
```

Confirm `/` and `/boot` are read-only and both temporary filesystems are
writable before returning to service.

Cyberbrick upgrades its device release and shared KVS release as one maintenance
set. Do not perform a component-only Cyberbrick upgrade:

```sh
root-rw
apk update
apk upgrade
MISE_TRUSTED_CONFIG_PATHS=/root/.config/mise \
  /root/.local/bin/mise upgrade \
    txing-cyberbrick-daemon \
    txing-board-kvs-master \
    txing-cyberbrick-mavlink \
    txing-cyberbrick-ardupilot
```

Run [Check KVS compatibility](#check-kvs-compatibility), then restart the
services in order:

```sh
for s in ardupilot mavlink daemon kvs-master; do
  rc-service "txing-cyberbrick-$s" restart
done
root-ro
```

After reviewing the service restart results, reboot manually.

The board never clones or patches ArduPilot. If upstream `master` or a tracked
patch breaks the checkout, build, or release job, publish a later Cyberbrick
release and repeat this complete manual upgrade.

Confirm the three binaries speak the current gRPC contracts before rebooting.
Version numbers alone cannot show this: a board can carry matching versions and
still run the superseded per-device packages if it was imaged from an old
release. The package names are embedded in each binary, so `strings` answers it
directly:

```sh
for b in daemon hardware-worker; do
  printf '%s: ' "$b"
  strings "/root/.local/share/mise/installs/txing-${TXING_DEVICE}-$b/latest/txing-${TXING_DEVICE}-$b" \
    | grep -oE 'txing\.(board|unit|cyberbrick)\.(board_video|hardware)\.v1' \
    | sort -u | tr '\n' ' '
  echo
done
printf 'kvs-master: '
strings "/root/.local/share/mise/installs/txing-board-kvs-master/latest/txing-board-kvs-master" \
  | grep -oE 'txing\.(board|unit|cyberbrick)\.(board_video|hardware)\.v1' \
  | sort -u | tr '\n' ' '
echo
```

Expect `txing.board.board_video.v1` and `txing.board.hardware.v1` from the
daemon, `txing.board.board_video.v1` from the KVS master, and
`txing.board.hardware.v1` from the hardware worker. Any `txing.unit.*` or
`txing.cyberbrick.*` result means that binary predates the unified protocol and
cannot talk to the others; reinstall from a current release before rebooting.

If `apk upgrade` updated the kernel (`linux-rpi`) or the Raspberry Pi boot
firmware, sync the refreshed boot files from the kernel package onto the boot
FAT partition per Alpine's Raspberry Pi sys-install guidance before
rebooting; the Pi firmware only reads the FAT partition.

A stable-branch or libcamera SONAME change requires a coordinated rollout.
Bump and publish the shared KVS release after the current stable build and
smoke checks pass. Confirm the release notes name the target branch, then move
the device apk repositories and run the coupled `apk upgrade` and `mise upgrade`
above. Verify the running kernel and its installed modules after the reboot.

## Local Development

Daemon and native board component commands:

```sh
export TXING_DEVICE=tbot            # or: unit, cyberbrick

just ${TXING_DEVICE}::board::test
just ${TXING_DEVICE}::board::run
just ${TXING_DEVICE}::board::daemon-build-alpine
just ${TXING_DEVICE}::board::alpine-build
just ${TXING_DEVICE}::board::alpine-smoke
just common::board::kvs-test-native
just common::board::kvs-build-alpine
just unit::board::hardware-test-native
just unit::board::hardware-build-alpine
just tbot::board::mavlink-build-alpine
just cyberbrick::board::mavlink-build-alpine
```

The local daemon uses
`${TXING_DAEMON_CONFIG_DIR:-${XDG_CONFIG_HOME:-$HOME/.config}/txing/${TXING_DEVICE}-daemon}`.
Provision that directory with `just aws::cert "$THING_ID"` only when AWS
resource changes are intended.

The `*-build-alpine`, `alpine-build`, and `alpine-smoke` recipes use Apple
Container to run native `linux/arm64` guests. The local board and ArduPilot
recipes refresh `alpine:latest`, resolve its ARM64 manifest digest, and log the
stable Alpine version. The full board build records the image in `metadata.json`
under `devices/common/board/target/alpine-build-<device>/`. The smoke recipe
uses the recorded image.

The build checks the linkage of the static daemon and Unit hardware worker or
MAVLink service, and the musl-dynamic KVS master against the SONAMEs in its
installed libcamera package. The smoke recipe runs the static pair on both
Debian Trixie and Alpine, and the KVS master on Alpine. The release workflows
apply the same checks using Docker and pass their resolved image from build to
smoke.
## References

- [Board video bridge contract](../contracts/board-video-bridge.md)
- [Hardware worker contract](../contracts/unit-hardware-worker.md)
- [Unit device contracts](../contracts/unit-device-contracts.md)
- [Board operating-system baseline](#operating-system-baseline)
- [Board (Debian, frozen)](./board-debian-frozen.md)
- [Release artifacts](../artifacts.md)
- [Installation](../installation.md)
- [Development](../development.md)
