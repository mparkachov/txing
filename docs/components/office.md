# Office

The office app is the operator and admin SPA for browsing towns, rigs, and devices, reading the current projected state, opening board video, and sending lifecycle and MCP actions.

## Current Scope

- static SPA built with Vite
- Cognito hosted UI sign-in
- configured Cognito User Pool membership as the office access boundary
- Cognito Identity Pool exchange for temporary AWS credentials
- direct AWS IoT reads for initial route metadata
- MQTT 5 over WebSocket for live named-shadow updates, Sparkplug commands and
  MQTT MCP traffic. [AWS IoT MQTT policy](../aws.md#iot-mqtt)
- AWS KVS WebRTC viewer for the `/<town>/<rig>/<device>/video` route
- Agent text chat over a dedicated WebRTC data channel to the selected cloud run

## Access Model

Office users are enrolled in the configured Cognito User Pool. Operators add
users in the AWS Cognito console, and users sign in through the existing Cognito
Hosted UI flow. All enrolled users share the same current office permissions
through the authenticated Cognito Identity Pool role; office does not use
Cognito groups, custom claims, per-device restrictions, or an in-app user
management screen.

## Routes

- `/<townThingName>`
- `/<townThingName>/<rigThingName>`
- `/<townThingName>/<rigThingName>/<deviceThingName>`
- `/<townThingName>/<rigThingName>/<deviceThingName>/video`

The video route is derived from the selected route and office origin. It is not stored in Thing Shadow or board config.

## Current Transport Split

- route breadcrumbs and first-load metadata: AWS IoT HTTPS APIs
- live shadow updates: named Thing Shadow over MQTT/WSS
- lifecycle commands: Sparkplug `DCMD.redcon` for devices and `NCMD.redcon` for
  rigs over MQTT/WSS
- Unit control at REDCON `1`: MCP over the `txing.mcp.v1` WebRTC data channel
  on the board video KVS session
- Unit control at REDCON `2`: MCP over MQTT/WSS when the daemon advertises
  MQTT-only MCP because video is unavailable/not ready
- TBot and Cyberbrick control at REDCON `1` and `2`: a separate MAVLink data
  peer with View only and explicit Control. [Board MAVLink contract](../contracts/board-mavlink.md#office-operation-and-safety-semantics)
- Virtual quadcopter flight during an operational session: separate camera
  and MAVLink peers, with an explicit flight lease gated by decoded video
  and fresh telemetry. [Virtual quadcopter flight](../../devices/virtual-quad/README.md#flight-in-office)
- [Operator takeover](#operator-takeover) applies to every device offering active control
- board video: AWS KVS WebRTC

The app expects `capabilities` to include `sparkplug` and uses it to decide which named shadows should exist for a selected thing.
For both rig and device routes, Sparkplug `NDEATH`/`DDEATH` means unavailable:
REDCON indicators are grayed and REDCON command controls are disabled until the
thing is born again. Rig routes read `redconCommandLevels=1,4` from thing
metadata and publish to `spBv1.0/<town>/NCMD/<rig>`.

For `unit` devices, the Go unit daemon publishes retained
`txings/<device_id>/capability/v2/state` messages for `board`, `mcp`, and
`video`. Sparkplug projection reflects those into the capability stack; `video`
becomes enabled only when the native KVS worker is ready.

### Capability badges

Catalog cards and route headers use the same badge for each declared
capability. The REDCON indicator represents `sparkplug`. Each REDCON tooltip
shows the level, public name and color.

Each badge uses the same text for its hover tooltip and accessible name.
The capability name is followed by `active`, `inactive` or the current
transition, such as `agent: starting` or `simulation: stopping`. Open the
Session Log for verification failures, shutdown timing and other details.

| Badge | Meaning |
| --- | --- |
| Green | The required availability checks pass and no transition is in progress. |
| Yellow | Current evidence shows a transition, such as startup, verification or shutdown. |
| Gray | The capability is inactive, unavailable, failed or lacks current evidence. |

Only the dot turns yellow. The label keeps the same color as an active
badge. Yellow takes precedence over either steady color. It describes only the
capability changing state. A REDCON request, a browser connection attempt
or a missing report alone cannot turn a badge yellow. Capabilities that
only report Boolean availability keep their green and gray states.
The video overlay shows browser connections separately.

The virtual quad writes simulation state and publishes Sparkplug separately.
During startup or shutdown, the badge can stay yellow while the second
report catches up. Office checks the device, session, command receipt and
deadlines. Green still requires fresh, matching availability evidence.

An eligible agent shows yellow during startup and while a fresh status
sample reports waiting for MCP, GPT-Live or chat verification. The first
sample can report the conversation service unavailable while MCP is
starting and the configured model is pending. Office shows yellow for
that combination. A service error alone stays gray.
Green requires a verified running assignment in the
`agent` shadow and [verified chat readiness](#hosted-live-chat).
[Agent badge and shadow contract](../contracts/agent-shadow.md#device-and-office-boundaries)

### Device views

The device registry selects a type-owned web adapter. The virtual-quad session
adapter interprets the matching simulation and Sparkplug projections, supplies
REDCON command state to the shared selector and renders its camera and flight
panel. Office provides the authenticated shadow reader, command publishing,
navigation, capability stack and notification stream. The video overlay shows
MAVLink heartbeat reception by the browser peer. Media connection
state has no authority to advance the reported REDCON.

On the open virtual quad page, a camera can become ready in the simulation
shadow just before Sparkplug reports the change. If the same unexpired
REDCON 2 session still has MAVLink and agent eligibility, Office rechecks
both shadows once after 350 ms. The check is limited to one second and
cannot extend either readiness deadline. The existing telemetry view and
chat can stay connected during this read. Video still requires a matching
fresh REDCON 1 projection. An unresolved mismatch makes the session
unavailable. Office skips the recheck on explicit capability loss, Stop,
expiry or a session change.

**Device session unverified** means Office lacks a fresh matching pair of
shadows. An activation mismatch means that the agent and a verified device
session have different identifiers.

On the virtual quad, the visible tab replaces its own video peer after
30 seconds without a first decoded frame or two seconds without another
frame. An explicit error invalidates camera freshness immediately. Retry
follows after one second for an established viewer or ten seconds for a
failed startup. Hidden tabs can suspend presentation callbacks, so the retry waits
for visibility. Frame and heartbeat freshness still gate control. Replacing
the video peer does not replace the MAVLink observer or acquire a lease.
[Virtual quadcopter architecture](../virtual-quadcopter-architecture.md#office-and-flight-authority)

All device types use the same Office navigation panel on the device and video
routes. An adapter may supply a labeled timeout with an absolute deadline
for its current state. Office renders the countdown below the profile button
and hides it when the deadline or the adapter's source validity expires.
Virtual quad supplies its startup, flight, or shutdown deadline. TBot supplies
the activation deadline for its currently verified running agent. Devices
without a current timeout leave that space empty.

## Verified shutdown

On TBot and the virtual quad the rig card and device header highlight
REDCON 4 once both device sleep and [hosted shutdown](../contracts/agent-shadow.md#verified-shutdown)
are verified. The quad also requires a matching stopped simulator session.
The device report still withdraws capabilities immediately, ends the command
wait and leaves wake available. The Agent badge is yellow while shutdown
is pending or delayed. On the virtual quad, the agent can terminate at
REDCON 3 while the simulator is still stopping. The badge stays yellow
for that activation until Office finishes checking shutdown. It turns
gray on confirmation or when transition evidence is missing or expires.
Only a highlighted REDCON 4 confirms full shutdown.
Open the Session Log for shutdown details.

| Session Log entry | What to check |
| --- | --- |
| Shutting down | The device has reported sleep and the controller is catching up. |
| Agent terminating | The controller recorded a stop request for a known host. |
| Shutdown delayed | Confirmation is outstanding after 120 seconds. Check the controller and Witness logs. |
| Shutdown unverified | Evidence is missing, ambiguous or inconsistent. Check the Sparkplug, agent and applicable simulation shadows in Debug. |
| REDCON 4 | The entry includes the verified result and the AWS termination time in UTC when available. Stop duration is approximate because the request time uses whole seconds. |

The Session Log timestamps when Office observed each change. **Simulator stopped**
only confirms the simulator phase. A device that last stopped before the
controller recorded shutdown evidence can show **Shutdown unverified** until
its next verified cycle. Keep the existing stopped record intact.

## Agent chat

**Agent chat** appears below the main device content and above Debug when the
device's Agent badge turns green. Office connects
automatically, including at REDCON 2 with the camera off. Office verifies the
current run and the agent authenticates your Office session. Hosted GPT-Live
also checks [chat readiness](#hosted-live-chat) before enabling Send.
The conversation stays open across the device and video
views of the same run.

Office focuses **Message the agent** when chat connects or reconnects and
when you return to its window or tab. It keeps your draft and scroll position.
Manual control, an open controller, a menu or dialog, or focus in another
interactive control takes precedence.

Type a message and press Enter or select the send arrow. For a sequence of
simulator tools, the reply lists each tool and its result in order. Office
shows additional readings and warnings below the reply and omits standalone
tool labels. Check the reported evidence against the device before acting
on an answer.

One Office window can chat with an agent at a time. If the connection drops,
the previously connected window shows **Reconnecting…** while it retries
the same run. This also works when a brief loss of device status hides the
panel and it reappears. Another window that already has chat keeps it.
If you see **Busy**, use **Retry** after the other conversation ends.

Office marks unanswered messages **Interrupted** and never resends them.
Check the device state before repeating a command. After reconnection,
Send waits for fresh status from the new connection.
The panel hides and disconnects when the Agent badge leaves green.
The transcript scrolls within the panel and stays in memory
for the current conversation. Session Log records changes between available
and unavailable Agent badge states for the selected device, with the reason
Office can identify. Unavailable or not-reported states describe Office's
current view, including during reconnect or development reload; they do not
necessarily mean the agent or device stopped.

Session Log also records observed REDCON and capability changes in the open
route and its visible catalog, displayed inventory changes, board and MCU
power/network status, battery telemetry availability, device and chat connection
changes, MAVLink and MCP control status, gamepad, armed and flight-mode changes,
video viewer state, and reported command or conversation failures and deadlines.
A video viewer still connecting after 30 seconds is recorded without changing
the connection.
Repeated observations of the same state do not create repeated entries; a
later loss and recovery are separate events. The log identifies the observed
thing and uses fixed categories for chat failures without storing conversation
text, model replies or telemetry values in those entries.

The log is stored in this browser tab's session storage and survives a reload.
It records only transitions Office observes while the tab is open; it is not a
server-side audit log and cannot reconstruct events during closure, lost
connectivity, or browser suspension.

### Hosted Live chat

The Agent badge turns green and chat appears only after GPT-Live delegates
a passive status question and the answer matches the MCP result and fresh
MAVLink. This happens even with Office closed. The device type's
[delegation model](../aws.md#hosted-agent-model-in-the-type-catalog)
is fixed for each run. After Office authenticates, Send uses current
evidence from the agent. Office never resends a message automatically.

The small video camera beside Send shows whether GPT-Live can use the
current view. A green camera indicates fresh receiver feedback and video
samples. A muted camera with a slash means no verified current view.
The icon initially reflects the current run's shadow and then uses live
conversation updates. After three seconds without an update the icon
clears and Send waits for fresh evidence. Neither Office playback nor
frames sent by the simulator establish GPT-Live reception.

At REDCON 2, ask for the current view and status. With fresh telemetry and
qualified MCP access, the agent reports **Camera unavailable** and the
verified armed state and mode. The same read-only behavior applies until
direct video is verified at REDCON 1. Check any reported landmark against
the camera panel. Office video and GPT-Live use separate peers. Closing Office
disconnects its own viewer and chat. The [hosted session](../agent-conversation-architecture.md#one-hosted-session-across-camera-changes)
and qualification continue through camera changes on the same healthy run.

A typed request on a virtual quad at REDCON 1 with verified video can
request configuration changes or simulated flight. **View only** applies to
the manual controls in the video overlay. The agent can only acquire a
free lease. A manual controller keeps control. Explicit operator takeover
overrides the agent. A failed reply can follow an executed request. Verify
the device independently before repeating any command. TBot chat is
limited to status and the current view.
[Supported tools](agent.md#office-chat)

## Operator takeover

On every device with active control, select **Take control** or **Take over
control** in the video overlay to replace **any** current controller. This
includes the agent, a ground station, another Office user and another session
of the same user. Both buttons request takeover even when the displayed owner
is missing or stale. There is no approval, release or lease expiry to wait for.

The device transfers authority as soon as it accepts the request. If two
operators request control, the last request accepted by the device wins.
Only the new session can send commands under the new lease. Earlier commands
already accepted by the vehicle can still have effects. Other viewers can
show the old owner until their next status update or renewal.

Keep the connection live and wait for **You have control** or **You have
active control** before acting. A green link indicator alone does not confirm
ownership. Center MAVLink sticks first. Device readiness and failsafe checks
still apply. Viewing, reconnecting, moving a stick and agent tool calls
cannot displace an active controller.

## MAVLink controller

Virtual quad, TBot, and Cyberbrick show the MAVLink and gamepad icons next
to Debug in the transparent video overlay. The MAVLink icon acquires
or releases control, and its green dot indicates a live connection. At
REDCON 2, rovers show the same icons on the camera placeholder. Unit and
Mac use the same overlay row for MCP status, and Unit shows its
active-control action there.

See [Operator takeover](#operator-takeover) and
[Flight in Office](../../devices/virtual-quad/README.md#flight-in-office)
for the virtual quad's handoff and automatic landing behavior.

The physical gamepad and keyboard work with the on-screen controller
closed. Select the gamepad icon to show or hide the on-screen sticks.
Press a physical gamepad button to make the controller available to Office.
The green dot on the gamepad icon indicates a connected controller with
the browser's standard mapping.

| Input | Virtual quad | TBot and Cyberbrick |
| --- | --- | --- |
| Left stick | Climb, descend, yaw | Forward and reverse |
| Right stick | Forward, back, left, right | Steering |
| Menu | Hold for one second to take control or take over. Press to release. | Hold for one second to take control or take over. Press to release. |
| LB | Hover | Stop movement |
| A | Hold for one second to take off | — |
| B | Land | — |

The panel buttons provide the same actions. Center the sticks before
acquiring control or taking off. Release the current input before using
another. An overlapping key press or stick movement must return to
neutral before it can take over. Losing focus or pressing LB clears
movement. Disconnecting the gamepad releases control if the gamepad was
used to acquire, take off, or most recently move. The keyboard shortcuts
are WASD, R/F, and Q/E for virtual quad and the arrow keys and S for
rovers. [DJI stick layout](https://developer.dji.com/mobile-sdk/documentation/introduction/component-guide-remotecontroller.html) · [QGroundControl joystick mapping](https://github.com/mavlink/qgroundcontrol/blob/v5.1.5/src/FlyView/VirtualJoystick.qml)

## Debug

Open **Debug** from the profile menu or from a device's video overlay. Debug
includes Session Log on every route. On a device page, Office also shows one
read-only JSON panel per declared named shadow. **Load Shadow** refreshes the
MQTT snapshots. The Session Log displays a shadow rejection when its client
token, named shadow, and operation match a pending Office request. The Agent
panel refreshes over HTTPS and shows its own read status. Virtual quad, TBot,
and Cyberbrick use the same **ArduPilot / MAVLink** panel above the shadows
for connection, control ownership, and telemetry details. **Control held by Agent**
means the agent holds the MAVLink lease for a tool call or parameter lookup.
The video overlay and Session Log use the same **Agent** label.

For the virtual quad, the panel and Session Log show the Copter flight
mode from the latest heartbeat. For example, mode 6 appears as **RTL**
(Return to Launch). Unknown modes retain their numeric code. Check
**Landed** and **Disarmed** separately. These fields do not verify
where the quad landed.

### Troubleshooting a disconnect

Check the Session Log for the first affected peer and the active run.
Video, MAVLink and conversation use separate WebRTC connections. Continued
Office playback cannot establish the health of the other peers. Compare
fresh heartbeat, device session, verified execution and chat availability.
Keep credentials, media and conversation content out of incident reports.

## Local Development

Install and write the local env:

```bash
just office::install
just office::write-env
just office::dev
```

Manual fallback:

```bash
cp office/.env.example office/.env.local
```

`office::write-env` writes:

- `VITE_AWS_REGION`
- `VITE_TOWN_THING_NAME`
- `VITE_SPARKPLUG_GROUP_ID`
- Cognito and IoT values from `/txing/stack/...` SSM parameters

The office bundle version is injected by Vite from `office/package.json` during
the build. The package version is kept aligned with `release/versions/office`,
and the version is not a Cloudflare environment variable.

Local Cognito sign-in remains allowed for:

- `http://localhost:5173/`
- `http://127.0.0.1:5173/`

Local Office uses the same assigned cloud agent as the published build.

## Cloudflare Pages

```bash
just office::build
```

Production office publishing is handled by Cloudflare Pages from Git, not by a
txing deploy action, AWS S3, or CloudFront upload. Use these Cloudflare Pages
settings:

- Project: `txing-office`
- Root directory: `office`
- Build command: `bun install --frozen-lockfile && bun --bun run build`
- Deploy command: leave empty; Cloudflare Pages publishes `dist`
- Build output directory: `dist`
- Domain: `office.txing.dev`
- Environment variables:
  - `BUN_VERSION=1.3.11`
  - `VITE_AWS_REGION`
  - `VITE_TOWN_THING_NAME`
  - `VITE_SPARKPLUG_GROUP_ID`
  - `VITE_COGNITO_DOMAIN`
  - `VITE_COGNITO_CLIENT_ID`
  - `VITE_COGNITO_USER_POOL_ID`
  - `VITE_COGNITO_IDENTITY_POOL_ID`
  - `VITE_IOT_POLICY_NAME`
  - `VITE_COGNITO_SCOPE`

Cloudflare Pages provides SPA fallback automatically when there is no top-level
`404.html`. The app does not use a `/* /index.html 200` `_redirects` rule
because Pages now treats that as an infinite loop. `just office::deploy` is a
legacy informational recipe that prints the Cloudflare Pages settings; it does
not deploy AWS infrastructure or publish artifacts.

## Public Sign-In Entry

The public `txing.dev` site is a separate Cloudflare Pages project under
`www/`. Its sign-in link points to `https://office.txing.dev/?signin=1`.
The office SPA consumes that query parameter, starts the existing PKCE Cognito
flow from the office origin, and Cognito returns to `https://office.txing.dev/`.
`txing.dev` is not a Cognito callback URL for this entry flow.
Production sign-off redirects through Cognito to `https://txing.dev/`; local
development sign-off returns to the current local office origin.

AWS bootstrap, admin-user creation, and teardown live in [aws.md](../aws.md).
