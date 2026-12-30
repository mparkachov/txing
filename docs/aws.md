# AWS

This guide covers the staged AWS bring-up for a clean txing environment. The AWS
flow is intentionally stateless: recipes do not write repo-local operational
state, generated AWS config files, or hidden certificate paths.

Prefer the AWS CLI for control-plane work. The `just aws-town ...`,
`just aws-rig ...`, and `just aws-device ...` recipes are thin wrappers around
plain `aws` calls. Txing identifiers come from environment variables or explicit
positional recipe arguments.
On the supported Ubuntu LTS development host, install AWS CLI v2 and `jq` with
Mise; see [Base Tooling](./development.md#base-tooling). Ubuntu's `awscli`
package can provide v1 and does not meet the v2 requirement.

## Native AWS Config

The current txing implementation assumes **one town per AWS account**. To
deploy another town, select a different AWS account before bringing up its
infrastructure.

AWS account, credentials, selected profile, and region come from native AWS CLI
configuration. Before running stack recipes, verify the region and confirm
that the caller's account ID matches the intended town.

```bash
aws configure get region
aws sts get-caller-identity
```

Set `TXING_AWS_STACK` explicitly before running stack-backed commands such as
`just aws::deploy`, `just release::publish lambda`, `just aws::check`,
`just office::write-env`, and `just aws::cert`.
Export it in the operator shell or pass a positional stack name to recipes that
accept one. Those commands fail if `TXING_AWS_STACK` is unset and no positional
stack name is provided.
`TXING_AWS_STACK` is the environment prefix, for example `town`; the base
CloudFormation stack is derived as `<TXING_AWS_STACK>-aws-base`, for example
`town-aws-base`.
Optional selected generated thing IDs (`TXING_TOWN_ID`, `TXING_RIG_ID`,
`TXING_THING_ID`) also come from the operator shell. Web/admin deploy parameters
are initialized with `aws::deploy-init`; the type catalog root is always
`/txing`. Recipes resolve operational stack values from SSM Parameter Store and
AWS IoT registry values live.

## IoT MQTT

Repository-owned clients that connect directly to AWS IoT use MQTT 5. When a
retained runtime signal has a freshness TTL, set the MQTT 5 Message Expiry
Interval to that TTL. Discovery and configuration descriptors stay retained
without expiry unless their publisher refreshes them before expiry. Retained
messages on rig-local IPC are local state and follow the rig's own freshness
rules. [Board retained topics](components/board.md#retained-aws-iot-topics) ·
[Rig runtime contract](components/rig.md#runtime-contract)

Runtime components own their MQTT sessions. The shared AWS Python admin
package stays on control-plane APIs.

## Deploy And Publish

In this project, **deploy** means creating or updating AWS infrastructure with
CloudFormation. The AWS deploy recipes create stacks, roles, rules, functions,
queues, parameters, and placeholder runtime artifacts.

**Publish** means promoting already-built release artifacts to an existing
runtime target. The `Release lambda` workflow publishes runtime Lambda code
after creating the GitHub release. `just release::publish rig` updates physical
rig host binaries from a `rig-v*` GitHub Release. [Lambda publisher setup](artifacts.md#lambda-artifacts)

Virtual quadcopter sessions use a standard Linux ARM64 Lambda invocation per
active device in Frankfurt. The device guide owns the [simulator release
and deployment](../devices/virtual-quad/README.md#build-and-publish-the-session-lambda).
The shared AWS deployment registers its device type and the existing cloud rig
census announces stopped devices.

## Bring-Up Order

Run the setup in this order:

```bash
export TXING_AWS_STACK=town
cp shared/aws/deploy-init.example.json shared/aws/deploy-init.json
$EDITOR shared/aws/deploy-init.json
just aws::deploy-init
just aws::deploy
just release::publish lambda
just aws::deploy-town town
just aws::deploy-rig <town-id> raspi server
just aws::deploy-device <rig-id> unit bot
```

`just aws::deploy-init` is a one-off manual step before first installation. It
reads `shared/aws/deploy-init.json` and stores the office/bootstrap deploy
parameters as separate SSM Parameter Store parameters:

- `/txing/stack/CognitoDomainPrefix`
- `/txing/stack/AdminEmail`
- `/txing/stack/WebAppUrl`

`/txing/stack/AdminEmail` is the seed admin email used by
`just aws::create-admin-user`. It is not an office allow-list; office access is
controlled by membership in the configured Cognito User Pool.

After that, CloudFormation reads those SSM parameters directly. Each stack also
publishes its operational values under `/txing/stack/...`, for example Lambda
function ARNs, Cognito IDs, IoT policy names, and cloud MCU queue URLs. Other
stacks and `just` actions read those values from Parameter Store instead of
calling `describe-stacks` for outputs. `aws::deploy` can run without the JSON
file or any repository config file present on disk, as long as `TXING_AWS_STACK`
is provided in the environment or as a positional stack prefix.

`just aws::deploy` deploys all CloudFormation-managed AWS stacks in dependency
order:

1. the clean-stack admin Lambda stack
2. `just aws::deploy-base`
3. `just witness::deploy`
4. `just cloud-mcu::deploy`
5. the enlist admin Lambda stack
6. the publish-release admin Lambda stack

The admin Lambda stack steps are internal to `just aws::deploy`; there are no
public per-function admin Lambda deploy recipes.

An agent-capable type declares two dedicated KVS signaling channels.
`<thing-id>-agent-conversation` carries Office chat. `<thing-id>-live-signaling`
is reserved for the agent and device. Office uses its own video and MAVLink
peers. Deploy the shared catalog and enlistment Lambda with `just aws::deploy`.
Re-enlist existing devices with `just aws::deploy-device` using their registered
rig, type and original name. Check `auxiliaryResources.agentConversation`
and `auxiliaryResources.liveSignaling`. A second enlistment should reuse the
same channels with `created=false` and preserve existing shadows. Refresh
the TBot daemon environment and device permissions through the ordinary
board provisioning workflow. [Agent deployment](components/agent.md#deployment)

`just aws::deploy-base` only deploys the base stack named
`<TXING_AWS_STACK>-aws-base`. The base stack owns Cognito for web authentication,
common IoT policies, Fleet Indexing, shared rig/device runtime IAM, shared AWS
IoT ThingTypes, and the base SSM type catalog. It does not own Lambda functions
or cloud MCU runtime infrastructure.

Standalone Lambda stacks are named from the same environment prefix, for example
`town-witness`, `town-cloud-mcu`, and `town-aws-publish-release`. `just
aws::deploy` packages the admin Python Lambda source as current
content-addressed CloudFormation stack code. `just cloud-mcu::deploy` deploys
the cloud MCU type catalog entry, SQS tick queues, IPv6-only ECS task network,
ECS task definition, and the cloud MCU/cloud rig runtime Lambda infrastructure.
Runtime Lambda CloudFormation deploy recipes create the shared artifact bucket
and seed a placeholder
`current/bootstrap.zip` object when the release artifact has not been published
yet.

The only coupling between standalone stacks is the required `/txing/stack/...`
parameter values. The clean-stack Lambda stack publishes
`/txing/stack/AwsCleanStackFunctionArn`; the base and cloud MCU stacks read that
parameter for custom-resource service tokens. The cloud MCU stack publishes
`/txing/stack/CloudMcuTickQueueUrl` and `CloudMcuTickQueueArn`; the cloud rig
stack reads those parameters for SQS access.

The AWS-hosted release publisher uses the target Lambda names configured by its
stack. After the standalone Lambda stacks exist, set up automatic publishing for
new GitHub releases. `just release::publish lambda` is the manual path for
initial stack bring-up and recovery. [Lambda publication and verification](artifacts.md#lambda-artifacts)

Resource names are deterministic from `TXING_AWS_STACK` where AWS exposes a physical name.
Web hosting is externalized to Cloudflare Pages. The type catalog is
CloudFormation-managed under `/txing` as leaf parameters such as
`/txing/town/cloud/cloud-mcu/kind` and
`/txing/town/cloud/cloud-mcu/capabilities`.

### Hosted agent model in the type catalog

Each type declaring `agent` sets `[agent].delegation_model` in its manifest
and publishes the matching non-secret `String` from the
[base catalog](../shared/aws/template.yaml).

| Device | Parameter Store path |
| --- | --- |
| [Virtual quad](../devices/virtual-quad/manifest.toml) | `/txing/town/cloud/virtual-quad/agent/delegationModel` |
| [TBot](../devices/tbot/manifest.toml) | `/txing/town/raspi/tbot/agent/delegationModel` |

Both start with `gpt-6.3-astra`. To use `gpt-6-luna` for a type, update its
manifest and catalog together, then deploy the reviewed base stack. Verify
with `just aws::type-describe <type-path>`. The next assignment reads the
selection once. Missing or invalid settings leave chat unavailable. Device
types without `agent` need neither a model nor Live channels.

### OpenAI credential for an agent

Manage one OpenAI project key per txing manually in **AWS Secrets Manager**
in the deployment account and region (`eu-central-1`). The secret name is the
exact txing `thing_id` used by the registry and Office, for example
`virtual-quad-1knemq`. This is the AWS IoT **Thing name**. The separate IoT
resource UUID, device type and display name are unsuitable for lookup.

1. In the OpenAI project, review billing, data settings and access to Live,
   the selected delegation model and remote MCP. Issue a dedicated API key.
2. In Secrets Manager choose **Store a new secret**, **Other type of secret**,
   then **Plaintext**. Paste only the raw key. Omit quotes, JSON and whitespace.
   Use the default AWS managed key `aws/secretsmanager`.
3. Enter the exact Thing name and leave automatic rotation off. Store it.
   Confirm the name and current version label from the metadata without
   displaying the secret. Enrollment and deployment never create or modify it.
4. Start a new assignment. Confirm a fresh verified chat sample in the
   [agent shadow](contracts/agent-shadow.md#hosted-chat-readiness). A missing
   secret, denied lookup or malformed key must leave chat unavailable.

The controller reads `AWSCURRENT` only after matching the execution role,
image, version, run and listener. It delivers that one credential over the
authenticated MicroVM grant path. The shared execution role has no Secrets
Manager read grant. The controller's [resource scope](https://docs.aws.amazon.com/secretsmanager/latest/userguide/auth-and-access_iam-policies.html)
includes the generated six-character suffix. Reserve supported Thing-name
prefixes for these credentials. Operator access to port 8081 is privileged.

For rotation, stop and drain the assignment, issue a replacement key, update
the same plaintext secret manually and verify the next run. Revoke the old
provider key after verification. Revoke a compromised key immediately.
For retirement, drain the device, revoke its key and manually schedule deletion
of its secret after checking the exact name and account. Neither discharge
nor rollback manages secret versions. Never paste keys in chat, commands,
issues, logs, images, Git or Parameter Store.

### Town, rig and device enrollment

`just aws::deploy-town <town-name>` idempotently creates or updates only the
town thing with ThingType `town` and its `sparkplug` shadow. It prints the
generated town thing ID. Enrollment looks up towns by name and does not
enforce the one-town limit. Reuse the same name on subsequent runs to avoid
registering a second town in the account.

`just aws::deploy-rig <town-id> <rig-type> <rig-name>` idempotently creates or
updates only the rig thing with ThingType `raspi` or `cloud` plus the rig
`sparkplug` shadow. Standalone `raspi` rig daemon IAM and IoT role-alias
resources are deployed by the environment stack; AWS-hosted `cloud` rig runtime
IAM is deployed by the same stack.

`just aws::deploy-device <rig-id> <device-type> <device-name>` idempotently
creates or updates only the device thing, named shadows, and optional
per-instance resources. Device enrollment validates compatibility by requiring
the SSM leaf `/txing/town/<rig-type>/<device-type>/kind`. Concrete instance data
stays in AWS IoT thing attributes and named shadows, not SSM.

## Web Admin

The configured Cognito User Pool is the office access boundary. Any user
enrolled in that pool can sign in through the existing Cognito Hosted UI flow
and uses the same office Identity Pool authenticated role for IoT, Sparkplug,
MCP, and KVS viewer operations. Add additional office users in the AWS Cognito
console for the existing user pool.

Create or update the seed Cognito admin user after `aws::deploy`:

```bash
just aws::create-admin-user '<strong-password>'
```

The seed user is named by `WebExpectedAdminEmail`, which comes from the
`AdminEmail` deploy-init parameter. It is a bootstrap convenience only, not an
office allow-list.

Generate and build the SPA:

```bash
just office::write-env
just office::build
```

`office::write-env` is allowed to write `office/.env.local` because it is an office build
input derived from `/txing/stack/...` parameters. Production hosting is handled manually in
Cloudflare Pages:

- Project: `txing-office`
- Repository: `mparkachov/txing`
- Production branch: `main`
- Root directory: `office`
- Build command: `bun install --frozen-lockfile && bun --bun run build`
- Deploy command: leave empty; Cloudflare Pages publishes `dist`
- Build output directory: `dist`
- Domain: `office.txing.dev`
- Environment variables:
  - `BUN_VERSION=1.3.11`
  - `VITE_AWS_REGION`
  - `VITE_TOWN_THING_NAME`
  - `VITE_SPARKPLUG_GROUP_ID`
  - `VITE_COGNITO_DOMAIN`
  - `VITE_COGNITO_CLIENT_ID`
  - `VITE_COGNITO_USER_POOL_ID`
  - `VITE_COGNITO_IDENTITY_POOL_ID`
  - `VITE_IOT_POLICY_NAME`
  - `VITE_COGNITO_SCOPE`

`VITE_TXING_VERSION`, `VITE_DEVICE_THING_NAME`, and
`VITE_SPARKPLUG_EDGE_NODE_ID` are intentionally absent from Cloudflare
configuration. The version is injected by the Vite build from
`office/package.json`, which is kept aligned with `release/versions/office`.
The admin SPA discovers rigs and devices from the configured town.

The environment stack reads `WebAppUrl` from `/txing/stack/WebAppUrl`.
Cognito callback URLs are:

- `https://office.txing.dev/`
- `http://localhost:5173/`
- `http://127.0.0.1:5173/`

Cognito logout URLs are:

- `https://office.txing.dev/`
- `https://txing.dev/`
- `http://localhost:5173/`
- `http://127.0.0.1:5173/`

Production office sign-off redirects through Cognito to `https://txing.dev/`.
Local development sign-off still returns to the current local office origin.

The public `txing.dev` site uses the separate Git-connected `txing-dev`
Pages project. Follow the [public-site Pages settings and rollout](components/www.md#cloudflare-pages)
to build the landing page, guide and Turtle vocabulary together in `dist/`
from the repository root. Office retains its own build and authentication
variables.

## Runtime Checks

Inspect the operational Parameter Store contract:

```bash
just aws::describe
```

`just aws::describe-all` prints stack status for each standalone stack and then
prints the `/txing/stack/...` values. It does not use stack outputs as an
automation contract.

Validate runtime access:

```bash
just rig::check <rig-id>
just common::board::run unit
```

Production `raspi` rig services run as standalone systemd daemons. Production
`cloud` rig services run as AWS Lambda functions. Local command wrappers use
native AWS CLI configuration and live AWS resolution; they do not depend on
generated local AWS config files.

## Important Naming Rule

IAM roles, IAM managed policies, IoT role aliases, and IoT policies use
CloudFormation-generated physical names. Consumers resolve them through
`/txing/stack/...` parameters or AWS API lookups instead of old fixed names such
as `town-rig-runtime` or `town-rig-device-policy`.

## Shadow Inspection

Inspect shadows for the configured device by default:

```bash
just aws::shadow
just aws::shadow '' sparkplug
```

Inspect a specific thing:

```bash
just aws::shadow <thing-name>
just aws::shadow <thing-name> sparkplug
```

Reset a named shadow. Responses go to stdout unless you pass an explicit output
path to `init-shadow`.

```bash
just aws::shadow-reset <thing-name> sparkplug
just aws::init-shadow <thing-name> sparkplug
```

## Certificates

`aws::cert` resolves any generated thing ID, creates a new active AWS IoT
certificate, attaches it to the thing, and writes certificate material under
`certs/<thing-id>/`.

```bash
just aws::cert <thing-id>
```

All things receive:

- `certs/<thing-id>/certificate.pem.crt`
- `certs/<thing-id>/public.pem.key`
- `certs/<thing-id>/private.pem.key`
- `certs/<thing-id>/certificate.arn`
- `certs/<thing-id>/AmazonRootCA1.pem`

`town`, `cloud` rig, and non-host device things receive only that generic IoT
certificate bundle attached to the base IoT policy. `raspi` rigs also receive
`daemon.env` and `<thing-id>-rig-daemon-config.tgz`; `unit`, `tbot`, and
`cyberbrick` devices also receive `daemon.env` and
`<thing-id>-daemon-config.tgz`. Every board daemon-config archive contains the
complete board OpenRC service catalog under `services/`; the board install
copies only the scripts for its device type.

`certs/` is explicitly ignored by git. The recipe refuses to overwrite existing
material; move or delete the files first if you intentionally rotate a
certificate. On stable hosts, unpack daemon tarballs into the service config
directory, such as `/root/.config/txing/rig-daemon` or
`/root/.config/txing/unit-daemon`.

## Cleanup

For a full teardown, use the ordered delete recipe:

```bash
just aws::delete
```

It deletes standalone Lambda stacks, the base stack, and the custom-resource
Lambda stack in reverse dependency order, then removes the unmanaged packaging
bucket by default. The stacks do not detach IoT policies or delete manually
enlisted IoT things; manually rolled-in resources must be handled explicitly by
the operator.

After `just aws::delete`, the expected Parameter Store state is that all
CloudFormation-owned `/txing/stack/...` operational parameters and all
`/txing/town/...` type catalog parameters are gone. The three manual
`deploy-init` inputs remain because they were created outside CloudFormation:

- `/txing/stack/CognitoDomainPrefix`
- `/txing/stack/AdminEmail`
- `/txing/stack/WebAppUrl`

`/txing/stack/AdminEmail` is only the seed admin input for the bootstrap helper;
it is not used to restrict office sign-in after deployment.

To remove those final manual inputs as well:

```bash
just aws::delete-init
```

`delete-init` deletes only those three parameters and treats already-missing
parameters as a successful no-op.

Legacy AWS-hosted web stacks previously owned `WebAppBucketName` and
`WebAppDistributionId`. Current CloudFormation removes those resources because
production web hosting is on Cloudflare Pages. During the first update from an
older stack, if CloudFormation cannot delete the old web bucket because it is
not empty, manually empty only that old web bucket and retry the stack update.

CloudFormation packaging buckets are intentionally created outside the stack so
`aws cloudformation package` can upload templates before a stack exists. To
remove only the unmanaged artifact bucket after manual stack teardown:

```bash
just aws::delete-packaging-buckets
```

This removes the shared `txing-cfn-<account>-<region>-<TXING_AWS_STACK>` bucket
and the current Lambda release publishing path reuses the shared `txing-cfn-*`
packaging bucket by default.

Generated IoT things and KVS signaling channels are still instance resources.
Delete those separately if you want the account back to a fully empty state.
