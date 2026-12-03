import unittest

from aws_admin.publish_agent.state import Deadline, PublicationError, recover_build, retention_plan, stack_state


IMAGE = "arn:aws:lambda:eu-central-1:123:microvm-image:test"
BUNDLE = {"microvm.zip", "controller.zip", "provenance.zip", "hooks.json", "stack.yaml", "release.json",
          "SHA256SUMS", "build-input.json", "built.json"}


def build(number, state="SUCCESSFUL"):
    return {"imageArn": IMAGE, "imageVersion": str(number), "state": state, "createdAt": number,
            "codeArtifact": {"uri": f"s3://bucket/agent/1.0.{number}/microvm.zip"}}


class AgentPublishStateTest(unittest.TestCase):
    def test_deadline_reserves_time_for_response(self):
        deadline = Deadline.from_remaining_ms(1800000, now=lambda: 0)
        deadline.require(5, now=lambda: 1779)
        with self.assertRaises(PublicationError):
            deadline.require(5, now=lambda: 1780)

    def test_recover_exact_build_and_refuse_conflicts(self):
        request = {"baseImageVersion": "2", "codeArtifact": {"uri": "s3://bucket/file"}, "description": "agent-v1"}
        candidate = {**request, "baseImageVersion": "2.2", "imageArn": IMAGE, "imageVersion": "4"}
        for resolved in ("2", "2.0", "2.2"):
            with self.subTest(resolved=resolved):
                self.assertEqual(recover_build([{**candidate, "baseImageVersion": resolved}], request, IMAGE), "4")
        for conflicting in ("20.2", "3.2", "2.other"):
            with self.subTest(conflicting=conflicting), self.assertRaises(PublicationError):
                recover_build([{**candidate, "baseImageVersion": conflicting}], request, IMAGE)
        with self.assertRaises(PublicationError):
            recover_build([candidate], {**request, "baseImageVersion": "2.1"}, IMAGE)
        with self.assertRaises(PublicationError):
            recover_build([candidate, {**candidate, "imageVersion": "5"}], request, IMAGE)
        with self.assertRaises(PublicationError):
            recover_build([{**candidate, "description": "other"}], request, IMAGE)

    def test_retention_preserves_running_versions_and_requires_complete_bundles(self):
        versions = [build(i) for i in range(1, 5)]
        keys = {f"agent/1.0.{i}/{name}" for i in range(1, 5) for name in BUNDLE}
        plan = retention_plan(versions, image_arn=IMAGE, selected="4", bucket="bucket", object_keys=keys, in_use={"1"})
        self.assertEqual([x["imageVersion"] for x in plan.keep], ["4", "3"])
        self.assertEqual([x["imageVersion"] for x in plan.retire], ["2"])
        self.assertIn("agent/1.0.1/", plan.protected_prefixes)
        keys.remove("agent/1.0.1/controller.zip")
        with self.assertRaises(PublicationError):
            retention_plan(versions, image_arn=IMAGE, selected="4", bucket="bucket", object_keys=keys, in_use={"1"})

    def test_retention_refuses_stale_selection_and_pending_build(self):
        versions = [build(i) for i in range(1, 4)]
        keys = {f"agent/1.0.{i}/{name}" for i in range(1, 4) for name in BUNDLE}
        with self.assertRaises(PublicationError):
            retention_plan(versions, image_arn=IMAGE, selected="1", bucket="bucket", object_keys=keys, in_use=set())
        versions[0]["state"] = "IN_PROGRESS"
        with self.assertRaises(PublicationError):
            retention_plan(versions, image_arn=IMAGE, selected="3", bucket="bucket", object_keys=keys, in_use=set())

    def test_stack_comparison_includes_all_parameters(self):
        stack = {"StackId": "id", "StackStatus": "UPDATE_COMPLETE", "Parameters": [
            {"ParameterKey": "Gate", "ParameterValue": "false"}, {"ParameterKey": "Image", "ParameterValue": "1"}]}
        changed = {**stack, "Parameters": list(reversed(stack["Parameters"]))}
        self.assertEqual(stack_state(stack), stack_state(changed))
        changed["Parameters"] = [{"ParameterKey": "Gate", "ParameterValue": "true"}, stack["Parameters"][1]]
        self.assertNotEqual(stack_state(stack), stack_state(changed))


if __name__ == "__main__":
    unittest.main()
