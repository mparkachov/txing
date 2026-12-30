# Artifacts

This document describes release artifacts and channels. Host installation steps
live with the owning component:

- board install and maintenance: [Board](./components/board.md)
- rig install and maintenance: [Rig](./components/rig.md)

## Terminology

In this repository, a release **build** creates immutable artifacts, a
CloudFormation **deploy** creates or updates AWS infrastructure, and a release
**publish** promotes already-built artifacts to an existing runtime target.
For example, `just aws::deploy`, `just witness::deploy`, and
`just cloud-mcu::deploy` are AWS CloudFormation deploys, while
`just release::publish lambda` updates existing Lambda functions from a
`lambda-v*` release and `just release::publish rig` updates a physical rig host
from a `rig-v*` release.

## Release

Release artifacts are split by component. Each component has a committed
semantic version under `release/versions/`, and artifact-producing components
publish normal GitHub Releases with component-prefixed tags:

- rig: `release/versions/rig` publishes `rig-vX.Y.Z`
- agent: `release/versions/agent` publishes `agent-vX.Y.Z`
- Lambda: `release/versions/lambda` publishes Go runtime Lambda artifacts as
  `lambda-vX.Y.Z`
- unit: `release/versions/unit` publishes `unit-vX.Y.Z`
- tbot: `release/versions/tbot` publishes `tbot-vX.Y.Z`
- cyberbrick: `release/versions/cyberbrick` publishes `cyberbrick-vX.Y.Z`
- shared KVS master: `release/versions/kvs-master` publishes
  `kvs-master-vX.Y.Z`
- office: `release/versions/office` tracks office version metadata only

A push to `main` that changes a component's version file starts its release
workflow. To start a release manually, run `just release::build <component> [ref]`.
Each workflow reads its component version file, rejects an existing tag or
release, and checks that the version is newer than that component's last tag.
Cloudflare Pages builds and publishes office from Git.

Agent releases publish `txing-agent-release-linux-arm64.zip`, containing the
prebuilt C++ MicroVM runtime with its pinned Python MCP server, dependency-packaged `provided.al2023` controller,
source/dependency/base provenance and checksums. `just agent::deploy` creates
the initial disabled infrastructure. The GitHub workflow invokes the AWS
publisher. It uploads an immutable S3 package, waits for a successful image
build and selects it for later launches. It preserves the deployed template,
running versions and activation gates. Apply [infrastructure changes](components/agent.md#upgrade-an-existing-agent-stack)
separately. Reserve `just agent::publish <version>` for manual recovery.
Publication retains the two newest successful image versions and their
S3 bundles. The model comes from the type catalog and the controller reads the per-Thing
secret after restore. Preserve compatible device and Office releases for
[rollback](components/agent.md#agent-capability-rollout). [Agent publication](components/agent.md#publish-a-release)

Rig releases publish these Linux `aarch64` assets:

```text
txing-sparkplug-manager-linux-aarch64.tar.gz
txing-ble-connectivity-linux-aarch64.tar.gz
txing-thread-connectivity-linux-aarch64.tar.gz
```

Unit releases publish these Linux `aarch64` assets:

```text
txing-unit-daemon-linux-aarch64.tar.gz
txing-unit-hardware-worker-linux-aarch64.tar.gz
```

TBot releases publish these Linux `aarch64` assets:

```text
txing-tbot-daemon-linux-aarch64.tar.gz
txing-tbot-mavlink-linux-aarch64.tar.gz
txing-tbot-ardupilot-linux-aarch64.tar.gz
```

Cyberbrick releases publish these Alpine Linux `aarch64` assets:

```text
txing-cyberbrick-daemon-linux-aarch64.tar.gz
txing-cyberbrick-mavlink-linux-aarch64.tar.gz
txing-cyberbrick-ardupilot-linux-aarch64.tar.gz
```

The shared KVS master release publishes one Alpine Linux `aarch64` asset used
unchanged by both board device types:

```text
txing-board-kvs-master-linux-aarch64.tar.gz
```

Cyberbrick releases also publish the corresponding patched ArduPilot source:

```text
txing-cyberbrick-ardupilot-source.tar.gz
```

TBot releases also publish the corresponding patched ArduPilot source:

```text
txing-tbot-ardupilot-source.tar.gz
```

Lambda releases publish these Linux `aarch64` assets:

```text
txing-witness-lambda-linux-aarch64.zip
txing-cloud-rig-lambda-linux-aarch64.zip
txing-cloud-mcu-lambda-linux-aarch64.zip
txing-virtual-quad-lambda-linux-aarch64.zip
```

Each `.tar.gz` archive contains one root-level executable with the same command
name, except TBot and Cyberbrick ArduPilot which also contain their tracked
defaults files. Each runtime Lambda `.zip` contains a root-level Go executable named
`bootstrap` for the `provided.al2023` arm64 runtime. The virtual-quad ZIP also
contains its ARM64 simulator and native runtime dependencies. Lambda bootstrap
executables are built with `CGO_ENABLED=0` and are static.
The Unit, TBot, Cyberbrick, and shared KVS workflows each resolve the current
stable Alpine ARM64 image at the start of the release and use the selected
digest for building and smoke testing. The Go daemons, Unit hardware worker,
and TBot/Cyberbrick MAVLink services are fully static musl binaries that run
on Debian and Alpine hosts. The shared KVS master dynamically links musl and
the selected branch's libcamera. Its release notes record the Alpine version,
image digest, and libcamera package. The workflows verify the linkage of
the exact stripped executable placed in each archive with
`release/scripts/assert-board-musl.sh` (static: no ELF interpreter;
musl-dynamic: musl interpreter, fully resolved libraries, installed libcamera
SONAMEs) and then execute every packaged binary in the userlands it must
support (`debian:trixie` and Alpine for static binaries, Alpine for
the KVS master) before anything is published.

Release rollout flow:

1. Bump the intended component version locally.
2. Apply any AWS infrastructure updates the new runtime code depends on before
   starting the release.
3. Push the version bump and code to `main` to start the release workflow. To
   release from another branch, push it and run
   `just release::build <component> <branch>`.
4. For a Lambda release, the workflow publishes runtime Lambda code to AWS
   after uploading the release assets. [Lambda publisher setup](#lambda-artifacts)
5. If a rig needs new binaries, publish it with `just release::publish rig`.
   Boards still update manually from a root shell with writable root and
   root-owned `mise upgrade`, followed by validation and an explicit restart of
   only the affected OpenRC services.

For a shared KVS change, include the `kvs-master` version bump in the push to
`main`.

```bash
just release::bump kvs-master X.Y.Z
```

No Unit, TBot, Cyberbrick, AWS, or Lambda release/deploy is required unless that
component also changed.

Host `latest` resolution is component-specific: rig mise configs use
`version_prefix = "rig-v"`, device board configs use `version_prefix = "unit-v"`
`, `version_prefix = "tbot-v"`, or `version_prefix = "cyberbrick-v"`, and their shared KVS tool uses
`version_prefix = "kvs-master-v"`. This is
forward-only operator state; manually replace old host configs that do not
include the appropriate prefix before relying on `latest`.

## Lambda Artifacts

The `Release lambda` workflow publishes the public release to the existing
Witness, cloud rig, cloud MCU, and virtual-quad Lambda functions. Set up the
AWS publisher once in an environment with all four runtime functions before
starting the workflow.

1. Run `just aws::deploy` from the intended AWS environment.
2. Copy `ReleasePublisherFunctionUrl` from the Outputs of the
   `<TXING_AWS_STACK>-aws-publish-release` CloudFormation stack.
3. In GitHub, open **Settings → Secrets and variables → Actions → Variables**
   and set the repository variable `LAMBDA_PUBLISH_URL` to the copied URL.

The Function URL is public. Anyone with the URL can trigger publication of
the current `lambda-v*` release. AWS uses the publisher's configured repository
and function names. GitHub Actions sends the release tag over HTTPS without AWS
credentials. [Function URL access](https://docs.aws.amazon.com/lambda/latest/dg/urls-auth.html)

For the first automatic publish, bump `release/versions/lambda` and push the
bump to `main`. The **Publish runtime Lambda code to AWS** job logs the
confirmed tag and all four updates.
The workflow can succeed only after AWS confirms the code updates. For first-run
verification, compare `CodeSha256` from `aws lambda get-function-configuration`
for each function with `openssl dgst -sha256 -binary "$zip" | openssl base64 -A`
for its downloaded release ZIP. Check `version=<release version> cold_start=true`
in CloudWatch after the functions run again.

If the AWS job fails after GitHub publishes the release, rerun the failed job
while its release is current. Updates completed before a failure can already be
serving the released code. For manual bootstrap or recovery, run this command
with the AWS CLI credentials in the operator shell.

```bash
just release::publish lambda
```

`release::publish lambda` invokes the same AWS publisher. The default `latest`
resolves to the newest `lambda-v*` component release. Explicit `lambda-vX.Y.Z`
and bare `X.Y.Z` references select the Lambda stream. Exact legacy `vX.Y.Z`
references are available for manual rollback to old combined releases. The
publisher downloads the public GitHub release ZIPs, uploads them to the Lambda
artifact bucket, and updates the functions' `$LATEST` code.
Runtime Lambda CloudFormation deploy recipes seed placeholder bootstrap zips so
first-time stack creation does not depend on release artifacts already being
uploaded. Admin Lambda CloudFormation deploy recipes package the current Python
source into each standalone admin Lambda stack. That admin Python package is not
semver-release managed. CloudFormation receives the content-addressed
`cfn/aws-admin/<sha>.zip` key during stack deployment.

## Board Assets

### Unit board

Unit boards install two Unit release assets plus the shared KVS asset with
root-owned `mise`:

```text
txing-unit-daemon-linux-aarch64.tar.gz
txing-unit-hardware-worker-linux-aarch64.tar.gz
txing-board-kvs-master-linux-aarch64.tar.gz
```

Installed commands:

```text
txing-unit-daemon
txing-unit-hardware-worker
txing-board-kvs-master
```

The root-owned runtime layout is:

```text
/root/.config/txing/unit-daemon/daemon.env
/root/.config/txing/unit-daemon/AmazonRootCA1.pem
/root/.config/txing/unit-daemon/certificate.arn
/root/.config/txing/unit-daemon/certificate.pem.crt
/root/.config/txing/unit-daemon/private.pem.key
/root/.config/txing/unit-daemon/public.pem.key
/root/.config/mise/conf.d/txing-unit-daemon.toml
/root/.local/share/mise/installs/txing-unit-daemon/latest/txing-unit-daemon
/root/.local/share/mise/installs/txing-board-kvs-master/latest/txing-board-kvs-master
/root/.local/share/mise/installs/txing-unit-hardware-worker/latest/txing-unit-hardware-worker
/root/.local/share/mise/installs/txing-unit-daemon/
/root/.local/share/mise/installs/txing-board-kvs-master/
/root/.local/share/mise/installs/txing-unit-hardware-worker/
/etc/init.d/txing-unit-daemon
/etc/init.d/txing-unit-kvs-master
/etc/init.d/txing-unit-hardware-worker
```

The `daemon.env` file is a POSIX shell-compatible environment file rendered from
`devices/common/daemon.env.template`. It contains daemon-owned `TXING_*`
runtime defaults for video, capabilities, CloudWatch, hardware-worker socket
configuration, and motor control. The Go daemon consumes the daemon/cloud/video
keys. The hardware worker consumes the `TXING_HARDWARE_WORKER_*` and
`TXING_MOTOR_*` keys when its OpenRC service loads the same root-owned env file.
Track power trim uses numeric percentage keys such as
`TXING_MOTOR_LEFT_TRACK_POWER_PERCENT=100` and
`TXING_MOTOR_RIGHT_TRACK_POWER_PERCENT=98`; omit the `%` sign.
Certificate paths are omitted by default; the daemon derives colocated
certificate paths from the loaded `daemon.env` directory.

Current Unit assets follow the board linkage contract: `txing-unit-daemon` and
`txing-unit-hardware-worker` are fully static musl binaries that run on both
Raspberry Pi OS (Debian) and Alpine boards, while `txing-board-kvs-master` is
dynamically linked against musl and stock libcamera from the selected Alpine
branch. It runs on compatible Alpine boards.
Existing Debian boards stay pinned to the legacy per-device KVS master until
they are reimaged to Alpine; that frozen layout is documented separately in
[Board (Debian, frozen)](./components/board-debian-frozen.md).

OpenRC starts the three root-owned binaries from mise's `latest` install paths.
The daemon owns the local BoardVideoBridge gRPC socket, the hardware worker owns
the hardware socket, and the KVS service connects them using the Unit runtime
identity. Restarts do not invoke mise or call GitHub and do not depend on
generated shims.
Publishing a new GitHub Release does not upgrade a board automatically. Release
does not upgrade a board; the operator must log in to the board, switch to
root, run `root-rw`, run root-owned `mise upgrade`, verify versions, sync, and
restart only the affected OpenRC services.

### TBot board

TBot boards install three TBot release assets plus the shared KVS asset with
root-owned `mise`:

```text
txing-tbot-daemon-linux-aarch64.tar.gz
txing-tbot-mavlink-linux-aarch64.tar.gz
txing-tbot-ardupilot-linux-aarch64.tar.gz
txing-board-kvs-master-linux-aarch64.tar.gz
```

The TBot release also publishes
`txing-tbot-ardupilot-source.tar.gz` as the exact patched-upstream provenance
for its ArduPilot binary, production defaults, and diagnostic logging overlay;
the source archive is not installed on the board. Installed commands are
`txing-tbot-daemon`,
`txing-tbot-mavlink`, `txing-tbot-ardupilot`, and
`txing-board-kvs-master`.

The root-owned runtime layout is:

```text
/root/.config/txing/tbot-daemon/daemon.env
/root/.config/mise/conf.d/txing-tbot-daemon.toml
/root/.config/mise/conf.d/txing-tbot-ardupilot.toml
/root/.local/share/mise/installs/txing-tbot-daemon/latest/txing-tbot-daemon
/root/.local/share/mise/installs/txing-tbot-mavlink/latest/txing-tbot-mavlink
/root/.local/share/mise/installs/txing-tbot-ardupilot/latest/txing-tbot-ardupilot
/root/.local/share/mise/installs/txing-tbot-ardupilot/latest/txing-tbot-ardupilot.defaults.parm
/root/.local/share/mise/installs/txing-tbot-ardupilot/latest/txing-tbot-ardupilot.diagnostic.parm
/root/.local/share/mise/installs/txing-board-kvs-master/latest/txing-board-kvs-master
/etc/init.d/txing-tbot-ardupilot
/etc/init.d/txing-tbot-mavlink
/etc/init.d/txing-tbot-daemon
/etc/init.d/txing-tbot-kvs-master
```

OpenRC enables the four services in ArduPilot, MAVLink, daemon, and KVS-master
dependency order. ArduPilot is the only TBot motor owner; MAVLink owns its
loopback flight-controller socket and the daemon-owned WebRTC bridge. TBot
does not publish, install, or start a hardware worker or MCP compatibility
service. Its ArduPilot archive contains production defaults and an opt-in,
tmpfs-backed diagnostic logging overlay. Publishing a TBot release never
upgrades a board automatically; the
operator completes the coordinated writable-root maintenance procedure in the
[TBot MAVLink runtime](./components/board.md#tbot-mavlink-runtime) runbook.

### Cyberbrick board

Cyberbrick boards install three Cyberbrick release assets plus the shared KVS
asset with root-owned `mise`:

```text
txing-cyberbrick-daemon-linux-aarch64.tar.gz
txing-cyberbrick-mavlink-linux-aarch64.tar.gz
txing-cyberbrick-ardupilot-linux-aarch64.tar.gz
txing-board-kvs-master-linux-aarch64.tar.gz
```

Installed commands are `txing-cyberbrick-daemon`,
`txing-board-kvs-master`, `txing-cyberbrick-mavlink`, and
`txing-cyberbrick-ardupilot`. The ArduPilot archive also contains the tracked
`txing-cyberbrick-ardupilot.defaults.parm` loaded on every tmpfs-backed boot.
Cyberbrick uses the `cyberbrick-v*` release stream. Its installed Alpine
branch and shared KVS build move together.
Publishing a release never upgrades a board automatically. The current
release and maintenance procedure is
[Cyberbrick runtime](./components/board.md#cyberbrick-runtime).

The root-owned runtime layout is:

```text
/root/.config/txing/cyberbrick-daemon/daemon.env
/root/.config/txing/cyberbrick-daemon/AmazonRootCA1.pem
/root/.config/txing/cyberbrick-daemon/certificate.arn
/root/.config/txing/cyberbrick-daemon/certificate.pem.crt
/root/.config/txing/cyberbrick-daemon/private.pem.key
/root/.config/txing/cyberbrick-daemon/public.pem.key
/root/.config/mise/conf.d/txing-cyberbrick-runtime.toml
/root/.local/share/mise/installs/txing-cyberbrick-daemon/latest/txing-cyberbrick-daemon
/root/.local/share/mise/installs/txing-board-kvs-master/latest/txing-board-kvs-master
/root/.local/share/mise/installs/txing-cyberbrick-mavlink/latest/txing-cyberbrick-mavlink
/root/.local/share/mise/installs/txing-cyberbrick-ardupilot/latest/txing-cyberbrick-ardupilot
/root/.local/share/mise/installs/txing-cyberbrick-ardupilot/latest/txing-cyberbrick-ardupilot.defaults.parm
/etc/init.d/txing-cyberbrick-daemon
/etc/init.d/txing-cyberbrick-kvs-master
/etc/init.d/txing-cyberbrick-mavlink
/etc/init.d/txing-cyberbrick-ardupilot
```

The `daemon.env` file is rendered from `devices/common/daemon.env.template`.
There is no OpenRC equivalent of `txing-unit.target`: each init script is
enabled individually with `rc-update add <service> default`, and dependencies
order ArduPilot, MAVLink, daemon, then KVS master. The MAVLink service alone
owns `udp://127.0.0.1:14550` and
`/run/txing-cyberbrick-mavlink/cyberbrick-mavlink.sock`. Service starts stay
offline and never invoke mise or call GitHub. Cyberbrick does not publish,
install, or start a hardware worker.

Cyberbrick's ldd policy follows from the board linkage contract: before
leaving a maintenance window, run `ldd` on each installed `latest`
binary. The static daemon and MAVLink service must show no shared-library
dependencies (musl `ldd` refuses them or lists only the loader). The
musl-dynamic KVS master must show the `/lib/ld-musl-aarch64.so.1`
interpreter, fully resolved libraries, and the installed branch's
`libcamera.so.*` and `libcamera-base.so.*` linkage. Because of the camera coupling,
`apk upgrade` and `mise upgrade` happen together in that window, and an
Alpine release bump requires a shared KVS release built on that Alpine version
first; the fully static Cyberbrick binaries need a new release only when their
own code changes.

## Virtual quadcopter session Lambda

The shared Lambda release contains the ARM64 virtual quad bootstrap and its
packaged simulator and native dependencies. Office and the agent continue to
follow their own release workflows. Keep the prior Lambda release and stack
template for rollback. See the [virtual quadcopter release workflow](../devices/virtual-quad/README.md#build-and-publish-the-session-lambda)
and [Lambda artifacts](#lambda-artifacts).

## Rig Artifacts

Production `raspi` rig hosts install txing binaries through root-owned `mise`
from GitHub Releases. The rig host does not need a source checkout, AWS CLI, AWS
access keys, or local compilation for the release runtime path.

Production `cloud` rig code is shipped as Lambda release artifacts:
`txing-cloud-rig-lambda-linux-aarch64.zip` and
`txing-cloud-mcu-lambda-linux-aarch64.zip`.

Rig assets:

```text
txing-sparkplug-manager-linux-aarch64.tar.gz
txing-ble-connectivity-linux-aarch64.tar.gz
txing-thread-connectivity-linux-aarch64.tar.gz
```

Installed commands:

```text
txing-sparkplug-manager
txing-ble-connectivity
txing-thread-connectivity
```

The release installs all three commands. `daemon.env` decides which standalone
rig daemons are enabled at runtime; the generated default is manager-only.

Rigs use root's persistent mise config and install tree:

```text
/root/.config/txing/rig-daemon/daemon.env
/root/.config/mise/conf.d/txing-rig.toml
/root/.local/share/mise/installs/txing-sparkplug-manager/latest/txing-sparkplug-manager
/root/.local/share/mise/installs/txing-ble-connectivity/latest/txing-ble-connectivity
/root/.local/share/mise/installs/txing-thread-connectivity/latest/txing-thread-connectivity
/etc/systemd/system/txing-sparkplug-manager.service
/etc/systemd/system/txing-ble-connectivity.service
/etc/systemd/system/txing-thread-connectivity.service
/etc/systemd/system/rig-daemon.target
```

Publishing a new GitHub Release does not upgrade a rig; the operator must log
in to the rig, switch to root, run root-owned `mise upgrade`, verify versions,
sync, and restart `rig-daemon.target`.

## Integrity Policy

The implemented integrity policy is:

- release tags and releases are immutable
- assets are retrieved from GitHub Releases over HTTPS through `mise` or the
  Python publisher

Agent releases include archive/file checksums and conditional immutable S3
uploads. Other streams do not yet provide checksum assets; GitHub artifact
attestations are not implemented.

## Verified Behavior

The current release flow has been manually verified on Raspberry Pi Zero 2 W
boards and standalone rig daemons:

- board install into `/root/.local/share/mise/installs`
- board manual upgrade with root-owned `mise upgrade`
- read-only-root board reboot with OpenRC starting the daemon offline
- REDCON `4` to `1` convergence
- browser AWS KVS video
- browser MCP motor control over WebRTC data channel at REDCON `1`
- MQTT MCP fallback at REDCON `2`
- rig daemon install and upgrade from GitHub release assets through root-owned
  `mise`

These observations cover the existing unit and rig release paths. Cyberbrick
release artifacts are automatically build/link/package verified, but physical
board installation and runtime parity remain separate milestone validation.
