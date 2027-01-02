# Witness

Witness is the Go Sparkplug projection Lambda deployed by the standalone
`witness/` stack.

## Responsibilities

- subscribe to Sparkplug MQTT through an IoT topic rule
- project Sparkplug topic identity and payload metrics into the `sparkplug` named shadow
- keep the AWS-side lifecycle read model separate from the live Sparkplug publisher
- provide independent [agent shutdown repair](#agent-shutdown-watch)

Witness is the only authority that writes the `sparkplug` named shadow for
rig and unit Things. For registered cloud rigs, Witness commits each
[birth or death in a single shadow version](../sparkplug-lifecycle.md#cloud-rig-shadow-updates).

## Agent shutdown watch

Witness provides independent stop-only repair for the shared cloud agent. The
C++ controller handles prompt shutdown and owns the `agent` named shadow.
Both stacks use the same dedicated Frankfurt MicroVM image.

A committed stopping transition schedules one check for the recorded Thing,
activation and run. The controller also arms a separate deadline callback
before it dispatches the launch. Witness uses the earlier of the matching
run's persisted deadline and its first off time, then applies the existing
120-second grace. The platform schedule rounds the check up to a full minute.
A legacy off assignment can use the lifecycle-state metadata timestamp if its
first stopping time is missing. Sparkplug projections proceed independently of
the stop watch.

Witness verifies the scoped image and VM identity and re-reads the current
assignment before requesting termination. A replaced run or a healthy current
assignment cancels the stale request. Witness can describe and terminate
compute and schedule its next grace check. The controller handles launch,
unknown launch identity recovery and final shadow publication. The platform
hosting limit bounds ambiguous compute if the controller is unavailable.
After Witness requests termination the existing controller follow-up must
still verify the outcome and record [shutdown evidence](../contracts/agent-shadow.md#verified-shutdown).
Witness never delays the device sleep projection to wait for this result.

The `AgentWatchFailureQueueUrl` stack output identifies the queue for failed
stop-rule deliveries, Scheduler deliveries and Lambda executions. Replay the
original run identity after investigating a failure. A missing or unreadable
VM identity requires controller recovery or manual inspection. Operators
handle cleanup of MicroVMs launched manually on the dedicated image.

[Agent shadow contract](../contracts/agent-shadow.md) · [Event-driven design](../cloud-agent-event-driven-architecture.md)

## Deploy

Create or update the witness Lambda stack:

```bash
just witness::deploy
```

To configure the independent watch, run the deployment manually with the
existing environment and dedicated image name:

```sh
just witness::deploy <environment-stack> <agent-image-name>
```

The first deployment defaults the image to `disabled`; later deployments that
omit it preserve the existing CloudFormation parameter. Publish a new shared
`lambda` release for witness source changes before enabling the watch. Deploy the matching agent controller release with
the deadline callback and the persisted `stopRequestedAt` field.

The shared Lambda release workflow publishes release-built runtime code to AWS.
[Lambda publisher setup and manual recovery](../artifacts.md#lambda-artifacts)

`witness::deploy` creates the shared Lambda artifact bucket when needed and
seeds a placeholder `lambda/txing-witness-lambda/current/bootstrap.zip` object
before creating the function. CloudFormation uses this placeholder for bootstrap.
Production code comes from GitHub release assets.

The deeper projection semantics are documented in:

- [Sparkplug lifecycle](../sparkplug-lifecycle.md)
- [Unit thing shadow model](../../devices/unit/docs/thing-shadow.md)
- [Unit device-rig shadow contract](../../devices/unit/docs/device-rig-shadow-spec.md)

## Verify cloud rig refreshes

Run `just witness::test` from the repository root. The cloud rig tests check
every accepted document, including nested removals, stale deliveries, the
wake acknowledgement and conflicting writes. The enrollment shadow must
exist before the first census.

For live verification, use the standard virtual quad and a single Witness
writer. Subscribe read-only to the parent rig's
`$aws/things/<rig>/shadow/name/sparkplug/update/documents` before starting
the quad. Compare the previous and current versions across at least two
scheduled censuses while Office is in View only. Verify each new birth
advances the source timestamp and retains REDCON 1. Check consecutive
versions so that a later successful read cannot hide an incomplete update.

Confirm the simulator session, agent assignment, Office peers and direct
GPT-Live connection persist. Check fresh MAVLink, advancing video receiver
reports and a verified status reply after the refreshes. Stop the quad and confirm shutdown. Preserve only sanitized outcomes, release identities and shadow versions. Use the
[Office diagnostics procedure](office.md#troubleshooting-a-disconnect)
for per-viewer checks.

## Verify shutdown repair

In a drained acceptance environment, start one controller-recorded agent with
enough hosting time to observe cleanup. Exercise early shutdown with a
committed off assignment and deadline shutdown with the controller
unavailable. Confirm Witness requests termination after the grace period, the
VM reaches terminal state and the controller publishes final status after it
recovers. Replay the old run's callback after a replacement and confirm the new
VM stays assigned and active. Confirm drained periods and ordinary Sparkplug
projections generate no Witness agent shadow reads.

[Agent live verification](agent.md#validation-and-known-limitations)
