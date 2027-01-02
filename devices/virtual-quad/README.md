# Virtual quadcopter

`virtual-quad` is a cloud rig device type with disposable ARM64 ArduCopter
SITL sessions. Office operates the simulator and displays its onboard camera
and MAVLink telemetry. The shared agent can observe or take explicit
manual control through the device's MAVLink lease.
[Architecture and ownership](../../docs/virtual-quadcopter-architecture.md)

## Enlistment

Deploy the shared AWS stack to register the `virtual-quad` type and publish
the corresponding [cloud rig Lambda release](../cloud-mcu/README.md#aws-deploy-and-runtime-publish).
Enlist the device on an existing cloud rig.

```sh
just aws::deploy-device <cloud-rig-id> virtual-quad virtual-quad
```

The permanent registration in the `town` environment is
[`aws → virtual-quad`](https://office.txing.dev/town-jhgjjd/cloud-8lgj1r/virtual-quad-1knemq).
Its Thing ID is `virtual-quad-1knemq`. Use the existing registration when
updating that environment. Each registered device has its own session
record and signaling channels.

The enlist operation creates the Thing, the five named shadows and the
device's `-board-video`, `-mavlink`, `-agent-conversation` and `-live-signaling` channels. The
[manifest](manifest.toml) identifies the shadow contracts, with examples
in [fixtures](aws/fixtures/). Its `[agent]` settings select the
[hosted delegation model](../../docs/aws.md#hosted-agent-model-in-the-type-catalog)
for every agent assignment. The base stack publishes the setting once
per device type.

The next awake cloud rig census announces the device at REDCON 4 with
Sparkplug available and simulation inactive. Office lists it under the assigned rig
and enables REDCON 1 while the rig reports awake. Enlistment and the stopped
census use neither simulator nor observer compute.

## Build and publish the session Lambda

Build the ARM64 release ZIP with Apple Container from the repository root:

```sh
just virtual-quad::lambda-package
```

The recipe prints the ZIP path. The shared Lambda release workflow builds the
same payload with the other immutable runtime artifacts and publishes their
code to AWS. Bump `release/versions/lambda` before dispatching a new release.
[Lambda publication](../../docs/artifacts.md#lambda-artifacts)

### Cutover and rollback

Use the normal release workflow. At REDCON 4, with the current assignment
drained, deploy the compatible shared Lambda release and the device stack
in one maintenance window. Reuse the registered Thing and verify the
[agent prerequisites](../../docs/components/agent.md#agent-capability-rollout).

```sh
just virtual-quad::deploy
```

Verify the selected code revision, channel permissions and fresh readiness.
To roll back, drain again and restore the prior compatible function,
controller, image, Office and infrastructure revisions. Restoring a shared
Lambda release affects its other functions too. Verify their regressions,
then verify REDCON 4 → 1 → 4, stopped compute and no lingering assignments.
Preserve the previous release assets until rollback has been verified.

## Live media

The onboard camera uses the current SITL truth pose to render a 640 × 360
view at 15 fps. REDCON 2 indicates that the worker has a fresh SITL heartbeat
and a MAVLink signaling master. Office can open its MAVLink peer at REDCON 2
and opens its video peer at operational REDCON 1. Session changes and readiness
expiry close both peers.

An established KVS master can refresh ICE configuration during a new viewer
join without interrupting existing peers. The [readiness rules](../../docs/virtual-quadcopter-architecture.md#session-lifecycle-and-readiness)
require fresh source data and an open signaling socket throughout the bounded
refresh. A real master disconnect withdraws the affected capability. The
controller gives the masters up to 30 seconds to reconnect while the worker
continues to report fresh SITL heartbeat and navigation. Missing worker
health or unhealthy SITL retains the 15-second cutoff.

### Direct video and chat

The simulator sends the same H.264 access units to independent Office viewers
and GPT-Live. The agent receives no video frames. The Live connection starts
at REDCON 2 with encoded silence. When video pauses, status can remain
available. Verify receiver progress with the camera icon beside Send and
compare a reported landmark to an independently observed detail.
[Hosted service checks](../../docs/components/agent.md#verify-the-hosted-service)

## Flight in Office

On the selected device route, select REDCON 1 to start and REDCON 4 to stop.
The REDCON indicator and countdown show startup and shutdown progress.
The `simulation` badge is yellow during confirmed startup and shutdown,
including while the matching Sparkplug report catches up. It turns green
when the session is operational with a fresh SITL heartbeat and gray when
stopped or missing current evidence. During Stop, the Agent badge can
remain yellow after the host terminates while Office checks the final
session and shutdown reports.
Stop withdraws live availability immediately. Debug shows the `simulation` session
shadow at every REDCON level, including the last result after shutdown.
The Session Log records simulator startup completion and the end of a
session observed on the open page. Failures also open a notification.
**Simulator stopped** confirms the end of the simulation. Office highlights
REDCON 4 after it also verifies the [agent shutdown for that session](../../docs/components/office.md#verified-shutdown).

At REDCON 2, Office can connect to MAVLink in **View only**. The MAVLink
indicator in the video overlay reports the browser peer's connection and heartbeat
status. At REDCON 1, Office also opens the camera and enables flight actions
once the browser receives fresh telemetry and video and holds the control lease.

Each connection starts in **View only**. With live camera and MAVLink telemetry,
center the sticks and select **Take control** or **Take over control** in the
video overlay. This [operator action](../../docs/components/office.md#operator-takeover)
immediately replaces any active controller, including the agent or another
Office session, when the simulator accepts it. Wait for **You have control**.

Taking over does not arm, take off, change mode or start automatic landing.
In airborne Guided flight, the simulator requests hover on transfer. Check
the mode and motion in Office. Stick movement requires Guided flight.
If the simulator has already lost its owner and started automatic landing,
new leases remain blocked until it confirms **Landed** and **Disarmed**.
**No active controller** can appear during this interval.

**Take off** selects
Guided mode, arms through the normal checks, and climbs to 2 m. Open **Debug**
for camera status, mode, arm and landed state, altitude, heading, and speed in
the **ArduPilot / MAVLink** panel.

Use the keyboard shortcuts or a connected gamepad to fly. Select
**On-screen controller** in the video overlay to show the virtual
sticks and flight buttons. Centering the sticks
commands a hover. Use **Land** and check for **Landed** and **Disarmed** in
the telemetry. **Release control** returns to View only.
[Office controller mapping](../../docs/components/office.md#mavlink-controller)

The simulator grants one five-second renewable lease. Two seconds without
a decoded camera frame cause Office to release the lease. Release, peer
disconnect, lease expiry, and session Stop close the simulator's write gate
and request LAND if the aircraft may be airborne. Reconnecting opens a new
View only peer.


## Permanent deployment acceptance

Review the [architecture](../../docs/virtual-quadcopter-architecture.md) and
the build and publication evidence first. Open
[`aws → virtual-quad`](https://office.txing.dev/town-jhgjjd/cloud-8lgj1r/virtual-quad-1knemq)
on the mixed rig and confirm the following.

1. The registered device is visible and startable at stopped REDCON 4 with
   no active simulator invocation or observer VM. Confirm all four registered KVS channels.
2. Select REDCON 1. Record readiness and command outcomes across three cold
   starts. Startup is bounded to 90 seconds. Record the actual ready, stop
   and terminal timestamps.
3. Confirm camera and heartbeat. On the ground, take control from a second
   viewer, verify the previous viewer loses authority and confirm its
   disconnect leaves the new lease intact. Then take off to 2 m, translate,
   climb, yaw, hover, land and release control. Compare Office telemetry and video to the agent reply. After releasing
   Office control, attach the agent with `--control` and verify that
   QGroundControl reads parameters while the simulator is disarmed. For a
   button-only flight check, disable the physical joystick and the separate
   **Virtual joystick** setting in QGroundControl before using **Takeoff** and
   **Land**. Joystick throttle input can trigger ArduCopter's RC3 neutral
   arming check. Verify the final independent state.
   [QGroundControl Fly View settings](https://docs.qgroundcontrol.com/master/en/qgc-user-guide/settings_view/fly_view.html#virtual-joystick)
4. Verify a normal stop, stop during startup, flight deadline and readiness
   loss recovery. Check that the old session cannot regain authority and
   that restart allocates a new session with a fresh disarmed aircraft.
   Verify the simulator invocation and agent observer terminate and the respective
   shadows clear their active IDs.
5. Check applicable cloud rig and existing device regressions. Retain the
   [prior acceptance and approved hardware skips](https://github.com/mparkachov/txing/issues/182)
   with the new evidence.

Use these bounds for the permanent device checks.

| Area | Evidence |
| --- | --- |
| Startup and teardown | Three cold starts reach operational within 90 seconds. Healthy Stop from startup or operational reaches terminal state within 30 seconds. Abrupt termination withdraws readiness within 15 seconds of the last health report and the failure destination records the matching outcome; a lost event permits restart after the old invocation deadline. |
| Flight | Take off to 2 m ± 0.5 m, translate at least 1 m on both horizontal axes, change altitude by at least 0.5 m, yaw at least 45°, and hover within 0.5 m horizontally and vertically over five seconds after settling. Verify landed and disarmed. |
| Media | With operator and observer joined, sustain 640 × 360 and at least 12 decoded fps in 95% of five-second windows for a full-duration session. Measure p95 pose-to-display below 800 ms and a SITL rate of 0.95–1.05× wall time over rolling 30-second windows. Include forced relay and late joins across the five-minute TURN and ten-minute signaling windows. |
| Authority loss | Confirm old writes fail and LAND begins within two seconds of server-side revocation. A silently disconnected browser loses its lease within five seconds of its last successful renewal. Check touchdown and disarm in a healthy simulator, and verify terminal cleanup at the session deadline. |
| Agent and restart | The agent receives both streams in observation mode. Explicit control can transfer a free lease and read parameters before arming. Stop, expiry, crash and rapid restart clear the old agent assignment and lease. |

[Milestone 11](https://github.com/mparkachov/txing/milestone/11)
· [Prior verification](https://github.com/mparkachov/txing/issues/182)
