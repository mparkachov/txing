# Sparkplug Lifecycle

## Status

- Scope: current lifecycle control through Sparkplug with one writable metric: `redcon`
  and reflected availability metrics under `capability.*`
- Group model: `town` is the Sparkplug group id
- Edge model: `rig` is the Sparkplug edge node. A `raspi` edge node is the
  standalone `txing-sparkplug-manager` daemon; a `cloud` edge node is the
  AWS-hosted cloud rig runtime Lambda; a `local` edge node is the same
  standalone daemon started manually on a development Mac with
  `just rig::start`.
- Device model: each physical `txing` is one Sparkplug device and one AWS IoT thing
- Sparkplug MQTT is the source protocol
- The `sparkplug` named shadow is the AWS-side materialized Sparkplug view, not device intent storage
- Writable lifecycle command paths are:
  - `DCMD.redcon` for managed devices
  - `NCMD.redcon` for rig edge nodes

## Hard Edge Node Requirement

The rig is not a Sparkplug device. The rig is the Sparkplug edge node. In
production, `raspi` rigs publish that edge node from the standalone
`txing-sparkplug-manager` daemon, while `cloud` rigs publish it from
the cloud rig runtime Lambda recorded in `/txing/stack/CloudRigRuntimeFunctionName`.
`local` rigs publish the same edge node from the same standalone daemon, run
manually on a development Mac.

- `spBv1.0/<town>/NBIRTH/<rig>` means the rig edge node is born.
- `spBv1.0/<town>/NCMD/<rig>` carries rig REDCON commands.
- `spBv1.0/<town>/NDEATH/<rig>` means the rig edge node is unavailable and
  requires manual intervention, such as switching on the device or starting the
  rig service.
- A born rig edge node is reachable and commandable. `NBIRTH` with
  `payload.metrics.redcon=1` means the full rig runtime is active. `NBIRTH` with
  `payload.metrics.redcon=4` means the rig runtime is intentionally in the
  low-cost commandable state: the node MQTT session and `NCMD` subscription stay
  alive, but full tick/device work is stopped.
- For `raspi`, if `rig-daemon.target` is running, the daemon services enabled
  in `daemon.env` are active, and `just rig::check` passes, the rig thing's
  Sparkplug projection must be `NBIRTH` with either `redcon=1` or an
  intentionally commanded `redcon=4`.
- For `cloud`, `NBIRTH redcon=1` is refreshed by the EventBridge minute
  schedule. `NCMD.redcon=4` disables that recurring schedule and publishes
  `NBIRTH redcon=4`; `NCMD.redcon=1` enables the schedule and runs the scheduler
  body once immediately.
- For `local`, there is no systemd target, autostart, or watchdog by design.
  The edge node is born with `NBIRTH redcon=1` while the manually started
  `just rig::start` daemons run, and `NDEATH` is published through graceful
  shutdown or the MQTT will as soon as the process stops.
- This is a Sparkplug lifecycle contract, not a `rig::check` responsibility.
  `rig::check` remains a configuration and connectivity check; it is only one
  of the preconditions under which the Sparkplug projection is expected to show
  the born edge node state.
- `spBv1.0/<town>/DBIRTH/<rig>/...` and `spBv1.0/<town>/DDEATH/<rig>/...` must never represent the rig itself.
- `DBIRTH`, `DDATA`, and `DDEATH` are only for device things managed by the rig.
- Witness projects node `NBIRTH` and `NDEATH` messages onto the registered rig thing's `sparkplug` named shadow.
- systemd service status, Lambda invocation status, and AWS IoT MQTT lifecycle
  events are observability signals only; they do not replace Sparkplug `NBIRTH`
  and `NDEATH`.
- Cloud rig `NDEATH` publication design is intentionally deferred. This
  milestone does not select whether cloud rig death is published by Lambda,
  EventBridge, an external watchdog, or another AWS-side signal.
- Raspi physical/service death also needs watchdog or external publication in a
  future milestone. The current raspi manager publishes its normal MQTT will and
  graceful shutdown death, but this does not cover every physical failure mode.
- For standalone `raspi` and `local` rigs, the Sparkplug node MQTT session uses
  the rig Thing name `<rig>` as its AWS IoT MQTT client id, so AWS IoT
  connectivity indexing reports the running rig as connected. The Sparkplug edge
  node id in topics also remains `<rig>`; operators must not run another runtime
  with the same rig Thing/client id concurrently. The cloud runtime publishes the
  same Sparkplug topic model from AWS-hosted infrastructure.
- Managed device Sparkplug MQTT sessions use the managed thing name as their MQTT client id so AWS IoT thing connectivity tracks device session state. The manager creates a device session only for an impending `DBIRTH`; on a device `DDEATH` it disconnects that client and does not recreate it until fresh validated BLE GATT or Thread CoAP evidence requires a new `DBIRTH`. The rig node MQTT session and other device sessions remain independent.
- Standalone rig MQTT reconnection restores lifecycle publication as well as the
  connection. A device reconnect republishes `DBIRTH` from current validated
  evidence even when its metrics did not change. A node reconnect restores its
  subscriptions and `NBIRTH`, then refreshes existing device sessions with
  `DBIRTH`. Expired evidence still produces `DDEATH`, and deliberately
  unavailable devices stay disconnected. Failed lifecycle publications are
  retried by the publication loop; unchanged-state suppression applies only
  after a successful publication. Reconnect callbacks signal this loop rather
  than changing device evidence or publication state concurrently.

## Authority and Ownership

- Sparkplug is the only authoritative lifecycle intent transport.
- AWS shadow is reflection and durable restart cache only.
- The rig runtime is the only authority that publishes Sparkplug node lifecycle
  for the rig edge node and device lifecycle for managed txing entities.
- Witness is the only authority that writes the AWS-side `sparkplug` named
  shadow projection for rig and managed device things.
- `board` remains the source of truth for board power, wifi, and video operational state.
- `rig` remains the source of truth for the `ble`, `power`, and `mcp` named
  shadows for BLE-managed devices.
- `cloud-mcu` runtime remains the source of truth for `sqs`, `power`, and
  future `ecs` named shadows for cloud-managed MCU devices.

## Topic Model

Witness accepts only these topic shapes:

- `spBv1.0/<groupId>/<messageType>/<edgeNodeId>`
- `spBv1.0/<groupId>/<messageType>/<edgeNodeId>/<deviceId>`

Supported message types:

- Node: `NBIRTH`, `NDATA`, `NDEATH`
- Device: `DBIRTH`, `DDATA`, `DDEATH`

Topic identity is not inferred from Sparkplug metrics. It comes only from the MQTT topic.
For the rig thing, witness resolves node topics by matching
`edgeNodeId=<rig>` and `groupId=<town>` to the registered rig thing. For managed
txing/unit things, witness uses the device id segment in the device topic.

## Shadow Projection Model

Witness materializes Sparkplug into `namedShadows.sparkplug.state.reported` with:

- `topic`
  - `namespace`
  - `groupId`
  - `messageType`
  - `edgeNodeId`
  - optional `deviceId`
- `payload`
  - optional `timestamp`
  - optional `seq`
  - `metrics`
- `projection`
  - `observedAt`

Example projected txing shadow:

```json
{
  "state": {
    "reported": {
      "topic": {
        "namespace": "spBv1.0",
        "groupId": "town",
        "messageType": "DDATA",
        "edgeNodeId": "rig",
        "deviceId": "unit-local"
      },
      "payload": {
        "timestamp": 1714380000000,
        "seq": 7,
        "metrics": {
          "redcon": 2,
          "capability": {
            "sparkplug": true,
            "ble": true,
            "power": false
          }
        }
      },
      "projection": {
        "observedAt": 1714380001234
      }
    }
  }
}
```

Metric path rules:

- split both `.` and `/` into nested object path segments
- `redcon` -> `payload.metrics.redcon`
- `capability.ble` -> `payload.metrics.capability.ble`

Capability availability rules:

- each managed device thing has a comma-separated `capabilities` thing attribute
  derived from its device type definition
- SparkplugManager reflects every capability from that attribute as a boolean
  Sparkplug metric named `capability.<name>`
- `true` means the corresponding named shadow or data domain is active and
  current enough for logic to use
- `false` means the corresponding named shadow or data domain is stale and must
  not be used in logic, even if older data metrics are still present from a
  previous `DDATA` merge
- for virtual quad, `capability.simulation` describes live simulator
  availability. The controller-owned `simulation` shadow also holds the
  durable lifecycle record, which readers use at every REDCON level. Its
  watermark and expiry determine whether live reports apply to the current
  session. [Virtual quad readiness](virtual-quadcopter-architecture.md#session-lifecycle-and-readiness)
- on startup and inventory refresh, SparkplugManager initializes declared
  non-`sparkplug` capabilities to `false`; fresh connectivity adapter state can
  raise them to `true`
- if an inventoried device has no current `sparkplug` availability when
  SparkplugManager starts, the manager publishes `DDEATH` once so stale projected
  `DBIRTH` or `DDATA` shadows from a previous process are cleared
- `sparkplug` is special: live `DBIRTH` and `DDATA` may report
  `capability.sparkplug=true`, while `DDEATH` remains the unavailable signal and
  still carries no device metrics
- a later `sparkplug=false` sample from the same local connectivity adapter does
  not override a still-fresh `sparkplug=true` sample from that adapter; the
  manager waits for the existing freshness TTL before publishing `DDEATH` so a
  short BLE scan or reconnect gap does not become a birth/death flap

Agent capability availability:

- Device types opt in through the declared `agent` capability and its normal
  named-shadow mapping. TBot currently opts in.
- SparkplugManager derives `capability.agent` from fresh device authority: true
  for a born device at REDCON 1/2, false otherwise. This enables cloud execution;
  the controller-owned agent shadow records the actual run and errors.
- Agent execution readiness does not participate in physical REDCON selection,
  so startup cannot depend on an agent that is still waiting to launch.
- The controller and runtime require both the registry declaration and projected
  availability. Explicit false revokes execution; missing/invalid availability
  is unverified, and cannot create an inactive-to-active transition.

Capability-owned shadow rule:

- each capability that produces typed data owns its corresponding named shadow
- Sparkplug reflects only availability with `capability.<name>` and lifecycle
  with `redcon`
- a capability component that needs to update its shadow must publish named
  shadow MQTT topics such as
  `$aws/things/<thingName>/shadow/name/<capability>/update`; on standalone
  `raspi` rigs, `txing-ble-connectivity` sends those updates over local IPC and
  `txing-sparkplug-manager` forwards them to AWS IoT Core
- if a capability component needs to read its shadow, it must use the same AWS
  IoT named-shadow MQTT topic model with shadow `/get`, `/get/accepted`, and
  `/get/rejected` topics
- for BLE devices, `txing-ble-connectivity` owns the `ble` named shadow and
  device-domain shadows such as `power` and `weather`
- capability-owned named shadows must contain only required domain fields; they
  must not publish generic bookkeeping fields such as `observedAtMs` or `seq`
- readers that need freshness or ordering for a named shadow should use AWS IoT
  Shadow metadata timestamps and the root shadow `version`

Projection behavior:

- `NBIRTH` and `DBIRTH`
  - replace `payload.metrics`
- `NDATA` and `DDATA`
  - deep-merge changed metrics into existing `payload.metrics`
  - preserve omitted metrics
- `NDEATH` and `DDEATH`
  - replace `payload.metrics` with the actual death payload
  - preserve topic/message metadata and update `projection.observedAt`

Current rig death payload policy:

- `NDEATH` carries `bdSeq` and `redcon=4`
- `DDEATH` carries no device metrics; `payload.metrics` is an empty object in the witness projection
- REDCON 4 is not death. Death is represented only by `NDEATH` or `DDEATH`.

Current device metric policy:

- device `DBIRTH` and `DDATA` carry `redcon` and the complete
  `capability.*` boolean availability surface for the device type
- availability and lifecycle helper metrics such as `bleConnected`,
  `mcpAvailable`, and `mode` are deprecated and must not be published as
  Sparkplug metrics; use `capability.*` and `redcon` instead
- typed data such as `batteryMv` and weather readings must live
  in the corresponding capability-owned named shadows
- command-result metrics such as `redconCommandStatus` still use Sparkplug for
  the current command feedback path; `redconCommandSeq` is the command
  correlation field

Town remains a compatibility exception outside witness ownership:

```json
{
  "state": {
    "reported": {
      "payload": {
        "metrics": {
          "redcon": 1
        }
      }
    }
  }
}
```

### Cloud rig shadow updates

For a registered `cloud` rig, Witness reads the versioned `sparkplug` shadow
seeded at enrollment. Each accepted `NBIRTH` or `NDEATH` replaces the metrics
in **one** conditional update. The update also writes the topic, timestamp,
sequence and observation time. It sets retired fields to null, including
fields nested inside retained objects. A routine census therefore never
temporarily removes `redcon`. A birth that actually omits `redcon` withdraws
readiness. An `NDATA` patch can merge only into a live projection of the
same rig and town. Restoring REDCON 1 requires a fresh, timestamped `NBIRTH`.

Witness orders reports by the publisher's millisecond timestamp. For an
unstamped report, such as a death, it uses the IoT rule's original observation
time. It ignores unstamped claims of REDCON 1.
Older reports and duplicates do not write. At the same timestamp, death takes
precedence over sleep and sleep over wake. The wake acknowledgement and the
immediate census can share a timestamp. Witness keeps the acknowledgement
in either arrival order because the command and census use different sequence
counters. A later census replaces the command fields normally.

On a version conflict Witness rechecks the registration, rereads the shadow
and recomputes ordering and deletions. It stops after five attempts. If the
shadow is missing or unversioned, a read fails or retries run out, Witness
fails the invocation. Consumers still require positive evidence of
readiness. See [Witness verification](components/witness.md#verify-cloud-rig-refreshes).

## Current REDCON Semantics

The root [README](../README.md) is the canonical lifecycle contract. In brief:

- `DDEATH` means the device is unavailable and `redcon` is not defined.
- `DBIRTH` / `DDATA` with `redcon=4` means the device is alive but in the sleep state.
- `NDEATH` means the rig is unavailable and `redcon` is not commandable in the UI.
- `NBIRTH` with `redcon=4` means the rig is reachable and commandable but not
  running full tick/device work.
- `NBIRTH` with `redcon=1` means the rig is running the full active cloud or
  raspi runtime. REDCON 1 is the expected affordable idle-awake posture for
  rigs with no awake managed devices; REDCON 4 remains available for deep sleep
  or maintenance, not as the normal cost-control state.

The born-state REDCON ladder is:

- `REDCON 4`
  - device is in the sleep state
  - BLE GATT is confirmed commandable; the rig keeps the BLE connection open when possible and the MCU advertises again after disconnect
  - unit stack power/D1 is disabled
- `REDCON 3`
  - BLE GATT is confirmed commandable
  - unit stack power/D1 is enabled
  - MCP is not yet available
- `REDCON 2`
  - BLE GATT is confirmed commandable
  - unit stack power/D1 is enabled
  - MCP is available
  - retained video status is not yet ready
- `REDCON 1`
  - BLE GATT is confirmed commandable
  - unit stack power/D1 is enabled
  - MCP is available
  - retained video status is ready and fresh

For the upgraded `unit` rollout, all REDCON levels are declared in the type catalog
so later board/MCP/video v2 capability publication does not require AWS catalog
changes:

- `4 = ["sparkplug", "ble"]`
- `3 = ["sparkplug", "ble", "power"]`
- `2 = ["sparkplug", "ble", "power", "board", "mcp"]`
- `1 = ["sparkplug", "ble", "power", "board", "mcp", "video"]`

The board runtime publishes retained v2 capability state for `board`, `mcp`, and
`video`. SparkplugManager consumes those board-owned retained state messages
directly, but orders them against BLE REDCON evidence. In this contract `power`
means MCU-controlled wakeup power/D1 availability, not MCU power. When newer BLE
state reports REDCON `4` or otherwise reports `power=false`, SparkplugManager
clears `board`, `mcp`, and `video` immediately instead of waiting for the
retained board state to expire. A later board daemon capability state with a
newer observation timestamp can raise board-owned capabilities again; older
board retained state cannot override newer BLE REDCON 4 evidence.
BLE state-read and command-applied capability states carry internal
`metrics.bleRedcon` evidence for this gate; advertisement-only BLE reachability
does not. Advertisement-only samples from any XIAO nRF54L15 MCU device refresh
local scanner identity/freshness and can trigger connection attempts, but they
do not update Thing Shadows or publish `sparkplug=true`, `ble=true`, or other
capability availability.
`capability.ble=true` requires an established GATT session with a successful
state read or command-applied state. `power`, `weather`, and other device-domain
capabilities also require GATT state/measurement evidence. The rig sends REDCON
commands as GATT write-without-response and reports command success only after a
GATT state read confirms the target REDCON. The MCU validates accepted command
payloads, records the target state, and runs wake/sleep hardware side effects,
measurement sampling, and notifications from queued firmware work after the
command is accepted.
Together with BLE `sparkplug`/`ble`/`power` state, upgraded unit devices can
converge through the full REDCON ladder.

Commandable REDCON levels are a txing type capability, exposed as the comma-separated
`redconCommandLevels` thing attribute. Device things get the value from their
device manifest's `redcon_command_levels`; rig things expose `1,4`.
The UI still displays the current Sparkplug REDCON even when that level is not commandable,
but it only enables switching to levels listed for the thing type.

## Convergence Behavior

Rig receives target REDCON only through Sparkplug.

- target rig `NCMD.redcon=4`
  - stop full rig work while keeping the node MQTT session and `NCMD`
    subscription alive
  - publish Sparkplug node `NBIRTH redcon=4`
  - cloud rig disables recurring EventBridge tick work
  - raspi rig stops recurring inventory, per-device MQTT sessions, device
    publications, board retained-state subscriptions, and BLE-driven command
    forwarding
- target rig `NCMD.redcon=1`
  - resume full rig work
  - publish Sparkplug node `NBIRTH redcon=1`
  - cloud rig enables EventBridge and runs the scheduler body once immediately
  - raspi rig resumes inventory, device sessions, board subscriptions, and
    device publication
- target `redcon=4`
  - converge txing to the sleep state
  - publish Sparkplug device `redcon=4`
  - keep BLE connected when possible for idle state and measurement updates
  - clear the in-memory pending REDCON target on convergence
- target `redcon=3`
  - wake txing
  - once unit stack power/D1 is enabled, publish Sparkplug device `redcon=3`
  - if MCP/video conditions later satisfy higher derived levels, actual REDCON may rise naturally to `2` or `1`
  - clear the in-memory pending REDCON target once actual REDCON reaches the commanded REDCON

The current implementation keeps the derived-behavior model rather than making REDCON a strict actuator state machine.

## Deploy Boundary

- `shared/aws` owns the base environment stack and standalone Python admin Lambda stacks.
- `witness/` owns the Sparkplug witness Lambda template, source, and tests.
- `just aws::deploy` deploys the custom-resource Lambda, the `<TXING_AWS_STACK>-aws-base` base stack, and standalone Lambda stacks in dependency order.
- `just aws::deploy-base` deploys only shared environment resources; it does not own runtime Lambda functions.
- `just witness::deploy` deploys the Sparkplug witness Lambda infrastructure, IoT rule, and role with a seeded placeholder bootstrap artifact when needed.
- `just release::publish lambda` publishes release-built runtime Lambda code to existing functions.
