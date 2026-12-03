# AWS Lambda Language Boundary

AWS Lambda functions in this repository are split by whether they are control
plane administration or runtime data plane.

Admin Lambdas are Python. Their deployed function names are prefixed with the
environment stack name, for example `town-aws-publish-release`:

- `aws-publish-release`
- `aws-publish-agent`
- `aws-enlist-txing`
- `aws-clean-stack`

These functions call boto3-heavy AWS control-plane APIs for CloudFormation, S3,
IoT registry, SSM, and operator publishing workflows. They are
packaged as CloudFormation-managed stack code, not as GitHub release runtime
artifacts. The shared admin functions use `just aws::deploy`; the agent
publisher uses `just agent::deploy-publisher`. Each Lambda has a standalone template
under `shared/aws/lambdas/`.
The template is intentionally clean-stack only: it does not contain rollback,
migration, or legacy service-token bridge modes.
Admin Lambda code is packaged as current content-addressed stack code, not as a
semver-managed release artifact. All four admin functions use the Python 3.15
managed runtime and the locked Python dependencies bundled with their code. The
shared bundle uses portable wheels for both ARM64 and x86_64; the agent
publisher needs the bundled SDK's Lambda MicroVM service model. After changing
these functions or their dependencies, an operator updates the shared functions
with `just aws::deploy` and the agent publisher with `just agent::deploy-publisher`.

Existing shared runtime Lambdas are Go. GitHub release assets and S3 object keys
keep these stable artifact ids, while deployed function names are prefixed with the
environment stack name and omit the redundant `-lambda` suffix, for example
`town-cloud-rig`:

- `txing-witness-lambda`
- `txing-cloud-rig-lambda`
- `txing-cloud-mcu-lambda`
- `txing-virtual-quad-lambda`

These functions use static `linux/arm64` `bootstrap` executables for
`provided.al2023`. The virtual-quad release also packages its simulator and
native dependencies alongside the bootstrap. They are published as release
artifacts and applied to AWS through the shared release publisher.
[Runtime Lambda publication](artifacts.md#lambda-artifacts)

Milestone 10 introduces one explicit C++ exception: the agent controller,
`txing-agent-lambda`, under the top-level agent component. It uses the AWS SDK
for C++ and a C++ custom Lambda runtime packaged for Linux ARM64 on
`provided.al2023`. It does not inherit the Go-only/static-bootstrap build
assumption above. Package and validate its native dependencies with its
release artifact.

The agent application itself is a native C++ executable on macOS and Linux
ARM64, hosted in Lambda MicroVMs in cloud operation. It is not a fifteen-minute
Lambda function. Its controller remains a short-lived event function. The
Python agent publisher promotes the separate `agent` release stream;
`just agent::publish <version>` remains the manual recovery path.

The C++ controller is deployed through the agent stack and published with the
agent runtime. Legacy Go/Fargate companion resources in older environments
require manual retirement. [Agent deployment](components/agent.md#deployment)

Firmware uses the stock Zephyr C stack; standalone rig daemons and the existing
shared runtime Lambdas remain Go. Agent runtime and controller code remain
subject to the C++ implementation boundary; its AWS administration publisher
follows the Python admin boundary.
The existing Go witness function provides independent stop-only agent repair.
[Witness shutdown watch](components/witness.md#agent-shutdown-watch)

Within this repository, deploy actions are CloudFormation-backed AWS stack
updates. Publish actions promote already-built release artifacts to existing
runtime targets.
