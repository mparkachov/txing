# Distributed AI

**What evidence lets a caller start an operator process, and what gives that process control?** Those decisions can change independently. A device can accept a connection while the operator is still starting. A running process can observe a device without holding its control lease.

## The current operator

The txing agent is a C++ operator runtime. It can run locally on macOS or in an AWS MicroVM. It receives telemetry and encoded video. The current operator supports observation and explicit manual MAVLink control for TBot and the virtual quad. It counts encoded frames and forwards telemetry. Model inference, video decoding and autonomous driving remain outside its current responsibilities.

## What `capability.agent` tells Office

The metric tells Office whether the device is ready for an agent to operate. To find out whether a particular agent is running or can take control, follow the evidence for that assignment.

| Question | Evidence to inspect |
| --- | --- |
| Does the type support the agent? | The device manifest declares the `agent` capability. |
| Is the device eligible? | A live Sparkplug report carries `capability.agent=true`. |
| Is the cloud run active? | The `agent` shadow identifies a verified running assignment with an unexpired activation. For the virtual quad, the simulator session must also match and remain current. |
| Can the process use a device service? | Check the relevant media or telemetry connection. |
| May it issue control actions? | Check the device's current control authority and lease. |

The cloud controller owns the `agent` shadow. Local runs log locally. Office combines eligibility with verified cloud execution for its Agent badge. A green badge can coexist with a disconnected video session. The runtime enforcing the lease decides whether a control command may proceed.

!!! example "Eligibility without execution"
    A TBot reaches REDCON-2 and reports agent eligibility. Automatic launches are disabled and its cloud assignment is stopped. The control service can be available while the Agent badge remains inactive.

## Design direction

The longer-term goal is to start inference when a task justifies its cost. On-device inference can avoid transmitting raw observations. Remote inference can provide more compute when connectivity and latency allow it. A design must also specify what happens when the connection drops during a decision.

## Technical references

| Link | Description |
| --- | --- |
| [Agent graph](ontology/agent.md) | Explore the evidence that distinguishes agent eligibility from verified execution. |
| [capability.ttl](/ontology/capability.ttl) | Turtle definitions of the agent capability and the evidence Office uses for its badge. |
| [Runtime responsibilities](https://github.com/mparkachov/txing/blob/main/docs/components/agent.md#runtime-responsibilities) | See how the C++ runtime handles device sessions, operator actions and hosting. |
| [Agent shadow contract](https://github.com/mparkachov/txing/blob/main/docs/contracts/agent-shadow.md#device-and-office-boundaries) | Check when Office shows a running agent and how control authority is granted. |
