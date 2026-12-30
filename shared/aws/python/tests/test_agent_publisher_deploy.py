import json
import os
from pathlib import Path
import subprocess
import tempfile
import textwrap
import unittest


ROOT = Path(__file__).resolve().parents[4]


class PublisherDeployTest(unittest.TestCase):
    def deploy(self, inventory):
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="publisher-deploy-test-") as temp:
            path = Path(temp)
            aws = path / "aws"
            aws.write_text(textwrap.dedent('''\
                #!/usr/bin/env python3
                import json, os, sys
                args = sys.argv[1:]
                if args[:2] == ['lambda-microvms', 'list-managed-microvm-image-versions']:
                    print(os.environ['TEST_INVENTORY'])
                elif args[:2] == ['cloudformation', 'describe-stacks']:
                    outputs = {name: name for name in [
                        'ArtifactBucket', 'BuildRoleArn', 'ControllerArn', 'AttachmentPolicyArn',
                        'ExecutionRoleArn', 'ControllerFailureQueueUrl']}
                    parameters = {'ImageName': 'disabled', 'LifecycleRuleName': 'test_agent_lifecycle'}
                    print(json.dumps({'Stacks': [{'Parameters': [
                          {'ParameterKey': k, 'ParameterValue': v} for k, v in parameters.items()],
                          'Outputs': [{'OutputKey': k, 'OutputValue': v} for k, v in outputs.items()]}]}))
                elif args[:2] == ['cloudformation', 'describe-stack-resource']:
                    print(args[args.index('--logical-resource-id') + 1])
                elif args[:2] == ['iam', 'get-role']:
                    print(args[args.index('--role-name') + 1] + '-arn')
                elif args[:2] == ['sqs', 'get-queue-attributes']:
                    if args[args.index('--queue-url') + 1] != 'ControllerFailureQueueUrl':
                        sys.exit('unexpected queue URL')
                    print('failure-queue-arn')
                else:
                    sys.exit('unexpected AWS call: ' + repr(args))
            '''))
            aws.chmod(0o755)
            just = path / "just"
            just.write_text("#!/bin/sh\nprintf '%s\\n' 'export TXING_AWS_STACK=test'\n")
            just.chmod(0o755)
            recipe = (ROOT / "agent/justfile").read_text().split("\ndeploy-publisher:\n", 1)[1]
            recipe = textwrap.dedent(recipe.split("\n# Operator-run initial CloudFormation", 1)[0])
            recipe = recipe.replace("{{project_root}}", str(ROOT))
            library = f'. "{ROOT}/shared/aws/scripts/aws_lib.sh"'
            recipe = recipe.replace(library, 'txing_aws_init() { :; }\ndeploy_template() { printf "%s\\n" "$@" > "$TEST_RESULT"; }')
            output = path / "result"
            env = {**os.environ, "PATH": f"{path}:{os.environ['PATH']}", "TEST_RESULT": str(output),
                   "TEST_INVENTORY": json.dumps(inventory), "TXING_AGENT_BASE_IMAGE_VERSION": "1"}
            result = subprocess.run(["sh", "-c", recipe], env=env, capture_output=True, text=True, timeout=15)
            return result, output.read_text() if output.exists() else ""

    def test_selects_numerically_latest_available_arm64_version(self):
        def image(version, status="AVAILABLE", architecture="ARM_64"):
            return {"imageVersion": version, "status": status, "supportedCpuConfigurations": [{"architecture": architecture}]}
        result, output = self.deploy({"items": [image("9"), image("10"), image("12", "EXPIRED"), image("11", architecture="X86_64")]})
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("ManagedBaseVersion=10\n", output)
        self.assertIn("base version 10", result.stdout)
        self.assertIn("AgentControllerRoleArn=ControllerRole-arn\n", output)
        self.assertIn("AgentExecutionRoleArn=ExecutionRoleArn\n", output)
        self.assertIn("AgentRepairScheduleRoleArn=RepairScheduleRole-arn\n", output)
        self.assertIn("AgentControllerFailureQueueArn=failure-queue-arn\n", output)
        self.assertIn("AgentLifecycleRuleName=test_agent_lifecycle\n", output)
        self.assertIn("AgentLifecycleErrorRoleArn=LifecycleErrorRole-arn\n", output)

    def test_stack_references_have_scoped_read_access(self):
        template = (ROOT / "shared/aws/lambdas/aws-publish-agent/template.yaml").read_text()
        self.assertIn("Action: iam:GetRole\n"
                      "                Resource:\n"
                      "                  - !Ref AgentBuildRoleArn\n"
                      "                  - !Ref AgentExecutionRoleArn\n"
                      "                  - !Ref AgentRepairScheduleRoleArn\n"
                      "                  - !Ref AgentLifecycleErrorRoleArn", template)
        self.assertIn("Action: sqs:GetQueueAttributes\n"
                      "                Resource: !Ref AgentControllerFailureQueueArn", template)

    def test_lifecycle_rule_update_access_is_scoped(self):
        template = (ROOT / "shared/aws/lambdas/aws-publish-agent/template.yaml").read_text()
        self.assertIn("Action: iam:PassRole\n"
                      "                Resource: !Ref AgentLifecycleErrorRoleArn\n"
                      "                Condition: {StringEquals: {'iam:PassedToService': iot.amazonaws.com}}", template)
        self.assertIn("Action: [iot:GetTopicRule, iot:ListTagsForResource, iot:ReplaceTopicRule, "
                      "iot:TagResource, iot:UntagResource]\n"
                      "                Resource:\n"
                      "                  - !Sub 'arn:${AWS::Partition}:iot:${AWS::Region}:"
                      "${AWS::AccountId}:rule/${AgentLifecycleRuleName}'\n"
                      "                  - !Sub 'arn:${AWS::Partition}:iot:${AWS::Region}:"
                      "${AWS::AccountId}:rule/${AgentLifecycleRuleName}_sample'", template)
        self.assertNotIn(":rule/*", template)

    def test_missing_incomplete_or_unrecognized_inventory_stops_deployment(self):
        for inventory in ({"items": []}, {"items": [], "nextToken": "more"},
                          {"items": [{"imageVersion": "latest", "status": "AVAILABLE",
                                     "supportedCpuConfigurations": [{"architecture": "ARM_64"}]}]}):
            with self.subTest(inventory=inventory):
                result, output = self.deploy(inventory)
                self.assertNotEqual(result.returncode, 0)
                self.assertEqual(output, "")


if __name__ == "__main__":
    unittest.main()
