# Distributed AI

**What evidence lets a caller start an operator process, and what gives that process control?** Those decisions can change independently. A device can accept a connection while the operator is still starting. A running process can observe a device without holding its control lease.

## The current operator

On TBot and the virtual quad, a cloud agent can answer a question before the camera starts. Ask whether the device is armed and which mode it is in. The agent checks the model's answer against current MAVLink telemetry before Office makes chat available.

At REDCON-1 the device can send its camera stream directly to GPT-Live. The agent manages the [shared conversation](https://github.com/mparkachov/txing/blob/main/docs/agent-conversation-architecture.md) without receiving video frames. A green camera beside Send indicates that the current view is available to GPT-Live. Office receives a separate stream. Closing the browser leaves the hosted session running, which can incur usage charges.

At REDCON-2 the same conversation can use telemetry while video is paused. The model cannot use an earlier image as evidence of the current view. Device type determines the delegation model and available tools. TBot chat observes status. The virtual quad can also accept simulated flight requests when it has control.

Only one Office window can chat with the agent at a time. After a brief network interruption, the connected window tries to rejoin the same run. It leaves another window's active conversation in place and never resends an interrupted command. [Office chat recovery](https://github.com/mparkachov/txing/blob/main/docs/components/office.md#agent-chat)

## What `capability.agent` tells Office

The metric tells Office whether the device is ready for an agent to operate. To find out whether a particular agent is running or can take control, follow the evidence for that assignment.

| Question | Evidence to inspect |
| --- | --- |
| Does the type support the agent? | The device manifest declares the `agent` capability. |
| Is the device eligible? | A live Sparkplug report carries `capability.agent=true`. |
| Is the cloud run active? | The `agent` shadow identifies a verified running assignment with an unexpired activation. For the virtual quad, the simulator session must also match and remain current. |
| Can chat answer? | The current assignment has fresh evidence of a verified status answer through GPT-Live, its delegation model and MCP. |
| Can the process use a device service? | Check the relevant media or telemetry connection. |
| May it issue control actions? | Check the device's current control authority and lease. |

The cloud controller owns the `agent` shadow. Local runs log locally. The Agent badge requires eligibility, verified cloud execution and current chat readiness. A green badge can coexist with a disconnected video session. The runtime enforcing the lease decides whether a control command may proceed.

When the device goes to sleep, the badge turns gray immediately. Office shows **Shutting down** or **Agent terminating** until the controller verifies that the last run ended or that no agent launched. **Shutdown delayed** means two minutes have passed without confirmation. **Shutdown unverified** means the available records cannot establish shutdown. Check the [Office shutdown indicators](https://github.com/mparkachov/txing/blob/main/docs/components/office.md#verified-shutdown) before assuming cloud work has ended.

On devices with active control, an operator can select **Take control** in Office even when an agent or another operator holds the lease. [Operator takeover](https://github.com/mparkachov/txing/blob/main/docs/components/office.md#operator-takeover) takes effect when the device accepts the request. The previous controller then loses permission to send commands.

!!! example "Eligibility without execution"
    A TBot reaches REDCON-2 and reports agent eligibility. Automatic launches are disabled and its cloud assignment is stopped. The control service can be available while the Agent badge remains inactive.

## Design direction

A future voice option would let an operator speak and listen in the same conversation. It would require explicit microphone consent and preserve the same verification and takeover rules.

## Technical references

| Link | Description |
| --- | --- |
| [Agent graph](ontology/agent.md) | Explore the evidence that distinguishes agent eligibility from verified execution. |
| [capability.ttl](/ontology/capability.ttl) | Turtle definitions of the agent capability and the evidence Office uses for its badge. |
| [Runtime responsibilities](https://github.com/mparkachov/txing/blob/main/docs/components/agent.md#runtime-responsibilities) | See how the C++ runtime handles device sessions, operator actions and hosting. |
| [Agent shadow contract](https://github.com/mparkachov/txing/blob/main/docs/contracts/agent-shadow.md#device-and-office-boundaries) | Check when Office shows a running agent and how control authority is granted. |
