# Industry standards

**Which parts of a wake request come from industry standards?**

txing aims to follow published specifications strictly so developers can reuse existing clients and tools. For a camera wake request, the standards define how to address, encode and deliver the command. txing defines what the requested readiness level means.

## MQTT and Sparkplug

[MQTT 5.0](https://docs.oasis-open.org/mqtt/mqtt/v5.0/os/mqtt-v5.0-os.html) defines how clients publish messages and subscribe to topics. [Eclipse Sparkplug 3.0](https://sparkplug.eclipse.org/specification/version/3.0/) builds on MQTT by defining the topic structure, payload format and lifecycle messages for edge nodes and their devices.

In txing, a town supplies the Sparkplug group ID. A rig acts as the edge node and each managed txing is a device under that node.

| Purpose | Rig | Managed txing |
| --- | --- | --- |
| Establish a session | `NBIRTH` | `DBIRTH` |
| Update metrics | `NDATA` | `DDATA` |
| End availability | `NDEATH` | `DDEATH` |
| Send a command | `NCMD` | `DCMD` |

Sparkplug defines the `DCMD` and `DDATA` message types. txing defines the `redcon` metric and its [four readiness levels](military-readiness.md#four-live-postures). To prepare a camera for live video, Office publishes `redcon=1` on the `DCMD` topic. The rig reports observed changes on the `DDATA` topic.

```text
spBv1.0/<town>/DCMD/<rig>/<device>
spBv1.0/<town>/DDATA/<rig>/<device>
```

!!! note "Sparkplug compatibility"
    The current implementation differs from Sparkplug 3.0 in [several documented ways](https://github.com/mparkachov/txing/issues/227). For example, the [Sparkplug specification](https://sparkplug.eclipse.org/specification/version/3.0/documents/sparkplug-specification-3.0.0.pdf#page=31) allows only the `bdSeq` metric in `NDEATH`. The rig also sends `redcon=4`. Check the message type first. `NDEATH` means the rig is unavailable, while `NBIRTH` with `redcon=4` describes a live rig that can accept commands.

## AWS IoT and the read model

The reference implementation uses [AWS IoT Core](https://docs.aws.amazon.com/iot/latest/developerguide/what-is-aws-iot.html) as its MQTT broker. The [Device Shadow service](https://docs.aws.amazon.com/iot/latest/developerguide/iot-device-shadows.html) stores each named shadow as a [JSON](https://www.rfc-editor.org/rfc/rfc8259.html) document associated with a registry entry. A client can read the last reported state after reconnecting without issuing the command again.

The **rig** publishes lifecycle reports for itself and its managed devices. An [AWS IoT rule](https://docs.aws.amazon.com/iot/latest/developerguide/iot-rules.html) delivers them to **Witness**, the sole writer of the `sparkplug` named shadow for each rig and device.

For a managed device, `DBIRTH` establishes a fresh set of metrics, `DDATA` updates them and `DDEATH` clears them. **Office** reads this projection over the shadow APIs. To change readiness, it publishes a Sparkplug command over MQTT. Writing a target into the shadow would bypass the rig's command path.

The current system requires AWS for end-to-end operation. Hosting a rig or simulated device in AWS is a separate use of the provider. A physical rig still uses shared platform services.

!!! example "A failed session"
    A `DDEATH` report ends availability even if the previous payload showed full readiness. The device needs a new birth before a caller can rely on another live readiness value.

## Least privilege and repeatable deployment

[Least privilege](https://docs.aws.amazon.com/IAM/latest/UserGuide/best-practices.html) means granting each component only the access it needs. For [video signaling](https://docs.aws.amazon.com/service-authorization/latest/reference/list_kinesis-video-streams.html), the Office role allows `ConnectAsViewer` and the camera board's role allows `ConnectAsMaster`.

The repository keeps these policies and the IoT rules in versioned [AWS CloudFormation](https://docs.aws.amazon.com/AWSCloudFormation/latest/UserGuide/Welcome.html) templates. [`just aws::deploy`](https://github.com/mparkachov/txing/blob/main/docs/aws.md#bring-up-order) applies the stacks in dependency order, so each town can reuse the same infrastructure definitions with its own settings.

## Technical references

| Link | Description |
| --- | --- |
| [Lifecycle graph](ontology/lifecycle.md) | Explore which Sparkplug messages establish, update or end a live session. |
| [lifecycle.ttl](/ontology/lifecycle.ttl) | Turtle definitions of rig and device lifecycles, message types and availability. |
| [aws.ttl](/ontology/aws.ttl) | Turtle definitions of AWS accounts, IoT things, named shadows and hosting roles. |
| [Lifecycle contract](https://github.com/mparkachov/txing/blob/main/docs/sparkplug-lifecycle.md#authority-and-ownership) | Check which component publishes each report and who can update the stored state. |
| [Witness](https://github.com/mparkachov/txing/blob/main/docs/components/witness.md#responsibilities) | Follow a Sparkplug report through the AWS IoT rule to the named shadow. |
