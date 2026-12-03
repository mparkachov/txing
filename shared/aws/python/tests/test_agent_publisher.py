import copy
import io
import json
import unittest

from aws_admin.publish_agent.artifacts import verify_release
from aws_admin.publish_agent.publisher import Publisher
from aws_admin.publish_agent.state import Deadline, PublicationError
from test_agent_artifacts import REVISION, release, sha


class AwsError(Exception):
    def __init__(self, code, message=""):
        super().__init__(message)
        self.response = {"Error": {"Code": code}}


class S3:
    def __init__(self):
        self.objects = {}

    def get_bucket_versioning(self, **kwargs):
        return {}

    def get_object(self, *, Key, **kwargs):
        if Key not in self.objects:
            raise AwsError("NoSuchKey")
        return {"Body": io.BytesIO(self.objects[Key])}

    def put_object(self, *, Key, Body, **kwargs):
        if Key in self.objects:
            raise AwsError("PreconditionFailed")
        self.objects[Key] = Body
        return {}

    def list_objects_v2(self, **kwargs):
        return {"Contents": [{"Key": key} for key in self.objects], "IsTruncated": False}

    def delete_objects(self, *, Delete, **kwargs):
        for item in Delete["Objects"]:
            del self.objects[item["Key"]]
        return {}


class CloudFormation:
    def __init__(self):
        self.stack = {"StackId": "arn:aws:cloudformation:eu-central-1:123456789012:stack/test-agent/id",
                      "StackStatus": "UPDATE_COMPLETE", "Parameters": [
                          {"ParameterKey": k, "ParameterValue": v} for k, v in {
                              "ImageName": "test-agent", "ImageVersion": "1", "Release": "1.0.0",
                              "ControllerBucket": "bucket", "ControllerKey": "old.zip", "AutomationEnabled": "true"}.items()],
                      "Outputs": [{"OutputKey": k, "OutputValue": v} for k, v in {
                          "ArtifactBucket": "bucket", "BuildRoleArn": "role", "LogGroup": "logs",
                          "ControllerArn": "controller"}.items()]}
        self.updates = 0

    def describe_stacks(self, **kwargs):
        return {"Stacks": [copy.deepcopy(self.stack)]}

    def update_stack(self, *, Parameters, **kwargs):
        self.updates += 1
        for item in Parameters:
            if "ParameterValue" in item:
                next(p for p in self.stack["Parameters"] if p["ParameterKey"] == item["ParameterKey"])["ParameterValue"] = item["ParameterValue"]
        return {}


class Vms:
    def __init__(self):
        self.versions = []
        self.builds = 0
        self.used = set()

    def list_managed_microvm_image_versions(self, **kwargs):
        return {"items": [{"imageVersion": "2", "status": "AVAILABLE"}]}

    def list_microvm_image_versions(self, **kwargs):
        return {"items": copy.deepcopy(self.versions)}

    def list_microvms(self, *, imageVersion, **kwargs):
        return {"items": [{"state": "RUNNING"}] if imageVersion in self.used else []}

    def update_microvm_image(self, *, imageIdentifier, clientToken, **request):
        self.builds += 1
        build = {**request, "imageArn": imageIdentifier, "imageVersion": str(self.builds + 1),
                 "state": "SUCCESSFUL", "status": "ACTIVE", "createdAt": self.builds}
        self.versions.append(build)
        return {"imageArn": imageIdentifier, "imageVersion": build["imageVersion"]}

    def create_microvm_image(self, *, name, **request):
        return self.update_microvm_image(imageIdentifier=f"arn:aws:lambda:eu-central-1:123456789012:microvm-image:{name}", **request)

    def get_microvm_image_version(self, *, imageVersion, **kwargs):
        return copy.deepcopy(next(item for item in self.versions if item["imageVersion"] == imageVersion))

    def get_microvm_image(self, **kwargs):
        return {"state": "UPDATED"}

    def delete_microvm_image_version(self, *, imageVersion, **kwargs):
        next(item for item in self.versions if item["imageVersion"] == imageVersion)["state"] = "DELETED"
        return {}


class AgentPublisherTest(unittest.TestCase):
    def setUp(self):
        data = release()
        self.release = verify_release(data, tag="agent-v1.2.3", revision=REVISION, archive_digest="sha256:" + sha(data))
        self.s3, self.cf, self.vms = S3(), CloudFormation(), Vms()
        controller_hash = __import__("base64").b64encode(__import__("hashlib").sha256(self.release.files["controller.zip"]).digest()).decode()
        lambdas = type("Lambda", (), {"get_function_configuration": lambda self, **kwargs: {"CodeSha256": controller_hash}})()
        github = type("Github", (), {"current": lambda instance, tag: type("Release", (), {
            "revision": REVISION, "digest": self.release.archive_digest})()})()
        self.publisher = Publisher(s3=self.s3, cloudformation=self.cf, microvms=self.vms, lambdas=lambdas,
                                   github=github, stack_name="test-agent", configured_bucket="bucket", base_version="2",
                                   deadline=Deadline(10**12), sleep=lambda _: None)

    def test_select_and_duplicate_reuses_build_and_receipt(self):
        selected = self.publisher.build_and_select(self.release)
        self.assertEqual(selected["imageVersion"], "2")
        self.assertEqual(self.publisher.retain(selected), ["2"])
        self.publisher.build_and_select(self.release)
        self.assertEqual(self.vms.builds, 1)
        self.assertEqual(json.loads(self.s3.objects["agent/1.2.3/built.json"])["imageVersion"], "2")

    def test_initial_publication_creates_the_scoped_image(self):
        next(p for p in self.cf.stack["Parameters"] if p["ParameterKey"] == "ImageName")["ParameterValue"] = "disabled"
        selected = self.publisher.build_and_select(self.release)
        self.assertEqual(selected["imageArn"], "arn:aws:lambda:eu-central-1:123456789012:microvm-image:test-agent")
        self.assertEqual(self.cf.updates, 1)

    def test_conflicting_object_prevents_build_or_selection(self):
        self.s3.objects["agent/1.2.3/microvm.zip"] = b"different"
        with self.assertRaises(PublicationError):
            self.publisher.build_and_select(self.release)
        self.assertEqual((self.vms.builds, self.cf.updates), (0, 0))

    def test_deadline_before_build_preserves_selection(self):
        self.publisher.deadline = Deadline(0)
        with self.assertRaises(PublicationError):
            self.publisher.build_and_select(self.release)
        self.assertEqual(self.cf.updates, 0)

    def test_stack_change_during_build_prevents_selection(self):
        original = self.vms.update_microvm_image
        def mutate(**kwargs):
            result = original(**kwargs)
            self.cf.stack["Parameters"][-1]["ParameterValue"] = "false"
            return result
        self.vms.update_microvm_image = mutate
        with self.assertRaises(PublicationError):
            self.publisher.build_and_select(self.release)
        self.assertEqual(self.cf.updates, 0)

    def test_lost_build_response_is_recovered_without_a_second_build(self):
        original = self.vms.update_microvm_image
        def lose_response(**kwargs):
            original(**kwargs)
            self.vms.versions[-1]["baseImageVersion"] = "2.2"
            raise AwsError("RequestTimeout")
        self.vms.update_microvm_image = lose_response
        with self.assertRaises(AwsError):
            self.publisher.build_and_select(self.release)
        self.vms.update_microvm_image = original
        selected = self.publisher.build_and_select(self.release)
        self.assertEqual(selected["imageVersion"], "2")
        self.assertEqual(self.vms.builds, 1)
        self.assertEqual(json.loads(self.s3.objects["agent/1.2.3/built.json"])["build"]["baseImageVersion"], "2.2")

    def test_failed_build_does_not_change_selection(self):
        original = self.vms.update_microvm_image
        def fail_build(**kwargs):
            result = original(**kwargs)
            self.vms.versions[-1]["state"] = "FAILED"
            return result
        self.vms.update_microvm_image = fail_build
        with self.assertRaises(PublicationError):
            self.publisher.build_and_select(self.release)
        self.assertEqual(self.cf.updates, 0)

    def test_build_timeout_does_not_change_selection(self):
        original = self.vms.update_microvm_image
        def pending_build(**kwargs):
            result = original(**kwargs)
            self.vms.versions[-1]["state"] = "IN_PROGRESS"
            return result
        self.vms.update_microvm_image = pending_build
        self.publisher.sleep = lambda _: setattr(self.publisher, "deadline", Deadline(0))
        with self.assertRaises(PublicationError):
            self.publisher.build_and_select(self.release)
        self.assertEqual(self.cf.updates, 0)

    def test_retention_retries_and_preserves_images_in_use(self):
        selected = self.publisher.build_and_select(self.release)
        current = self.vms.versions[0]
        current["createdAt"] = 4
        for number in range(1, 4):
            previous = copy.deepcopy(current)
            previous.update({"imageVersion": f"old{number}", "createdAt": number,
                             "codeArtifact": {"uri": f"s3://bucket/agent/1.0.{number}/microvm.zip"}})
            self.vms.versions.append(previous)
            for name in ("microvm.zip", "controller.zip", "provenance.zip", "hooks.json", "stack.yaml",
                         "release.json", "SHA256SUMS", "build-input.json", "built.json"):
                self.s3.objects[f"agent/1.0.{number}/{name}"] = b"fixture"
        self.vms.used.add("old1")
        original = self.vms.delete_microvm_image_version
        self.vms.delete_microvm_image_version = lambda **kwargs: (_ for _ in ()).throw(AwsError("AccessDenied"))
        with self.assertRaises(AwsError):
            self.publisher.retain(selected)
        self.assertIn("agent/1.0.2/microvm.zip", self.s3.objects)
        self.vms.delete_microvm_image_version = original
        self.assertEqual(self.publisher.retain(selected), ["2", "old3"])
        self.assertEqual(next(v for v in self.vms.versions if v["imageVersion"] == "old1")["state"], "SUCCESSFUL")
        self.assertIn("agent/1.0.1/microvm.zip", self.s3.objects)
        self.assertNotIn("agent/1.0.2/microvm.zip", self.s3.objects)


if __name__ == "__main__":
    unittest.main()
