# Concept

**Which components must keep running when the device has no work?**

Start with a remote camera. A caller needs to request a live view even when the main board is off. If the command receiver runs only on that board, powering it down removes the very path needed to wake it.

## Watch and action links

A **layer** does the work. A **link** carries the messages that work requires. The watch and action links can share hardware if the watch path still works while the action layer sleeps.

| Role | Work it carries | Example on `unit` |
| --- | --- | --- |
| **Watch link** | Wake requests, small reports and evidence that the device is reachable | A Bluetooth Low Energy (BLE) connection between the rig and the microcontroller (MCU) |
| **Action link** | Higher-bandwidth work such as video and interactive control | The powered board uses Wi-Fi for control and media services |

Every txing needs a watch link. A weather station that only sends periodic measurements can operate entirely over that link. An action link is optional.

!!! example "A useful design test"
    Switch off the most expensive component in your proposed design. Trace how the next command reaches the device and how the caller learns that it succeeded. Any missing step identifies a dependency that belongs on the watch path or needs a different power policy.

## Town, rig and txing

| Role | Responsibility |
| --- | --- |
| **Town** | Groups rigs within one management boundary. |
| **Rig** | Coordinates managed txings, reaches their watch links and publishes lifecycle reports. |
| **Txing** | Performs the field work. On `unit`, the MCU and the switchable board belong to one txing. |

The current installation maps a town to a dedicated AWS account. The pattern leaves the provider open. A different implementation could keep the same responsibilities and use a different registry, messaging system or radio.

On the camera path, the operator uses **Office**, the web client. The rig receives the wake request and talks to the MCU. **Witness** records the rig's reports so Office can show what happened. The [message flow](industry-standards.md) explains who owns each update.

## Cost of staying reachable

A watch receiver still draws power. A rig still needs a way to receive commands. Compare the energy saved during idle periods with the energy and delay of repeated startups. A system that spends most of its time streaming may gain little from switching the action layer off.

[Explore the txing graph](maps/txing.html){ .md-button .md-button--primary }
[txing.ttl](/ontology/txing.ttl){ .md-button }

[The two links](https://github.com/mparkachov/txing/blob/main/README.md#the-two-links) · [Pattern and hierarchy](https://github.com/mparkachov/txing/blob/main/README.md#hierarchy)
