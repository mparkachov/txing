# Automatic publishing for agent releases

Approved design. [Tracking milestone](https://github.com/mparkachov/txing/milestone/17)

The agent release workflow builds the immutable `agent-vX.Y.Z`
GitHub release. A dependent job calls a public Lambda Function URL and waits
for the publisher to select and verify the corresponding agent image and
controller. [Current agent publication](components/agent.md#publish-a-release)

## Release flow

```mermaid
flowchart LR
    G[GitHub agent release job] -->|POST release tag| F[Agent publisher Function URL]
    F --> P[Python admin Lambda]
    P -->|Verify and stage immutable artifacts| A[Agent artifact bucket]
    P -->|Build and verify exact image version| M[Lambda MicroVMs]
    P -->|Select agent release| C[Existing agent CloudFormation stack]
    P -->|HTTP 200 after selection and retention| G
```

The agent publisher follows the [runtime Lambda publisher](lambda-release-publishing.md).
A dedicated Python admin Lambda handles one synchronous `POST /` for the whole
publication. The `AGENT_PUBLISH_URL` repository variable holds its Function URL.
The workflow checks the variable before creating a release, then sends
`{"release":"agent-vX.Y.Z"}` after creating it. It checks the response against
the exact tag and Git revision of the release it built.

## Function URL and publication deadline

- Configure `AuthType: NONE`, with the same two public invocation permissions
  as the runtime Lambda publisher. Scope `lambda:InvokeFunction` to calls through
  the Function URL. GitHub sends an unsigned HTTPS request. The Python Lambda's
  execution role holds the agent publication permissions. [Function URL permissions](https://docs.aws.amazon.com/lambda/latest/dg/urls-auth.html)
- The publisher accepts only the current `agent-v*` release of the configured
  repository. Its server configuration supplies the agent stack, artifact
  bucket, and managed base image version selected at publisher deployment.
  Deployment selects the latest available ARM64 managed base. Anyone with the URL can
  request publication of the current release.
- Set the Lambda Event Function timeout to 1,800 seconds. Give the GitHub HTTP
  request and its job enough time to receive the final response. Bound AWS calls
  and status polling by the remaining invocation time so the publisher can
  return a structured result before the function timeout. [AWS 30-minute Event Function support](https://aws.amazon.com/about-aws/whats-new/2026/11/aws-lambda-30-minute-ondemand-event-functions/) · [Synchronous invocation timeouts](https://docs.aws.amazon.com/lambda/latest/dg/invocation-sync.html)
- The recorded AWS phases for `0.1.5` through `0.1.7` took about 2 minutes 41
  seconds to 2 minutes 45 seconds from the first stack read through the final
  retention check. The image build reached observed success after about 108
  seconds on each. These measurements exclude the GitHub build and initial
  archive download. Record download and validation, image build, stack update,
  and retention times separately in the publisher. If the end-to-end publish
  approaches 30 minutes, measure and shorten the slow stage within this design.

## Publication guarantees

1. Serialize publishes per environment in GitHub and give the publisher Lambda
   one concurrent invocation. A repeat POST verifies the exact release and
   uses the saved build input and observed AWS state to continue the publication.
2. Verify the archive digest, clean source manifest, and inner checksums before
   staging artifacts. Keep the existing immutable artifact keys, build-input
   token, successful-build receipt, and exact-match recovery after ambiguous
   AWS responses. Check the configured base version against the managed catalog.
   The first publication creates the scoped image if necessary. Later publications
   use that same image and verify the exact returned version is `SUCCESSFUL` and
   `ACTIVE`. [MicroVM image lifecycle](https://docs.aws.amazon.com/lambda/latest/dg/microvms-images.html)
3. Use the existing CloudFormation template to select the image and controller.
   Preserve the launch gates and other stack parameters. Detect concurrent stack
   changes, recheck the release before selection and verify the selected parameters
   and live controller digest.
   Use the existing stack's role model and cover the required downstream AWS
   permissions in qualification. An attached CloudFormation service role persists
   across subsequent stack operations. [CloudFormation service roles](https://docs.aws.amazon.com/AWSCloudFormation/latest/UserGuide/using-iam-servicerole.html)
4. Verify selection before retiring older image versions and their source
   objects. Keep the two newest successful builds and their complete bundles.
   Defer retirement of an image version while an agent still uses it. Confirm
   AWS has deleted each retired image version before deleting its bundle.
   Return HTTP `200` with the release identity and image version only after
   selection and retention are verified. A timeout before build verification
   leaves selection untouched. If an already-issued CloudFormation update is
   still running at the deadline, reply with an incomplete selection result.
   A retry verifies its outcome before retention. Report retention failures as
   a selected release that needs cleanup. Running agents keep their assigned
   images and activation deadlines.

## Rollout and acceptance

1. Deploy the agent publisher and its workflow alongside the existing agent
   stack. Deployment selects the server-side base; configure `AGENT_PUBLISH_URL`. Keep
   the current manual publisher available for operator recovery. Use one
   publication path per environment at a time.
2. Verify one unsigned GitHub POST completes the full publish and confirms the
   exact release and revision. Verify malformed requests, stale releases, and
   attempts to pass alternate targets or base settings leave the selected
   release intact.
3. Exercise duplicate starts, lost responses, a failed image build, a concurrent
   stack change, and interrupted retention. Verify retry reuses the saved build
   for that release and verifies the intended selection before cleanup.
4. Measure a complete publication through the Function URL. Verify the selected
   MicroVM image, controller digest, preserved launch gates, and retained
   release bundles in AWS. Start a fresh device session and confirm it receives
   the new agent.
