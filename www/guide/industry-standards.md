# Industry standards

**Who can issue a command, and whose report establishes the result?**

Three records can describe the same operation. Office sends a command, the rig reports observed state, and Witness stores a projection of that report. A client reconnecting after a network interruption can read the projection without issuing the command again.

## MQTT and Sparkplug

The reference implementation uses MQTT topics and Sparkplug lifecycle conventions. A town supplies the group ID. A rig is an edge node. Each managed txing is a device under that node. The following mapping describes the project's protocol choices and does not claim full Sparkplug conformance.

| Purpose | Rig | Managed txing |
| --- | --- | --- |
| Establish a session | `NBIRTH` | `DBIRTH` |
| Update metrics | `NDATA` | `DDATA` |
| End availability | `NDEATH` | `DDEATH` |
| Request readiness | `NCMD` | `DCMD` |

For a managed device, Office publishes the writable `redcon` metric to the command topic. The rig publishes the device's observations on the corresponding report topics. For example, a camera wake request and a subsequent data report use these two MQTT topics.

```text
spBv1.0/<town>/DCMD/<rig>/<device>
spBv1.0/<town>/DDATA/<rig>/<device>
```

A report identifies its subject through the topic. Interpret the message type before reading a metric. The rig's `NDEATH` can carry `redcon=4` even though the rig is unavailable. A live rig at the same numeric level can still accept a command.

## AWS IoT and the read model

An AWS IoT named shadow is a stored JSON document associated with a registry entry. The **rig** owns lifecycle reports for itself and its managed devices. **Witness** receives them through an AWS IoT rule and is the sole writer of the `sparkplug` named shadow.

For a managed device, `DBIRTH` establishes a fresh set of metrics, `DDATA` updates them and `DDEATH` clears them. **Office** reads this projection over the shadow APIs. To change readiness, it publishes a Sparkplug command over MQTT. Writing a target into the shadow would bypass the rig's command path.

The current system requires AWS for end-to-end operation. Hosting a rig or simulated device in AWS is a separate use of the provider. A physical rig still uses shared platform services.

!!! example "A failed session"
    A `DDEATH` report ends availability even if the previous payload showed full readiness. The device needs a new birth before a caller can rely on another live readiness value.

[Explore lifecycle messages](maps/lifecycle.html){ .md-button .md-button--primary }
[lifecycle.ttl](/ontology/lifecycle.ttl){ .md-button }
[aws.ttl](/ontology/aws.ttl){ .md-button }

[Lifecycle contract](https://github.com/mparkachov/txing/blob/main/docs/sparkplug-lifecycle.md#authority-and-ownership) · [Witness](https://github.com/mparkachov/txing/blob/main/docs/components/witness.md#responsibilities)
