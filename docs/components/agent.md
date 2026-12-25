# Agent

The agent is the AI counterpart of Office. It receives telemetry and encoded
video and exposes authorized actions to an interchangeable operator. The
current operator forwards MAVLink to QGroundControl and counts video frames.
One C++ runtime runs on macOS and Linux ARM64 Lambda MicroVMs. TBot and
virtual quad support observation and explicit manual MAVLink control.
Cloud operation can start automatically when a device is ready and the operator
has enabled launches.

The current implementation provides observation, manual control, and fixed
Office chat replies on cloud runs. Model
inference, video decoding and autonomous motion are outside its scope.

## Runtime responsibilities

| Responsibility | Owns |
| --- | --- |
| Device session | Registered device profile, independent WebRTC connections, telemetry and video delivery, and the board control lease |
| Operator behavior | Observations and actions for the manual QGroundControl operator |
| Hosting | Local startup or MicroVM lifecycle, credentials, execution authorization, and diagnostics |

The `txing-agent` process links the pinned AWS KVS WebRTC C SDK directly. It
initializes the SDK once and shares that lifetime across both sessions.
Keep one C++ runtime for macOS and Linux ARM64 and one C++ controller. Build
and publish through CMake, Just and minimal POSIX shell. The existing Go
witness handles independent stop-only repair. [Lambda language boundary](../aws-lambda-boundary.md)

The runtime uses the AWS SDK for C++ for API calls and static or refreshable
credentials. It adapts those credentials to the KVS provider in process. The
SDK handles signaling, while the application manages device lifecycle and
bounded peer recovery. HTTP/WebSocket support uses libwebsockets.

Transport receives explicit channel, region, media/data role, and data-channel
label. It neither derives TBot names nor parses MAVLink nor manages cloud runs.
Diagnostics retain SDK errors and operation context while excluding secrets.
Native transport diagnostics sample SDK ICE packet/byte/consent counters and
adapter counts of successful SDK sends and receive callbacks every five seconds
while connected, and once before teardown. Numeric sample time and the generated
peer identity correlate with board logs. Samples omit addresses, labels, peer
payloads and authentication material.

### Operator interface

The operator receives telemetry, encoded video, connection changes, and control
loss. It can request control, send MAVLink, and release control. Video includes
codec, presentation timestamp, and local receipt time. Timestamps retain their
respective clock meanings and do not imply cross-stream synchronization.

Operator callbacks run outside the SDK callback. Video has its own bounded
queue of four frames and eight MiB. It drops the oldest frame on overload and
rejects frames larger than two MiB. Telemetry and connection/control events
have separate bounded queues. The manual operator counts and discards video
at the operator boundary, and the test operator consumes both streams and
issues an authorized action through the same interface.

### Profiles and lifecycle

The agent resolves the registered AWS IoT Thing type before opening sessions.
Its compiled TBot profile uses the channel templates and activation rules in
the device manifest.

- `<thing-id>-mavlink`: ordered reliable data channel `txing.mavlink.v1`,
  active at born REDCON 2 or 1.
- `<thing-id>-board-video`: receive-only video, active at born REDCON 1.
- REDCON 3/4, device death, or expired execution authorization initiates shutdown.

The virtual-quad profile starts its observer and opens MAVLink at REDCON 2 when
the Sparkplug projection matches the current simulation session and readiness
watermark. It keeps the same run and opens video at REDCON 1. Readiness loss,
readiness expiry or a new simulation session closes both peers. Native operation
and cloud attachment support `--control` for both profiles. Virtual quad grants
flight control at REDCON 1. The simulator owns flight readiness, lease
arbitration and session deadlines. [Virtual quadcopter architecture](../virtual-quadcopter-architecture.md#agent-observation)

Unsupported registered types fail before session creation. A name prefix alone
does not establish support. Rig and witness remain lifecycle authorities.

The agent polls lifecycle every two seconds and stops after fifteen seconds
without authoritative verification. Video and MAVLink recover independently.
Returning from REDCON 1 to 2 closes video and retains the MAVLink peer.
On virtual quad, the agent releases its control lease at that transition.
Fifteen seconds without a valid
MAVLink telemetry frame triggers bounded peer recovery. The runtime measures
receipt per peer generation, releases authority and fences queued sends before
retiring the peer. Healthy video continues and control requires a fresh request.

The session also maintains a passive discovery snapshot for the current peer.
It accepts only common-dialect messages with a valid MAVLink checksum and
selects identity from an autopilot-component heartbeat. The heartbeat reports
vehicle type and autopilot; `AUTOPILOT_VERSION` separately reports its
capability bits when observed. The snapshot lists observed message IDs and
the pinned dialect's field names and types, with source and monotonic receipt
times. A dialect field definition does not assert that a command or mission
is supported, and absent capability advertisements remain unknown. A heartbeat
at least fifteen seconds old makes the vehicle unavailable. Peer retirement,
identity change and session shutdown clear the snapshot, and retired callbacks
cannot repopulate it. This internal snapshot does not itself enable chat tools
or send any MAVLink traffic.

The native lookup interface can inspect typed fields from those observations.
It applies a two-second position window and a 2.5-second heartbeat window to
virtual quad, and leaves TBot position unavailable until its reporting cadence
is qualified. Available latitude and longitude evidence includes both the raw
MAVLink integer and its conversion to degrees. Parameter lookups require a
separate conversation grant. They
request a free lease without takeover and release the lease after the lookup;
they do not share an existing manual-control lease. The only parameter-tool
uplinks are `PARAM_REQUEST_LIST` and `PARAM_REQUEST_READ`. A download is bounded
and reports partial or inconsistent inventories; searches reuse the current
peer's completed name inventory, while named reads request a new value. The
agent matches replies to the selected system, component and parameter, and
discards evidence after peer or vehicle identity replacement. MAVLink does not
attach a transaction ID to a parameter response, so matching also relies on
the response arriving after the request. Integer decoding uses a reported,
unambiguous bytewise or C-cast capability. When neither is advertised, a live
ArduPilot heartbeat permits the documented C-cast compatibility fallback,
marked `c_cast_ardupilot` in the evidence. Conflicting flags or an unidentified
autopilot leave the encoding unknown. [MAVLink parameter implementations](https://mavlink.io/en/services/parameter.html#implementations)
The returned values carry their source and receipt time. The existing lease
release behavior still applies: the board requests neutral, Hold and disarm,
while virtual quad starts landing on authority loss. [Board lease contract](../contracts/board-mavlink.md#office-operation-and-safety-semantics) · [Virtual quad operation](../../devices/virtual-quad/README.md)

### Control authority

Follow the [board MAVLink contract](../contracts/board-mavlink.md).
Observation is the default. Explicit manual control requests a free lease with
`takeover=false`. A busy owner keeps its lease. After grant, the operator
can forward the full MAVLink protocol, including pre-arm parameter traffic.

The operator session keeps the lease across arm and disarm. The agent releases
on client inactivity, disconnect, WebRTC loss, lease loss, lifecycle shutdown
or process exit. It attempts graceful release when the connection is usable.
If the link is lost, the device's five-second lease expires. A fresh explicit
request is required for another grant.

The agent validates framing and forwards complete MAVLink 2 frames byte for
byte, including signatures and unfamiliar message types.

## Native operation

### Prerequisites

On macOS install the Xcode command line tools, Just, Git, CMake, curl and these
Homebrew formulas manually:

```sh
brew install cmake just openssl@3 libwebsockets srtp libusrsctp log4cplus
```

Linux ARM64 builds use the same application source and require C/C++17 compilers,
CMake 3.24+, Git, curl, OpenSSL, zlib, libcurl, libwebsockets, libsrtp2,
libusrsctp, log4cplus, and their development headers. The production Linux ARM64 artifact is built through the release workflow below.

```sh
just agent::build
just agent::test
just agent::run <registered-device-id> --region eu-central-1
```

The foreground run observes and logs. Ctrl-C or SIGTERM releases authority and
closes both sessions. The agent binds `127.0.0.1:14551` and sends telemetry to
QGroundControl at `127.0.0.1:14550` immediately, even before QGC sends anything.

### Local QGroundControl

In QGroundControl **Application Settings → Comm Links**, use one UDP link with
local/listening port **14550** and remote host **127.0.0.1:14551**. If configuring
that link manually, disable the duplicate UDP auto-connect link. Keep heartbeat
emission enabled under Telemetry/MAVLink settings. [QGC Comm Links](https://docs.qgroundcontrol.com/master/en/qgc-user-guide/settings_view/comm_links.html) ·
[QGC Telemetry settings](https://docs.qgroundcontrol.com/master/en/qgc-user-guide/settings_view/telemetry.html)

```sh
# View telemetry without control.
just agent::run <registered-device-id> --region eu-central-1

# Explicit full MAVLink control, including parameter retrieval/configuration.
just agent::run <registered-device-id> --control --region eu-central-1

# Different agent listener; change QGC's remote host to 127.0.0.1:15551.
just agent::run <registered-device-id> 15551 --control --region eu-central-1

# Different QGC listening port as well; configure its local port to 15550.
just agent::run <registered-device-id> 15551 --qgc-port 15550 --region eu-central-1
```

The configured loopback QGC source port establishes presence and sends uplink.
Initial valid MAVLink 1 heartbeats establish presence locally. The board channel
uses MAVLink 2, and telemetry initiates QGC negotiation. Each UDP datagram must
contain complete frames. The flight controller validates MAVLink 2 CRCs and
signatures.

`--control` makes one `takeover=false` lease attempt after client presence and
telemetry readiness. The agent drops pre-grant traffic, and QGC can retry
after the grant. A busy Office or other peer remains owner. Once granted,
parameter/configuration, arm, disarm and re-arm traffic use that same lease.
Video counters are logged by the operator and QGC displays telemetry.

Control releases after five seconds without valid client traffic, local socket
failure, WebRTC/lease loss, lifecycle shutdown, or process exit. The same
five-second deadline detects link disconnection or QGC exit. Only valid uplink
traffic counts as client activity. Restart with `--control` after a busy, lost
or released attempt.

Ports must be distinct integers from 1 to 65535. If the agent listener is
occupied, stop its other owner or choose another positional port. Diagnostics
include individual connection errors, control changes, observation counts,
rejected datagrams and dropped UDP/enqueue sends. Work is bounded to 32
datagrams per poll, with limits of 16 KiB and 32 complete frames per datagram.
The agent rejects malformed, truncated and excessive datagrams in full.

The native command uses the existing board services and AWS IoT/KVS resources.
End foreground sessions by the [fifty-minute ceiling](#session-duration).

### Virtual-quad passive MCP qualification

This local check qualifies the standalone Luna Responses path for
[#237](https://github.com/mparkachov/txing/issues/237).

#### OpenAI Platform setup

1. In the OpenAI Platform organization selector, choose **Txing**. As an
   organization owner, open the project selector and choose **Create
   project**. Name it `Virtual Quad PoC`. Choose **Global** under **Data and
   Inference Residency** if your data policy allows it. The probe calls the
   global `api.openai.com` endpoint.
   [OpenAI project setup](https://help.openai.com/en/articles/9186755-managing-projects-in-the-api-platform)
2. In Txing's **Settings → Organization → Billing**, set up API billing if
   the organization has no available balance. For prepaid billing, choose
   **Add payment details** and buy the initial credits. Review **Use
   auto-reload** before confirming. In the PoC project's **Limits → Model
   usage**, confirm `gpt-6-luna` is allowed. Luna requires a paid API tier.
   [API billing](https://platform.openai.com/account/billing) ·
   [Prepaid billing setup](https://help.openai.com/en/articles/8264644-setting-up-and-managing-prepaid-api-billing) ·
   [Luna availability](https://developers.openai.com/api/docs/models/gpt-6-luna#rate-limits)
3. In **Settings → Organization → Data controls**, keep input and output
   sharing disabled for the PoC project. For **API call logging**, the
   new-organization default **Enabled per call** works with the probe's
   `store: false`. Standard abuse-monitoring retention can still apply.
   Confirm the project's effective retention settings before sending simulator
   telemetry. Luna receives the full `get_status` result, which may include
   simulated position. The local report contains only the qualification results.
   [Data sharing settings](https://platform.openai.com/settings/organization/data-controls/sharing) ·
   [API data controls](https://developers.openai.com/api/docs/guides/your-data)
4. In **Settings → Organization → Tunnels**, create a tunnel named
   `Virtual Quad Telemetry`. Associate it with the **Txing** Platform
   organization, which also owns the Responses project. Copy the `tunnel_…`
   identifier for `TXING_MCP_TUNNEL_ID`. Creating the tunnel requires Tunnels
   **Read** and **Manage**. If the creation control is missing after you
   verify the organization and permissions, check Secure MCP Tunnel
   availability with OpenAI Support.
   [Tunnel settings](https://platform.openai.com/settings/organization/tunnels) ·
   [Tunnel permissions and associations](https://developers.openai.com/api/docs/guides/secure-mcp-tunnels#permissions-and-access) ·
   [OpenAI Support](https://help.openai.com/en/articles/6614161-how-can-i-contact-support)
5. In **Settings → Organization → API keys**, create a **Restricted** runtime
   key named `Virtual Quad Tunnel Runtime`. Grant Tunnels **Read** and **Use**.
   The signed-in identity creating the key also needs those permissions for
   the tunnel. Save the secret locally for `CONTROL_PLANE_API_KEY`.
   [Runtime API keys](https://platform.openai.com/settings/organization/api-keys) ·
   [Runtime key permissions](https://github.com/openai/tunnel-client/blob/v0.0.23/docs/permissions.md#creating-keys)
6. In the **Virtual Quad PoC** project's **API Keys**, choose **Create new
   secret key**. For this operator-run probe, select **You** as the owner and
   name the key `Virtual Quad Responses Probe`. Choose **Restricted** and
   grant **Write** for **Responses API** (`api.responses.write`). Save this
   separate secret locally for `OPENAI_API_KEY`.
   [Project key setup](https://help.openai.com/en/articles/9186755-managing-projects-in-the-api-platform) ·
   [Responses write scope](https://developers.openai.com/api/docs/guides/terraform/service-accounts#create-a-scoped-api-key)

#### Run the qualification

Build the Linux ARM64 test image with Apple Container. The image contains
`mavlink-mcp` 0.1.4 and `tunnel-client` v0.0.23. Run each attempt in a fresh
container with `--rm`.

```sh
mkdir -p tmp/mcp-telemetry-image
container build --platform linux/arm64 --file agent/tests/mcp_telemetry/Dockerfile \
  --tag txing-mcp-telemetry:237 tmp/mcp-telemetry-image
```

Export `TXING_MCP_TUNNEL_ID` in both terminals. Export the runtime key as
`CONTROL_PLANE_API_KEY` in the tunnel terminal and the project key as
`OPENAI_API_KEY` in the probe terminal. Keep secrets in local credential
storage and out of shell history, image builds, repository files, and shared
output. [Tunnel client release](https://github.com/openai/tunnel-client/releases/tag/v0.0.23) ·
[MAVLink MCP package](https://pypi.org/project/mavlink-mcp/0.1.4/)

Start the fake-backend tunnel in the foreground. The MCP child uses a clean
environment. The container needs outbound HTTPS to OpenAI. Leave tracing off.

```sh
container run --rm -e CONTROL_PLANE_API_KEY \
  -e "CONTROL_PLANE_TUNNEL_ID=$TXING_MCP_TUNNEL_ID" txing-mcp-telemetry:237
```

In the probe terminal, run from the repository root after the tunnel is
ready. The probe requests only `get_status` with automatic approval and
`store: false`. It checks actual tool discovery, execution and agreement
between the tool result and the model's answer. Its report contains verdicts,
timing and token counts when present.

```sh
python3 -B agent/tests/mcp_telemetry/mcp_telemetry_probe.py fake
```

After a passing fake result, stop that tunnel. Start the operator-managed
virtual quad through Office and leave it disarmed in **View only**. Wait for
fresh MAVLink in **Debug → ArduPilot / MAVLink**. Run the existing native
observer with the default ports. Reserve UDP port 14550 for the MCP server.
Keep the agent diagnostics in a private local scratch file.

```sh
umask 077
mkdir -p tmp
just agent::run virtual-quad-1knemq --region eu-central-1 2>tmp/mcp-telemetry-agent.log
```

Restart the tunnel with the simulator backend. Publish UDP 14550 on the Mac's
loopback so the native agent's existing destination reaches the MCP server
inside the container. Keep the MCP server in its default observation mode.

```sh
container run --rm -p 127.0.0.1:14550:14550/udp -e CONTROL_PLANE_API_KEY \
  -e "CONTROL_PLANE_TUNNEL_ID=$TXING_MCP_TUNNEL_ID" txing-mcp-telemetry:237 \
  'env -i PATH=/usr/local/bin:/usr/bin:/bin mavlink-mcp --transport stdio --backend ardupilot --conn udpin:0.0.0.0:14550'
```

Read armed state and flight mode from Office's independent MAVLink peer just
before the probe. Substitute the current values for the examples below.
Immediately after the result, confirm Office still has fresh MAVLink and
the same values and simulator session. Discard the comparison if the source
or either value changed. This checks agreement with a current independent
observer over the turn, without establishing the age of an individual
MCP sample.

```sh
python3 -B agent/tests/mcp_telemetry/mcp_telemetry_probe.py virtual-quad \
  --observer-armed false --observer-mode Stabilize
```

Stop the tunnel and foreground agent. Check every telemetry peer's final SDK
counters for `dcSent=0`, `dcBinarySent=0` and `dcSendFailures=0`. Require a
peer with a captured stop sample and `dcBinaryReceived>0` as evidence that the
observer received MAVLink. The zero-send counters cover both lease requests
and uplink frames from this process. Then stop the simulator in Office.

```sh
rg '^sdk counters stream=telemetry .*phase=stop ' tmp/mcp-telemetry-agent.log
```

Record the tool versions, verdicts, timings, any failures, the independent
comparison, and the zero-send evidence in #237. Retain sanitized results and
remove the scratch log once its evidence is recorded.

#### Native GPT-Live telemetry qualification

For [#238](https://github.com/mparkachov/txing/issues/238), use the same project
and tunnel. Give the project's `OPENAI_API_KEY` **Live API Write** permission
in addition to the Responses permission used for the standalone probe. In the
project's model limits, confirm `gpt-live-1.2` and the selected backend are
allowed. Export
`OPENAI_API_KEY` and `TXING_MCP_TUNNEL_ID` in the agent terminal. The tunnel
container uses its separate runtime key. Keep the project's data settings
verified before sharing simulator telemetry.
[Live session API](https://developers.openai.com/api/reference/resources/live/methods/create) ·
[WebRTC guide](https://developers.openai.com/api/docs/guides/voice-webrtc?api=live)

Build the passive container target for simulator-backed Live tests. This uses
the pinned MCP server and skips its active stream and fence requests on first
use. A synthetic heartbeat check verifies that `get_status` works without
sending UDP messages back to the source.

```sh
mkdir -p tmp/mcp-telemetry-image
cp agent/tests/mcp_telemetry/passive_startup.py \
  agent/tests/mcp_telemetry/passive_backend_smoke.py tmp/mcp-telemetry-image/
container build --platform linux/arm64 --target passive \
  --file agent/tests/mcp_telemetry/Dockerfile \
  --tag txing-mcp-telemetry:238 tmp/mcp-telemetry-image
```

Start the registered virtual quad in observation mode. Use the fake tunnel
above for a synthetic provider check. For a simulator-backed attempt, start
the simulator tunnel with the same UDP mapping and backend arguments and the
`txing-mcp-telemetry:238` image. The native agent supplies telemetry and opens
the Live session in one process.

```sh
umask 077
mkdir -p tmp
just agent::run virtual-quad-1knemq --region eu-central-1 --live-poc telemetry \
  2>tmp/live-poc-agent.log
```

Luna is the default backend. To select Astra for a separate attempt, add
`--live-poc-model astra`. Restart the tunnel container between attempts so the
MCP server starts with fresh state. The agent waits for a verified simulation
and a current MAVLink heartbeat before creating the Live session. It sends
Opus silence and a fixed typed status question. The Live data channel uses a
five-second SCTP heartbeat interval during idle periods. The probe disables session
storage and audio forwarding to Responses and rejects manual control, local
chat, and cloud attachment. The camera check is tracked in #239.

A passing run emits `live-poc outcome=pass`. The probe checks the discovered
tool, a successful `get_status` from the selected backend, and agreement
between the tool status and Live's spoken transcript. If the spoken status
is missing or unclear after Responses completes, the probe prompts Live
once to say the verified armed state and mode. It still requires a matching
transcript. It reports booleans,
elapsed time and usage when supplied. API and MCP errors, a missing or
mismatched answer, and unconfirmed session finalization produce a nonzero
exit. The attempt ends within two minutes and discards results after telemetry
loss or simulator replacement. For failure qualification, stop the tunnel
and stop the simulator in separate attempts. Confirm that each failure is
reported and the probe terminates without a verified answer.
[Live delegation events](https://developers.openai.com/api/docs/guides/live-delegation)

Keep the diagnostic log private. Record the verdict and the same telemetry
shutdown counters used for the standalone check.

```sh
rg 'live-poc outcome=|sdk counters stream=telemetry .*phase=stop ' tmp/live-poc-agent.log
```

Stop the tunnel and simulator after qualification.

#### Headless GPT-Live camera qualification

For [#239](https://github.com/mparkachov/txing/issues/239), use the same passive
tunnel, simulator and project. In Office View only, identify the prominent
stationary landmark nearest the center of the camera view. Choose a short
phrase with at least two words that identifies a visible attribute and object.
Close Office before the positive run and leave the simulator running. Enter
the phrase when `read`
waits for input. The probe uses this phrase locally to corroborate the answer.

```sh
umask 077
mkdir -p tmp
read -r landmark
just agent::run virtual-quad-1knemq --region eu-central-1 --live-poc video \
  --live-poc-landmark "$landmark" 2>tmp/live-poc-video-agent.log
```

The probe waits for a current MAVLink heartbeat and a decodable camera stream.
It negotiates a send-only H.264 track on the same connection as Opus and the
Live event channel. A bounded worker forwards Annex B access units, translates
the 90 kHz source clock, and resumes at an IDR with SPS and PPS after a dropped
frame or a source change. The probe sends the camera feed and encoded silence.
The session instructions ask GPT-Live to initiate a single delegation when the
scene is stable. Live can include sampled frames in that delegation. The
local corroboration phrase stays out of the session request.
[Live video over WebRTC](https://developers.openai.com/api/docs/guides/voice-webrtc?api=live)
· [Visual delegation](https://developers.openai.com/api/docs/guides/live-delegation#add-images-and-visual-context)

The positive verdict requires `reason=verified_visual_status`, `sceneMatches=1`,
`backendStatusMatches=1`, and a close acknowledgement. Luna must describe the
landmark and complete `get_status` in the same delegation. The probe checks
Luna's answer directly against the local landmark and the tool's status. Use
the final telemetry counters to confirm zero upstream sends. The scene check
permits an extra orientation word when the reference omits orientation. If
the scene check fails, the probe can show the backend's short normalized
landmark claim on the local terminal. The captured log records the match result.

Restart the tunnel between attempts. For the camera-withheld comparison, run
the video mode with `--live-poc-withhold-camera` in place of `--live-poc-landmark`
and its phrase. The native camera must still be ready. The probe negotiates the
video track and withholds frames for the entire fresh session. The expected
verdict is `reason=verified_camera_unavailable`, `videoSent=0`,
`cameraUnavailable=1`, and a close acknowledgement.

In separate fresh video attempts, stop the tunnel after
`live-poc visual delegation started` and stop the simulator after
`live-poc camera forwarding active`. The failure verdict must leave the answer
unverified. Camera or telemetry loss, simulator replacement, expiry, and
operator exit stop forwarding and close the attempt. Each attempt is capped at
two minutes. Record the numeric media and telemetry counters, outcome, timing,
and usage where reported. Keep the local log private and retain only sanitized
evidence in the issue.

##### Direct simulator media

Run the [local direct Live check](#local-direct-live-check) from the working
tree before deploying the Lambda candidate.

For [#241](https://github.com/mparkachov/txing/issues/241), use the isolated
[simulator Lambda qualification stack](../../devices/virtual-quad/README.md#qualify-direct-live-media).
The agent connects to its dedicated `-live-signaling` data channel alongside
the existing passive MAVLink observer. The simulator offers H.264 and Opus to
Live. The agent exchanges SDP, uses the Live sideband for events and close,
and supplies `get_status` through the same passive tunnel. The two-minute
attempt is tied to the verified simulator activation. The signaling connection
renews a short sender lease while media is live.
[Live sideband](https://developers.openai.com/api/reference/resources/live/sideband-websocket)

Start the passive MCP tunnel for a fresh attempt and run the headless check
against the qualification Thing with `--live-poc-media direct`.

```sh
umask 077
mkdir -p tmp
read -r landmark
just agent::run virtual-quad-qualification192 --region eu-central-1 --live-poc video \
  --live-poc-media direct --live-poc-landmark "$landmark" 2>tmp/live-poc-direct-agent.log
```

Use the same landmark and tool verification as the relay baseline. Record the
simulator's `videoSent`, `videoKeyframes`, `simulatorLocalIce` and
`simulatorRemoteIce` fields, alongside `media=direct`, `agentVideoFrames=0`,
and the final upstream MAVLink counters. The camera-withheld attempt uses
`--live-poc-withhold-camera` in place of `--live-poc-landmark` and its phrase.
It should report `videoSent=0` and `cameraUnavailable=1`. Keep Office closed
for the positive check. Terminate the tunnel and stop the simulator in separate
attempts. For the signaling-loss check, add `--live-poc-interrupt-signaling`
to the direct landmark command. The probe drops the dedicated signaling peer
as soon as Live delegates, leaving the simulator's sender lease to expire.
Confirm that each failure ends without accepting a status for the lost attempt.
Explicitly select `--live-poc-media relay` for a baseline rerun.

For the [Astra compatibility check](https://github.com/mparkachov/txing/issues/240),
verify Astra project access with synthetic text, then use the same direct
command with `--live-poc-model astra` in a fresh tunnel and Live session. Use
the same isolated simulator configuration, fixed prompt, local landmark
phrase, and read-only `get_status` tool as the Luna run. Before and after the
headless runs, check the scene and MAVLink status in Office View only. The
foreground probe displays the verified armed state and mode on the local
terminal after a successful close, separate from the captured log. Compare
them with Office on the same simulator activation. Record the two results
and any failed attempts as qualification evidence for that scenario.

###### Local direct Live check

Run from the repository root on Apple Silicon with Apple Container active.
Build the local SITL image and Mac test executable from the working tree
before starting the tunnel. Rebuild when changing either runtime.

```sh
just virtual-quad::local-live-build
```

The run recipe starts a disposable simulator from the built image.
The simulator renders and encodes the camera through its usual media worker
and sends H.264 and Opus directly to GPT-Live. The Mac agent's test executable
runs the same Live session exchange, sideband, and Luna delegation. A private
bind mount carries SDP and a passive copy of the simulator's heartbeat. The
agent sends the heartbeat to the same read-only MCP backend over loopback UDP
14560. The recipe removes the simulator and signaling files on exit. This
checks the Live media route from the local container. The isolated Lambda run
qualifies KVS signaling and Lambda network connectivity.

Start a fresh passive tunnel in one terminal with the already built
`txing-mcp-telemetry:238` image and the existing tunnel environment.

```sh
container run --rm -p 127.0.0.1:14560:14550/udp -e CONTROL_PLANE_API_KEY \
  -e "CONTROL_PLANE_TUNNEL_ID=$TXING_MCP_TUNNEL_ID" txing-mcp-telemetry:238 \
  'env -i PATH=/usr/local/bin:/usr/bin:/bin mavlink-mcp --transport stdio --backend ardupilot --conn udpin:0.0.0.0:14550'
```

In the agent terminal with `OPENAI_API_KEY` and `TXING_MCP_TUNNEL_ID` set, run
the camera-withheld check first. Keep Office closed for the visual run.

```sh
just virtual-quad::local-live --withhold-camera
```

Restart the tunnel before the visual attempt and pass the independently
observed landmark phrase in place of `--withhold-camera`, for example
`'orange rectangular'` for the previously corroborated default scene.
Expect `media=direct`, `agentVideoFrames=0`, and `finalized=1` in both runs.
For the camera-withheld run, verify `videoSent=0` and `cameraUnavailable=1`.
For the visual run, verify `videoSent>0`, `sceneMatches=1`, `getStatus=1`,
and `backendStatusMatches=1`.

### Local Office chat

To test the checked-out agent and Office without publishing an agent release,
start the device at REDCON 2 or 1 and run:

```sh
just agent::run <registered-device-id> --region eu-central-1 --local-chat
```

Start Office with `just office::dev`, open the same device at
`http://localhost:5173/`, open **Debug**, and select **Use local agent** in the
Agent panel beside the MAVLink diagnostics.
The selection is available only in the local development server. The local
agent listens for signaling on `127.0.0.1:8765`, accepts only the Office
development origins on port 5173, and uses a fresh local run identity. The
conversation uses the same WebRTC data channel, Cognito access-token validation,
harness, evidence checks, and per-conversation parameter grant as the cloud
agent. It does not publish an agent shadow or claim the cloud run. Device
telemetry and the harness still use AWS, and the local AWS credentials must
have the required device, SSM, Cognito configuration, and harness permissions.
The harness privacy confirmation must be enabled. Local execution is bounded
by the device lifecycle and a 50-minute maximum; Ctrl-C stops it. Parameter
queries are disabled by default, and releasing their lease can stop or land a
vehicle. Switch back to **Use cloud agent** to return to the assigned cloud run.

For a repeatable live check without entering messages in Office, run:

```sh
just agent::conversation-live-test <registered-device-id>
```

The runner starts an isolated local agent and a real WebRTC test peer with an
in-process test identity. It exercises the production conversation, device
session, and configured harness; it does not use or replace Office's Cognito
session. It reports elapsed time, telemetry-message counts, tool counts, and
pass/fail without printing questions, answers, coordinates, parameter names,
or values. Telemetry counts indicate progress during each turn; they do not
prove uninterrupted traffic or exercise the QGroundControl UI. A position question
and follow-up are checked for numeric agreement with cited telemetry and an
independent MAVLink sample received near the turn. Matching values and source IDs
do not prove that the two sessions received the same packet. To include a real parameter lookup,
explicitly add `--active-reads`; the runner compares its source, type and value
with an independent MAVLink observation and checks the value in the reply.
These conservative checks may reject valid wording and cannot verify every
model claim. The unhinted parameter check also screens the selected name against
a narrow set of ArduPilot serial-link and stream-rate name families; that
screen rejects some potentially valid choices and does not prove relevance.
Review the model's answer and parameter meaning separately. A parameter lookup
can acquire a control lease; releasing the lease can stop or land the vehicle.
The live test uses AWS and is not part of CTest.

For `HEARTBEAT.base_mode`, the telemetry tool includes an `armed` boolean
derived from the MAVLink safety-armed bit alongside the raw value. This gives
the model an explicit interpretation; it does not guarantee that its prose
agrees with the evidence.
For qualified `GLOBAL_POSITION_INT` latitude and longitude, the tool also
includes signed degrees and a hemisphere derived from the raw coordinate;
zero is reported as the equator or prime meridian. These fields do not verify
the model's answer. Parameter search returns names rather than descriptions,
so a returned match does not establish that it is relevant to the question.
Its tool guidance suggests general communication-related search terms such as
serial, port, stream and rate; the model still selects searches and reads.
An unqualified position lookup includes the reason the source is unavailable
for a current-position answer; it does not expose a coordinate from that source.
When that result is cited, Office displays the qualification reason alongside
the model's reply, including when the model uses more general wording.

For position, the runner also accepts a conservative unavailable explanation
when its observed position samples changed during the turn. It reports this
separately from a numerical match; its wording check cannot prove the whole
reply is supported.
Use `--position-only` to run just the position check without active reads.
Use `--discovery-only` to run the passive discovery question alone.
Use `--armed-only` to compare a current armed-state reply with its heartbeat
evidence; its conservative wording check may reject valid wording.
Use `--parameter-only` to run just the enabled parameter check; like
`--active-reads`, it can acquire and release a control lease.
For diagnosis, `--parameter-serial` runs the enabled check with a serial-link
hint; it can also acquire and release a lease and is a different question.
For virtual quad at REDCON 2, `--redcon-two` checks that an enabled parameter
request is denied as ineligible while both observers continue to receive data.
It enables parameter queries, so use it only at the stated REDCON: a free lease
can otherwise be acquired and released.
`--lease-contention` acquires an independent control lease, requests a
parameter lookup through the test conversation, checks for a busy refusal and
continuing telemetry, then releases the independent lease. Releasing it can
stop or land the vehicle; run it only on a secured device.
`--pause-lookup` is an interactive run-replacement diagnostic: it holds the
test agent's outgoing parameter requests, prints `lookup-pending=1`, and
expects the operator to stop the run while the query is pending. It can acquire
and release a control lease. A passed cancellation only checks the old run;
separately start a fresh run and check that old grants and results do not carry
over. `--disabled-only` checks the default-disabled query behavior on a fresh
conversation without acquiring a lease.
Use `--simulate-outage` to drop inbound telemetry only inside the local test
agent after the chat connects. The independent observer continues receiving
device telemetry while the test waits for cached data to expire and checks the
agent's explanation. This mode does not request parameter queries or control;
its conservative wording check cannot prove every model claim.

Chat reports fixed categories for invalid model replies, evidence that could
not be verified, provider unavailability, and interrupted work. An older
agent or an unrecognized error may still produce a general failure message.

For a device-free check of the actual C++ harness client and final-answer
handoff, run `just agent::conversation-synthetic-test`. It uses the configured
harness with fabricated tool results, including a position follow-up and a
telemetry outage, and no vehicle data. The follow-up must cite new latitude and
longitude observations and agree numerically with them. Its wording checks are
conservative and do not prove that every claim is supported. Add `--changing`
to exercise a fabricated position that changes during answer generation and
check the resulting explanation.

For a repeatable comparison of Bedrock models, run:

```sh
just agent::model-comparison
```

The runner uses the C++ conversation and evidence checks with fabricated tool
results only; it does not connect to a Thing or acquire a lease. It invokes the
configured Frankfurt harness, so AWS credentials, a confirmed harness privacy
setting and model permissions are required. The editable candidate list and
default system prompt are `model-comparison-candidates.json` and
`model-comparison-prompt.txt` in `agent/tests/model_comparison/`. Use
`--candidates <file>` to choose another list or `--prompt <file>` to set one full
system prompt for every model and case. The runner snapshots the prompt at
the start and records its SHA-256 hash in the report. Retain the exact prompt
file separately if you need to repeat a custom run; the temporary snapshot is
deleted when the runner exits. Do not put credentials or other secrets in a
prompt.

Each case runs three times per candidate by default. Use `--runs <n>`,
`--model <model-id>` and `--case <case>` to narrow or change a run. Multiple
`--model` or `--case` arguments are allowed. The AWS Price List API checks current
Frankfurt-source standard, uncached input pricing. For global Claude Haiku 5.5,
whose prices are published through the AWS Bedrock pricing page, the runner
verifies both standard and long-context rates from the current AWS pricing feed
and uses the higher input and output rates for the eligibility check and cost
upper bound. Both individual rates are included in the report. Models priced at or above
$1 per million input tokens, or whose price, identity, availability or tool
use cannot be verified, are skipped and reported. For added candidates, the
pricing SKU must be identifiable from the foundation model ID or its exact AWS
model name, unless the runner has an independently verified mapping. Global
profiles may route outside Europe. Direct model IDs and the standard `eu.` and
`global.` profile forms are supported; unrecognized profile routing is skipped
because its source price cannot be verified safely.
Prices, permissions and model support can change; rerun the checks rather than
relying on a previously saved report.

The JSON report goes to a new `tmp/model-comparison/run-*/results.json` each
time, or to a new file selected with `--output`. It includes fabricated answers,
evidence, selected tool names, every attempt, timing, price-check date and
reported token usage. It also retains synthetic model responses and submitted
answer envelopes, including responses rejected by evidence validation; these
are comparison artifacts, not validated answers. Estimated costs remain unknown when the model omits usage
or cache data or when a required rate is unavailable. A failed model check or
skipped candidate makes the command exit nonzero; inspect the report rather than
assuming a failed command lost its results. Completed attempts and preflight
probes are saved as they finish; an interrupted write leaves the previous report
intact. The report lists all candidates from the start and records pending,
checking, preflight, running, tested or skipped status. Running cases include
planned and completed counts and the in-flight attempt. A saved running status
reflects the last checkpoint and does not prove that the process is still alive.
Conservative scoring can reject
valid wording and cannot prove that all claims in an answer are correct.
To apply an improved checker to an existing report without another model call,
run `python3 agent/tests/model_comparison/model_comparison.py --rescore <report>`.
This writes a new report and preserves previous assessments.

#### Local Office chat with GPT-Live and Luna

For a read-only status turn on a registered virtual quad, start it at REDCON 1
and start the [passive MCP tunnel](#native-gpt-live-telemetry-qualification) with
UDP `14550` published on Mac loopback. In the agent terminal, export
`OPENAI_API_KEY` and `TXING_MCP_TUNNEL_ID` and run:

```sh
umask 077
mkdir -p tmp
just agent::run <registered-virtual-quad-id> --region eu-central-1 \
  --local-chat --chat-provider live-luna 2>tmp/office-live-luna-chat.log
```

Open the quad in local Office, select **Debug → Use local agent**, and send
**What flight mode is the quad in?** Compare the reply with the independent
MAVLink panel. The agent starts a fresh GPT-Live session for the typed turn.
It returns a text reply after Luna's answer agrees with `get_status` from the
same delegation and Live confirms close. The agent log should show
`live-chat outcome=pass`, `backend=gpt-6-luna`, `delegated=1`, `getStatus=1`,
`answerMatches=1`, and `finalized=1`. Keep microphone, video, control, and
parameter queries out of this status check.

To check failure handling, stop the tunnel and send a different status
question in the same Office chat. Expect an evidence-unavailable turn error.
The provider records the outcome and tool counters without recording the
question, reply, or telemetry payload. `--local-chat` by itself uses AgentCore.
[Live delegation](https://developers.openai.com/api/docs/guides/live-delegation)

##### Direct camera in local Office chat

Start the [isolated virtual quad](../../devices/virtual-quad/README.md#qualify-direct-live-media)
through its qualification command topic. Leave Office closed, start the
passive tunnel on UDP `14550`, and add `--chat-media direct` to the local
Live/Luna agent command:

```sh
umask 077
mkdir -p tmp
just agent::run virtual-quad-qualification192 --region eu-central-1 \
  --local-chat --chat-provider live-luna --chat-media direct \
  2>tmp/office-live-luna-camera.log
```

The agent starts Live when it verifies video readiness at REDCON 1. Before
opening Office, check for `live-camera streaming media=direct` and increasing
`videoSent` with `agentVideoFrames=0`. The agent keeps forwarding video until
readiness is lost or the agent stops. It reconnects on transport loss or
session expiry while the same simulator remains ready. If a provider error
leaves the active turn unresolved, the agent discards the reply and replaces
the session before accepting evidence for another question.

Open the qualification Thing in local Office, select **Debug → Use local
agent**, and send **What does the quad see right now?** Send a second question
and check that both `verified_chat_visual_status` entries have the same
`connection` number, `getStatus=1`, and `agentVideoFrames=0`. Compare a concrete
detail with the simulator view. The agent sends each question as a user item
and explicitly requests a Luna response over Live sideband. It returns the
result after the corresponding response and tool evidence are verified. The
camera turn has a 60-second agent deadline and a 65-second Office reply
timeout.

Close Office and confirm the same connection still reports increasing frame
counters. To check lifecycle teardown, leave the foreground agent running
until the simulator reaches its flight deadline. Look for `live-camera
session=ended` followed by agent exit and no further camera connection.
`closeReceived=1` records a Live close event, and `finalized=1` confirms that
Live acknowledged the agent's close request. Stopping the foreground agent
also releases the sender. Older simulator builds will rotate the connection
at their two-minute cap. Qualify sustained reuse with a simulator build
that supports continuous Live signaling. Live charges accrue while the
connection streams, including when Office is closed.

To check the updated sender before packaging a Lambda release, build the
[local simulator](#local-direct-live-check), stop the Office agent, and use
the passive tunnel on UDP `14550`. Run
`just virtual-quad::local-live --persistent-camera`. This asks two questions
over one direct connection, with the second question after 40 seconds of
streaming, and reports `local-persistent-camera outcome=pass`.
[Live visual delegation](https://developers.openai.com/api/docs/guides/live-delegation#add-images-and-visual-context)

### Build cache

Native builds cache objects and SDK sources under `tmp/agent-build/`. CMake
pins the AWS SDK for C++ and reads the shared KVS pin from
`devices/common/kvs/sdk.commit`. The agent applies its libwebsockets event-loop
patch to its own SDK checkout. `TXING_AGENT_BUILD_JOBS` defaults to four.
Pass options with `just agent::build <cmake-options>` and rebuild the cache
after changing the native toolchain or dependency prefix.

### Credentials and TLS

The application uses the AWS SDK for C++ default provider chain for both IoT
and KVS signing. Use `AWS_PROFILE` to select a configured local profile, and
`AWS_CONFIG_FILE` / `AWS_SHARED_CREDENTIALS_FILE` for explicit file locations.
Static profiles and environment credentials (`AWS_ACCESS_KEY_ID`,
`AWS_SECRET_ACCESS_KEY`) work. Temporary credentials also require
`AWS_SESSION_TOKEN`. Manually exported temporary credentials expire.
Use a refreshable SDK provider (profile role/process, SSO with its existing login,
web identity, or execution-role/container credentials) for long runs. Authenticate
that provider before startup. Expired or missing credentials cause
errors and lifecycle expiry.

The default SDK region/profile configuration is used unless `--region` overrides
it. The adapter consults the provider again when KVS requests signing
credentials and preserves expiration and session tokens.
Tests isolate their SDK profiles in repository `tmp/agent-test/`.
See the [AWS credential-provider documentation](https://docs.aws.amazon.com/sdk-for-cpp/v1/developer-guide/credproviders.html).

`run` downloads the five public AWS trust roots from the
[Amazon Trust Services repository](https://www.amazontrust.com/repository/),
verifies their published SHA-256 DER hashes and expiry on every invocation, and
assembles `tmp/agent-trust/aws-roots.pem`. It never disables TLS verification.
For a direct binary invocation, run `just agent::trust` and provide its
result via `--ca` or `TXING_AGENT_CA_PATH`. Investigate a failed verification
with TLS verification enabled. SDK credential providers may also need their normal host trust
store for external identity-provider endpoints.

The identity needs read access to `iot:DescribeThing`, `iot:DescribeEndpoint`
(the existing account-specific Data-ATS endpoint), and the Thing's
`sparkplug` named shadow (`iot:GetThingShadow`), plus existing channel viewer
permissions including `kinesisvideo:DescribeSignalingChannel`,
`kinesisvideo:GetSignalingChannelEndpoint`, `kinesisvideo:GetIceServerConfig`,
and `kinesisvideo:ConnectAsViewer`. A native run uses those device resources
directly. It runs without the agent stack, logs status locally and leaves the
controller-owned `agent` shadow alone. The transport vetoes the SDK's
Create/Delete states.

## Cloud operation

The cloud runtime runs in Lambda MicroVMs in `eu-central-1`. Attachment uses
authenticated HTTPS/WebSocket ingress. The run hook initializes unique
device/run identity, execution-role credentials and WebRTC after snapshot
restoration. Keep live sessions and credentials out of the snapshot. Automatic
idle suspension and resumption are disabled so an active device can be
observed before anyone attaches. The stack uses managed public networking.
Drain inactive devices to zero running VMs and keep legacy ECS, ECR and
dedicated VPC/NAT infrastructure out of the agent stack.

### Session duration

`ActivationBudgetSeconds` defaults to 3000 and accepts 1–3000 seconds.
The controller persists the absolute deadline for each activation, and
replacement VMs receive only the remaining budget. A shorter setting applies
to new activations. Retries, publication and configuration updates preserve
existing activation IDs and deadlines. At expiry the agent releases control
and stops. A new TBot activation requires a verified inactive-to-active
transition. A virtual-quad activation uses the simulator's session ID. An agent
that starts at REDCON 2 has a fixed hosting deadline capped by the simulator's
shutdown deadline and the agent budget. Fresh readiness bounds its authority by
the startup deadline, then by the flight deadline at REDCON 1. An agent that
first starts after the flight deadline is set uses that deadline as its hosting
cap. A replacement retains the original activation deadline.

Native sessions have the same fifty-minute operating ceiling and the operator
ends them manually. Disposable MicroVM requests use a 3000-second hosting
cap. TBot's board renews its IoT credentials about every fifty-five minutes
and replaces the KVS sessions during renewal. MAVLink readiness can drop and
cause REDCON 3 and agent shutdown. An already-running board can reach renewal
before the agent deadline. Track the renewal issue separately. [Board credential renewal](https://github.com/mparkachov/txing/issues/174)

### Controller and authorization

The C++ controller Lambda responds to committed device lifecycle changes.
It verifies current registry, device and session readiness before reserving
one run. Each launch arms one-time controller and independent Witness
callbacks before dispatch. Follow-ups check only the recorded run and end
after terminal confirmation and status publication. The saved MicroVM request
and idempotency token support authorized retries, and authenticated runtime
identity and the hosting limit protect fenced ambiguous launches.

For TBot, the controller requires an inactive observation before the first activation.
When it misses an inactive interval, it retains the expired activation until
it directly observes another verified inactive-to-active transition. The
ready transition's source time, capped by the Witness ingest time, starts the
new budget. The [agent shadow contract](../contracts/agent-shadow.md)
defines ordering, missing projections and assignment fencing.

The agent stack's `ControllerFailureQueueUrl` output identifies the queue for
lifecycle delivery and execution failures. To replay a failed Lambda execution,
use the saved `requestPayload`. For an IoT rule delivery failure, decode the
record's `base64OriginalPayload` and use its `current` document as `projection`
with `thingName` from the recorded shadow topic. Preserve the original document
version and timestamps. For failed Scheduler delivery, replay its original
callback body. Current registry and shadow state still gate recovery.

The cloud runtime verifies its assignment in addition to device lifecycle.
Stale assignments cannot retain control or advertise a usable attachment.
Connection recovery belongs to the runtime: a temporary video/MAVLink
interruption does not justify replacing a healthy MicroVM.

The controller is the sole operational writer of the `agent` named shadow.
It records run identity, release, lifecycle/deadline, HTTPS endpoint and
sampled status. Use the run identity and freshness when interpreting the
runtime's connection, video, control and error samples. [Agent shadow contract](../contracts/agent-shadow.md)

The [Witness shutdown watch](witness.md#agent-shutdown-watch) independently
checks the specific run after its first recorded stop or deadline. The
controller owns launch and agent-shadow publication. A drained REDCON 4
device waits for its next lifecycle event without recurring agent work.
[Event-driven design](../cloud-agent-event-driven-architecture.md)

TBot declares `agent` in the capability catalog. The rig publishes
`capability.agent=true` at born REDCON 1/2 and false when inactive. The virtual
quad controller publishes it at REDCON 2 or 1 with fresh MAVLink readiness.
Execution requires the registry declaration and verified availability.
Removing the declaration or reporting false revokes
authorization. Office uses the `agent` shadow to show the verified run
lifecycle on both device types and displays media connections in Debug. The
simulator controls its own readiness and flight authority.
[Office badge rule](../contracts/agent-shadow.md#device-and-office-boundaries)

### Cloud attachment

With cloud launches enabled and a verified current assignment, use the same
QGroundControl link configuration as a local run.

```sh
just agent::attach <registered-device-id>
just agent::attach <registered-device-id> 14551 --control
```

Attachment discovers and verifies the current assignment, obtains a token for
port 8081, and forwards through the existing agent's device session.
Observation is the default. `--control` makes one free-lease
attempt after QGroundControl presence and telemetry readiness. Only one manual
attachment is accepted. Inactivity, connection loss, assignment loss, token
cutoff or process exit releases manual control without reacquisition. The
client requests a five-minute token and closes at four minutes. Start another
explicit attachment to continue. While connected, it periodically checks the
token with an authenticated status request and closes if that check fails.
The cloud agent observes telemetry and video before any attachment.

### Office chat

The running C++ agent serves as WebRTC master on its Thing's
`<thing-id>-agent-conversation` channel. The conversation worker checks
the current assignment on each master connection attempt. The signaling
connection can stay open while the SDK refreshes TURN credentials.
Before opening signaling, the conversation worker reads the Office Cognito
pool and client from SSM and fetches the signing keys. Office verifies the
Thing and run before sending its access token. The agent verifies that token
against the pool's signing keys. The first release admits one Office
conversation per run and replies `Roger`. The chat and QGroundControl
attachments have independent admission. Only the device session owns the
MAVLink control lease.
[Wire protocol and run binding](../agent-conversation-architecture.md#stage-1--office-chat-with-a-fixed-reply)

For rollout, bump the agent and Office component versions using their
existing release workflows. Deploy the shared AWS catalog and enlistment
Lambda, re-enlist existing TBot and virtual-quad Things, deploy the agent
stack permissions and publish the selected agent release. Publish the compatible
virtual quad Lambda for REDCON 2 startup, then publish Office.
[AWS provisioning](../aws.md#bring-up-order) · [Agent publication](#publish-a-release) · [Office publication](office.md#cloudflare-pages)

Qualify the published versions on a virtual quad first.

1. Start the session and verify the agent starts when MAVLink reaches REDCON 2.
   Verify Agent chat appears and connects automatically when the Agent badge
   turns green. Verify the same run continues at REDCON 1.
   Send two messages and check that each gets one `Roger`. Open the browser's
   WebRTC diagnostics and check the selected candidate pair for the conversation
   peer. Record a selected relay candidate for the TURN check.
2. Switch between the device and live video views with chat connected.
   Open the device in a second tab to check **Busy**. Repeat after the TURN
   credentials expire, with the original chat still open. Check rejection
   with an invalid credential in the qualification environment. Verify that
   typing motion keys into the composer leaves the device stationary and that
   an independent QGroundControl attachment keeps receiving telemetry.
3. Check closure when stopping or replacing the agent. Verify that an
   unanswered turn is interrupted and that reconnecting to a new run does
   not resend it. Leave the device view during an authorized run and confirm
   that QGroundControl observation continues. Stop the run and confirm terminal agent
   inventory.
4. Repeat the text and coexistence checks on a TBot at REDCON 2 with the
   camera off. Record release identities, observed states, and results in
   the qualification issue.
[Stage 1 qualification](https://github.com/mparkachov/txing/issues/205)

## Deployment

CloudFormation deployment and publication are operator actions. Use the
established environment prefix, AWS profile and Frankfurt region. Keep
`AutomationEnabled` and `PrerequisitesConfirmed` false while preparing
infrastructure, replacing image identity or validating a storage reset.

### Agent capability rollout

Deploy the shared catalog with `just aws::deploy`. Re-enlist existing TBot
devices with `just aws::deploy-device <rig-thing-id> tbot <registry-name>`.
The registry name is the Thing's original `attributes.name`. Verify the
existing Thing ID is retained, `created=false` and `agent` is declared.
Re-enlistment initializes a missing shadow and preserves existing payloads.

The installed rig runtime must publish `capability.agent` from the device's
actual lifecycle state. Use the normal rig release and installation process for
changes. Office is published from Git and reads the capability and shadow for
Agent Debug. Deploy witness with the same dedicated image name to enable its
independent schedule. [Witness deployment](witness.md#deploy)

### Initial deployment

For an environment with legacy Go/Fargate companion resources, first follow
[legacy retirement](#legacy-retirement). Then download the selected immutable
GitHub release and verify its checksums and metadata. Upload `controller.zip`
to an existing bootstrap bucket under an immutable key with conditional S3
PutObject (`--if-none-match '*'`). From the repository root, set the
reviewed bucket/key and run the operator deployment.

```sh
export TXING_AGENT_CONTROLLER_BUCKET='<existing-bootstrap-bucket>'
export TXING_AGENT_CONTROLLER_KEY='agent/<version>/controller.zip'
just agent::deploy
```

The recipe checks regional Lambda concurrency headroom and creates a new stack
with both launch gates false. The stack creates the unversioned release bucket,
build and execution roles, logs, controller, and a managed policy for operator
attachment. The controller reserves concurrency one to serialize reconciliation.
If initial creation rolls back to `ROLLBACK_COMPLETE`, inventory resources and
delete the failed stack manually before retrying. Review retained buckets
separately and preserve the bucket containing the bootstrap controller.

Grant the attachment policy only to trusted operator principals. Token creation
is scoped to the dedicated image, so the caller must choose the attachment
port. Keep tokens for internal hook ports private.

### Enable and drain

Publish a verified release and check the controller digest, image/version,
rig-projected availability and witness watch before enablement. The operator
sets `PrerequisitesConfirmed=true` and `AutomationEnabled=true` on the
existing stack when the environment is approved for cloud operation. Keep the
dedicated image name consistent between agent and Witness. With TBot inactive,
verify its current Sparkplug projection and invoke the agent controller once
with `{"thingName":"<registered-tbot-id>"}`. Check the agent shadow for a
verified inactive observation before waking that device.

For a controlled drain, secure and lift the TBot, disarm, release control and
disconnect the owning client. Set `AutomationEnabled=false` and confirm the
lifecycle trigger is disabled. Outstanding callbacks continue termination-only
checks. To drain the dedicated image immediately, invoke the disabled controller
with `{"source":"txing.agent.drain"}`. Repeat the explicit drain if it reports
incomplete work. Inspect all image versions and confirm each VM is terminal
before changing image identity, retiring resources or replacing storage. For a
VM launched outside the controller, terminate it manually and recheck the
inventory. Preserve agent shadow activation history during the drain.

### Legacy retirement

Only environments still running the removed Go/Fargate companion need this
procedure. Inventory the former dedicated `<environment>-tbot-companion`
stack and actual resource names, task inventory, dependency references and
retention policies.

1. Disable the old Sparkplug IoT and EventBridge minute rules. Confirm the
   old controller cannot restart tasks, including through queued retries.
2. Disarm and release on the secured device. Disconnect clients and stop old
   ECS tasks. Verify zero pending/running tasks and removal of their task ENIs.
   Retire the old controller and invocation permissions.
3. Remove the dedicated companion stack and review its retained ECR images,
   logs, release assets and companion-only `/txing/stack/TBotCompanion*` SSM
   parameters. Preserve shared Lambda artifacts, device Things and credentials,
   signaling channels and the separate cloud MCU stack and networking.
4. Once all old shadow writers are stopped, archive and delete only the old
   `agent` named shadow. Re-enlist to create the current stopped default and
   verify the schema and absent endpoint. A merge into the old shadow would
   retain old ECS task/IP/UDP fields.

## Immutable releases

An `agent-vX.Y.Z` GitHub Release contains
`txing-agent-release-linux-arm64.zip`. The archive holds `microvm.zip`,
`controller.zip`, `provenance.zip`, the hooks and initial CloudFormation
template, `release.json` and `SHA256SUMS`. The same component version covers
the runtime and controller, independently of the shared Go `lambda` stream.

`microvm.zip` contains a Dockerfile and the **prebuilt** ARM64 application and
native libraries. AWS copies those bytes and validates linking and startup.
The container base is
pinned by digest. Snapshot-safe OpenSSL is packaged with the application, and
the controller includes its non-glibc dependencies for `provided.al2023`.
Packaging checks glibc compatibility in the exact runtime and tests controller
startup in a recorded digest of `provided.al2023`.

The provenance archive records source revision and file hashes, dependency
pins, RPM inventories, ARM64 ELF checks, linker/startup checks, CTest results,
and the historical local physical acceptance record. The container digest
and the AWS managed MicroVM base version are independent build inputs.

### Build a release

Bump `release/versions/agent` for changed artifacts, including dependency or
base-image rebuilds. Review, commit, and push the version bump and source
changes to `main` to start the GitHub build.

```sh
just release::bump agent <new-version>
```

To start a build manually, run `just release::build agent <branch>`. GitHub
requires `.github/workflows/release-agent.yml` on the default branch for manual
dispatches, including those that select another branch.
[GitHub manual workflow requirements](https://docs.github.com/en/actions/how-tos/manage-workflow-runs/manually-run-a-workflow).

The GitHub workflow uses native ARM64 and the same
`just agent::release-package` recipe as local validation. CI explicitly selects
Docker. Workstation builds use Apple Container.
The workflow checks the publisher URL and component version/tag, creates one
immutable GitHub archive, and waits for AWS to verify publication of the same
tag and revision. If the AWS job fails, rerun that job while the release remains
current. The GitHub archive stays immutable throughout the retry.

To validate packaging locally, start Apple Container and run the release recipe.

```sh
container system status
just agent::release-package
```

Retain the printed SHA-256, work directory and its build/packaged-runtime logs.
Packaging runs twice over a frozen tested build and requires identical archive
bytes, with normalized order/timestamps and no host UID/GID ZIP fields. The
exact packaged image is then built and run with networking disabled and no
credentials. The help command and pre-snapshot ready hook must pass. RPM
inventories capture inputs for future builds. A dirty tree produces a
validation candidate under `tmp/agent-releases/candidates/` marked
`clean=false`. Publication requires clean provenance.

### Deploy the agent publisher

After the agent stack exists, run `just agent::deploy-publisher` with the
established AWS environment. It selects the latest available ARM64 managed
MicroVM base version, discovers the existing agent bucket, image and generated roles, and deploys a
dedicated publisher stack. The stack output `AgentPublisherFunctionUrl` is the
public endpoint; set the GitHub repository variable `AGENT_PUBLISH_URL` to that
URL. The function accepts the current `agent-vX.Y.Z` release and returns success
only after selection and retention finish. Its pinned Python SDK is included in
the deployed admin bundle. The selected base stays fixed until the publisher is
deployed again; redeploy to select the newest available base for future releases.
Retry an interrupted release with its original base setting because its saved
build input is immutable. If the publisher was redeployed with a newer base,
use the manual recovery publisher with the original base for that release.
Use only one publication path per environment at a time.

### Publish a release

Use one publisher per environment at a time. Authenticate the AWS CLI and `gh`
as the operator, with no credentials in the package. The root project AWS
environment selects the established profile and stack. Publication uses
`eu-central-1`. Review the available managed base versions before publishing.
Use this manual path for recovery when the automatic publisher is not active.

```sh
aws lambda-microvms list-managed-microvm-image-versions --region eu-central-1 \
  --image-identifier arn:aws:lambda:eu-central-1:aws:microvm-image:al2023-1
export TXING_AGENT_BASE_IMAGE_VERSION='<reviewed-AVAILABLE-imageVersion>'
just agent::publish <version>
```

The discovered artifact bucket must have **never** had versioning enabled.
The publisher checks `GetBucketVersioning` before uploading and refuses both
`Enabled` and `Suspended`. Immutable release-specific keys and conditional
writes provide the required normal-publisher immutability without S3 object
versions. Existing versioned environments require a fresh bucket. [Bucket migration](#migrate-a-versioned-artifact-bucket)

The command downloads the exact GitHub release, checks hashes and clean source
provenance, and conditionally uploads `agent/<version>/` objects to the stack's
artifact bucket. Existing objects must match byte for byte. It persists the
exact build input and derives its idempotency token from that input. Changing
the managed base or any other input at an existing version is rejected.
AWS can resolve a catalog version to a specific patch, such as `4.2` for base
`4`. Verification accepts a patch of the requested catalog version and
requires an exact match when the request specifies a patch. The original build
input and retry token stay fixed. The successful-build receipt records the
resolved base version.

The first publication creates the dedicated image named after the agent stack.
Later publications update that image. The build uses explicit ARM64,
4-GiB baseline, snapshot hooks and Internet egress, with no device identity or
live sessions in the snapshot. The dedicated image name scopes controller and
witness inventory and permissions.

Publication waits up to an hour for the **returned version** to be
`SUCCESSFUL`/`ACTIVE`, verifies artifact/base identity and the parent image's
runnable state, then writes an immutable successful-build receipt. Failed,
inactive, uncertain or timed-out builds do not change selected stack parameters.
A failed image update can still make the service's parent image unavailable
for subsequent launches. Inspect the image state and publish a new version
with the repair.

Only after success does CloudFormation select the version and matching
controller object using the existing template. All other parameters, including
`AutomationEnabled` and `PrerequisitesConfirmed`, retain their previous values.
Publication detects an intervening stack change and stops for a retry. The
command waits for the stack update and compares deployed controller CodeSha256
with the exact release ZIP. The retained work directory contains inputs,
responses, selected parameters and artifact identities. It creates no device
activation, token, attachment or VM and never changes agent shadows.

#### Retention

After verified selection, the same publication command inventories the dedicated
image and keeps the **two newest successful builds by AWS creation timestamp**,
normalized across time zones. The first publication keeps one and later
publications keep two successful builds. Retention
stops on pending/incomplete/foreign inventory, missing retained bundle objects
or a selected image outside that pair. A changed selection aborts cleanup.

The publisher deletes older successful or failed versions and confirms each
version `DELETED` or absent before deleting their source objects. It then removes
unretained `agent/<MAJOR.MINOR.PATCH>/` bundles, including partial/failed uploads
and leftovers from interrupted cleanup. Each retained bundle includes
`microvm.zip`, `controller.zip`, `provenance.zip`, `hooks.json`, `stack.yaml`,
`release.json`, `SHA256SUMS`, `build-input.json` and `built.json`. Unrelated keys
and other images are outside cleanup. S3 requests contain up to 1000 keys
and per-key deletion errors cause failure. Inventories, the retention plan and
deletion responses remain in the printed evidence directory.

Build or selection failure does not start retention. After selection, a cleanup
error exits nonzero with **“Release selected, but retention is incomplete”**.
The selection is usable. Rerun the same `just agent::publish <version>` with
the same managed base. The immutable receipt avoids another build, and current
inventories resume deletion even if an old image or some objects are already
gone. Deletion waits are bounded to five minutes per image version. A transient
error can require a later retry.

At this stage devices are assumed to run only the currently selected image
when publication starts. Keeping that predecessor alongside the new image
preserves those runs. If you need to retire a version in use, drain it before
publishing. GitHub preserves the immutable release archives outside the AWS
retention window.

#### Retry

An interrupted publication can be rerun with the same version/base: matching
objects are retained and a successful receipt avoids another build. If the
receipt is missing, the publisher first inventories the dedicated image's
versions and finds one matching every saved request setting, including base,
artifact, build role, hooks, memory, CPU and networking. It also rejects
unrequested environment variables or elevated OS capabilities. One exact match
is polled and revalidated without resubmitting an image-build request. Multiple
matches, conflicting settings for the same artifact, or unreadable inventory
stop selection. See [AWS version inventory](https://docs.aws.amazon.com/cli/latest/reference/lambda-microvms/list-microvm-image-versions.html).

Only when no version exists for that artifact does the publisher submit a
build, retaining the original request token. A missing image is accepted only
on initial creation. After an ambiguous API result, retain the evidence and
retry the same version and base. Use a new agent version to repair failed
source or configuration. A later successful publication may retire the failed
image and S3 bundle.

Existing running agents keep their stored release, exact launch request and
activation deadline. New launches use the selected release. Publication does
not drain, restart, extend an activation or enable launches. For immediate
adoption, follow [the drain procedure](#enable-and-drain) before publication,
then restore the approved launch gates and observe inactive then active.

### Migrate a versioned artifact bucket

Use this one-time procedure only for an existing versioned or suspended
artifact bucket. S3 requires a new bucket for storage with versioning never
enabled. Keep both launch gates false and confirm all VMs terminal using
[the drain procedure](#enable-and-drain).

1. Save the current stack template, parameters, resources, controller
   bucket/key and digest, image ARN, activation history and schedule state.
   Build the new immutable GitHub release before modifying AWS storage.
2. Update the existing stack with the reviewed `agent/stack.yaml`. Set
   `ImageName=disabled`, `ImageVersion=''` and `Release=''`. Preserve the old
   controller object and other parameters. CloudFormation creates
   `ReleaseArtifacts` and retains the former `Artifacts` bucket. The controller
   controller remains disabled while the image is unconfigured.
3. After confirming terminal VMs, delete the old dedicated image and wait for
   `DELETED` or a confirmed `ResourceNotFoundException`. Keep the old bucket
   until the controller has switched. Keep the dedicated image name the same
   when recreating it so watch permissions still match.
4. Verify that the new bucket has no versioning status and publish the selected
   GitHub release. The first publication recreates the dedicated image and
   configures the controller's per-run recovery. Verify the controller bucket/key and
   digest, selected image, retained bundles, launch gates, activation budget
   and history. Start fresh from the GitHub release archives.
5. Once no stack, controller or image references the retired bucket, use the
   S3 console **Empty** action to remove every object version and delete
   marker. Confirm there are no versions, markers or incomplete multipart
   uploads. Delete only that retired bucket.

```sh
aws s3api get-bucket-versioning --region eu-central-1 --bucket "$new_bucket" \
  --query '{Status: Status}' --output json
aws lambda-microvms list-microvm-image-versions --region eu-central-1 \
  --image-identifier "$image_arn" --page-size 50 --output json
aws s3api list-objects-v2 --region eu-central-1 --bucket "$new_bucket" \
  --prefix agent/ --output json
aws s3api list-object-versions --region eu-central-1 --bucket "$old_bucket" --output json
aws s3api list-multipart-uploads --region eu-central-1 --bucket "$old_bucket"
```

The projected versioning status must be `null`. Check the full retired-bucket
inventory before deleting it. [S3 versioning](https://docs.aws.amazon.com/AmazonS3/latest/userguide/Versioning.html) ·
[Emptying an S3 bucket](https://docs.aws.amazon.com/AmazonS3/latest/userguide/empty-bucket.html)

### Permissions, base images and costs

The publishing principal needs these permissions.

- Read GitHub releases and describe or update the existing CloudFormation
  stack using its template.
- Read and conditionally upload objects in the discovered S3 bucket.
- Create, update, get and list image versions and list managed base versions.
- Read the controller configuration and pass the stack build role and managed
  Internet egress connector.

Initial deployment also needs permissions for the stack's S3, IAM, logs, IoT,
Scheduler and Lambda resources. Resolve generated role ARNs from stack
outputs. Image builds use the build role and device sessions use the execution
role. Attachment permission is granted separately to trusted operators.

Retention additionally requires `s3:GetBucketVersioning`, `s3:ListBucket` and
`s3:DeleteObject` on the discovered artifact bucket and
`lambda:DeleteMicrovmImageVersion` on the dedicated image. Do not add publisher
permissions to controller, witness or device execution roles. The one-time
manual reset separately needs whole-image deletion, CloudFormation update,
old-bucket object-version deletion and bucket deletion permissions.

Monitor managed-base availability and AWS notifications. Rebuild and publish a
new component version on a supported managed base before expiry. Update and
validate the pinned container base and packaged RPM/native dependencies for
security fixes. [AWS image lifecycle and patching](https://docs.aws.amazon.com/lambda/latest/dg/microvms-images.html)

Retained buckets, MicroVM images and snapshots, builds, CloudWatch logs,
controller/watch calls, event delivery, traffic and attachment/API usage can
remain billable at zero running agents. Logs have 14-day stack retention.
Retired versioned buckets incur storage costs until emptied. Inactive image
versions retain snapshots until deletion. Minimum storage billing and service
deletion latency can outlast publication.

## Validation and known limitations

Run `just agent::test` for lifecycle, queue, control, credential, local SDK peer
and shadow contract checks. Run `just agent::release-package` for native Linux
ARM64 packaging and startup validation. The commands exercise different layers
from a real device, AWS signaling/TURN and production lifecycle.

The separate native live test uses AWS/KVS observation on an active TBot and
injects peer loss, lifecycle overrides and verification failures inside its
own process. It sends no control actions and writes no shadows.

```sh
just agent::build
just agent::trust
tmp/agent-build/agent-live-tests <thing-id> eu-central-1 "$PWD/tmp/agent-trust/aws-roots.pem"
```

### AgentCore discovery proof of concept

The harness proof of concept is opt-in. The stack defaults
`HarnessPocEnabled` and `HarnessPrivacyConfirmed` to `false`; existing fixed
chat remains available when the proof of concept is disabled or its
configuration is absent. The enabled harness uses the EU Nova Lite profile,
four named inline read tools selected with `@` selectors, no managed Memory,
and bounded sessions. The
agent reads the harness configuration after restoration and verifies it again
for each invocation. Existing runs must be replaced to pick up a newly enabled
harness. The agent checks the freshness and provenance of cited observations,
but it cannot prove that model-written answers agree with those observations.
If cited passive telemetry changes during a turn, the agent can ask the model
once to make fresh passive lookups and compose another answer within the same
deadline. It invalidates the previous passive evidence and does not repeat
parameter lookups during that retry. The turn can still fail if data changes
again or time runs out. After a second change, the model is asked to explain
that the data could not be verified; earlier time-limited evidence is
invalidated and further telemetry and parameter lookups are unavailable for
that turn.
[Answer and evidence behavior](../agent-conversation-architecture.md#approved-poc--harness-driven-mavlink-discovery-and-parameter-reads)

The agent stack parameters `HarnessModel` and `HarnessSystemPrompt` select the
Bedrock model and full replacement system prompt for new activations. The prompt
is limited to 3500 UTF-8 bytes by the runtime and is stored as a plain stack
parameter and SSM value; do not put secrets in it. The model and prompt are
published together in `/txing/stack/AgentHarnessSettings` and captured once per
activation. Updating the stack does not change settings within an existing
activation. Privacy confirmation and run authorization are still checked during
each conversation turn, and inline tool and evidence checks remain enforced.

The harness role permits the baseline EU Nova Lite profile by default. To test
or select other models, the operator supplies `HarnessAdditionalModelArns` as a
comma-separated list of exact Bedrock inference-profile and foundation-model
ARNs. For cross-region profiles include the profile ARN and the foundation-model
ARNs required in destination regions; a wildcard may be used for the region
only. Retain the ARNs needed by every active activation until it has stopped,
as removing an ARN can interrupt that activation. The comparison's $1 input
price threshold does not constrain a model selected for the deployed agent.
Deploy the updated agent stack template before publishing an agent version that
reads these settings. Existing 0.1.15 agents continue using their current
harness defaults until replaced. The operator controls CloudFormation updates,
version bumps, commits, pushes and release publication.

Before sending any Office text or live telemetry to the harness, an operator
must run a synthetic handoff and inspect all provider logs and traces for the
markers `TXING_SYNTHETIC_4821` and `TXING_SYNTHETIC_TOOL_7319`. AgentCore's
documented observability can include model and tool payloads. The default
privacy gate remains closed until inspection confirms that routine provider
logs and traces exclude those markers. Disabling injected ADOT configuration
alone does not establish that result. If the markers are present, keep the gate
closed and investigate the provider configuration. Do not copy chat, position
or parameter values into routine logs or issue comments.

For a restored ARM64 check, prepare the disposable probe with
`just agent::probe-package`, build its MicroVM image, and run it using the
agent stack's `ExecutionRoleArn`, Frankfurt public egress and CloudWatch log
group. Supply the run-hook payload
`{"mode":"harness-synthetic","region":"eu-central-1"}`. This probe-only
mode performs a fixed synthetic inline-tool handoff after restoration; the
production run hook rejects it. The probe reports a fixed failure stage and,
when available, an HTTP status; successful status includes the synthetic
session identifier. Routine diagnostics exclude model text and tool data. Inspect the
probe log and AgentCore runtime logs and traces using that session identifier;
record the marker inspection, provider settings, cold/warm timing and the
scoped execution-role result in the implementation issue. Terminate the
disposable MicroVM and remove its temporary image and artifacts manually when
the evidence is retained. The local binary also supports
`txing-agent --harness-synthetic --ca <verified-pem>` for a synthetic check
with the caller's credentials; that does not prove restored-role behavior.
Add `--configured-model` to run the fixed synthetic marker test against the
model selected by the stack. The probe sends a fixed synthetic system prompt,
not the operator-configured prompt. The disposable MicroVM probe also tests the
stack-selected model and therefore requires the settings parameter to exist.
Before enabling live traffic for a different model or routing profile, repeat
the privacy and restored-role checks for that selection and inspect the provider
logs and traces. Keep the privacy gate closed until the evidence is accepted.

Only after that evidence is accepted should the operator set
`HarnessPrivacyConfirmed=true` in the agent stack and start a fresh run. The
agent rejects live invocation while the setting is false or unreadable. A
parameter lookup acquires and releases a free control lease, so its release can
stop the board or initiate landing in virtual quad. Follow the live
qualification issue before making any production Stage 2 decision.

Validate a new hosting path with an operator-run disposable MicroVM before
enabling automation. Verify both device streams, role credentials, authenticated
attachment, ICE/TURN and more than fifteen minutes of observation.
`just agent::probe-package` prepares the probe. `just agent::cloud-package`
prepares the production source image context.
`just agent::controller-package` builds a local ARM64 controller candidate
using Apple Container. Use the immutable release workflow for deployed production
artifacts.

For manual regression checks, record the tested release, device and QGC
settings. Secure and lift the TBot before motion. Check telemetry and video,
parameter retrieval under explicit control, arm/drive/disarm/re-arm, Office
contention, and release on client, attachment or transport loss. Verify
observation at actual REDCON 1/2, shutdown on inactivity/death, and no automatic
control reacquisition. Validate local QGC operation on secured hardware before
production rollout of changes to that path. Repeat the physical checks through
cloud attachment for changes to cloud control. Verify startup before attachment,
the persisted activation budget across replacements, expiry without rollover,
and a terminal VM inventory. To test expiry sooner, set a shorter budget
while inactive, then restore 3000 after the check. Use the [witness check](witness.md#verify-shutdown-repair)
for independent shutdown repair.

The acceptance records summarize the observed results and their limits.
[Native physical acceptance](../history/acceptance/agent-physical-acceptance.md) ·
[Cloud acceptance and retention](../history/acceptance/agent-cloud.md)

Known limits include intermittent MAVLink/control stalls, camera cleanup hangs
after capture loss, and board credential renewal interrupting device sessions.
Each has its own follow-up. [MAVLink/control stalls](https://github.com/mparkachov/txing/issues/172) ·
[Camera recovery](https://github.com/mparkachov/txing/issues/173) ·
[Board renewal](https://github.com/mparkachov/txing/issues/174)

## References

- [Agent shadow contract](../contracts/agent-shadow.md)
- [Board MAVLink contract](../contracts/board-mavlink.md)
- [Sparkplug lifecycle](../sparkplug-lifecycle.md)
- [TBot manifest](../../devices/tbot/manifest.toml)
- [Lambda language boundary](../aws-lambda-boundary.md)
