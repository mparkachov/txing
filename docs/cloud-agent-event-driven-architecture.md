# Event-driven cloud agents at REDCON 4

[Implementation milestone](https://github.com/mparkachov/txing/milestone/15)

## Idle and hosting contract

After the last cloud agent has drained and its terminal status is published, the agent controller and the Witness shutdown watch do zero recurring work. A new device lifecycle event resumes reconciliation for that Thing. Invocations caused by real activity on other devices remain attributable to those devices. Measure the idle contract with the cloud rig at REDCON 4 and with the rig awake and its devices stopped.

The virtual-quad simulator runs in a standard ARM64 Lambda with a 900-second hard timeout. Its shadow notifications and asynchronous failure route own simulator cleanup. The shared TBot and virtual-quad agent controller still manages one disposable MicroVM per authorized run. A stopped agent releases control, loses its usable endpoint and reaches terminal VM state. The agent uses active hosting with automatic suspend and resume disabled. The C++ controller owns the `agent` shadow and the Go Witness retains independent stop-only authority.

[Simulator architecture](virtual-quadcopter-architecture.md) · [Agent operation](components/agent.md#cloud-operation) · [Agent shadow contract](contracts/agent-shadow.md) · [Witness shutdown watch](components/witness.md#agent-shutdown-watch)

## Lifecycle events and activation budgets

Use committed device `sparkplug` shadow document events to wake the controller. Route actionable readiness, inactive and death observations for TBot and virtual quad. Filter out rig `NBIRTH`, intermediate metric clearing and unchanged inactive observations. Keep the first valid inactive observation available to the controller. Use Thing name prefixes for routing and verify the current registry declaration and lifecycle inside the controller. Capture both rule delivery failures and failed asynchronous executions with enough versioned event identity for replay. Duplicate or out-of-order deliveries must preserve current authority and deadlines.

The TBot controller must verify an inactive-to-ready transition before granting a new activation. Compute its budget from the earlier of the transition's Sparkplug source time and Witness ingest time. Use the timestamp of the verified transition on every replay and use current state to decide whether the activation can still start. Preserve the configured 1–3000 second maximum and the original cutoff across replacements and release changes. Record first inactive evidence at enrollment or enablement through a targeted observation. A verified wake after hours at REDCON 4 therefore starts with a fresh budget. Virtual quad keys its activation by the simulator session ID. Fresh MAVLink readiness at REDCON 2 starts the agent, and the simulator's startup and flight deadlines bound runtime authority.

## Run-specific reconciliation

Persist the run reservation, exact launch request, and idempotency identity through the existing conditional shadow write. Arm one-time controller follow-up and independent Witness deadline work before dispatching `RunMicrovm`. Schedule events identify the Thing, activation, run and due time. Verify current assignment before acting, make timer creation and delivery idempotent, and surface both delivery and execution failures for replay. A launch whose recovery cannot be armed must stay undispatched.

Keep fast startup handling and active verification scoped to the recorded run. Rearm follow-up only while a launch, active run or unresolved shutdown needs work. Use the saved token and request for an ambiguous launch retry while the activation remains authorized. Once fenced, resolve an unknown VM identity through authenticated runtime identity when available and use the saved hosting cutoff and scoped inventory to resolve any remaining uncertainty. Late work can resolve only its own VM and cannot replace or clear a newer assignment. Confirm terminal state, publish final status and stop rearming checks. Use the recorded run and VM identity to discard stale callbacks before further work.

Witness handles the identified run after the first recorded stop time or activation deadline and the existing two-minute grace. The deadline must remain actionable if the controller fails. Witness re-reads the assignment before terminating and retains healthy assignments. Remove its per-projection agent lookup and the two fleet-wide minute schedules. Use the controller as the launch authority for the dedicated image. Operator-launched VMs require manual cleanup. A targeted ambiguous-launch investigation and an operator drain may inspect the dedicated image inventory.

[Scheduler timing and one-time schedules](https://docs.aws.amazon.com/scheduler/latest/UserGuide/schedule-types.html) · [MicroVM terminal states](https://docs.aws.amazon.com/lambda/latest/dg/microvms-how-it-works.html)

## Cutover and verification

Use one REDCON 4 maintenance window for the agent and Witness releases. Drain agents on both device types, verify terminal inventory across the dedicated image's versions and preserve activation history. Apply the compatible release and stack updates, record an inactive observation for existing TBots, and verify the recurring agent and Witness schedules are absent before returning to service. Keep the prior release and stack parameters for a drain-first rollback.

Exercise a TBot wake after more than 50 minutes idle, a full virtual-quad start and stop on standard Lambda, and duplicate readiness, lost launch response, missed stop event, failed controller and late callback cases. Verify a known VM reaches terminal state after shutdown and an old callback cannot alter a replacement. Use a 24-hour soak at REDCON 4 and a 30-minute check with the rig awake and its devices stopped. Verify zero recurring controller or Witness repair invocations and zero agent-driven IoT registry and shadow calls after drain. Compare account billing with the observed post-simulator-cutover baseline of about $0.48 per day in Frankfurt on November 27–28, 2026, using IoT usage types and CloudWatch counts to account for shared rig traffic.
