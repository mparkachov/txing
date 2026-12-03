"""Bounded AWS operations for publication of a verified agent release."""

from __future__ import annotations

import base64
from datetime import datetime
import hashlib
import json
import logging
import re
import time

from .artifacts import VerifiedRelease, verify_release
from .state import (Deadline, PublicationError, RetentionIncomplete, SelectionIncomplete,
                    recover_build, retention_plan, stack_state)


_LOG = logging.getLogger(__name__)
_LOG.setLevel(logging.INFO)


def _error_code(exc: Exception) -> str:
    return getattr(exc, "response", {}).get("Error", {}).get("Code", "")


def _json_bytes(value) -> bytes:
    return (json.dumps(value, indent=2, ensure_ascii=False, default=_json_value) + "\n").encode()


def _json_value(value):
    if isinstance(value, datetime):
        return value.isoformat()
    raise TypeError(f"cannot serialize {type(value).__name__}")


class Publisher:
    def __init__(self, *, s3, cloudformation, microvms, lambdas, github, stack_name: str,
                 configured_bucket: str, base_version: str, deadline: Deadline, sleep=time.sleep):
        self.s3 = s3
        self.cf = cloudformation
        self.vms = microvms
        self.lambdas = lambdas
        self.github = github
        self.stack_name = stack_name
        self.bucket = configured_bucket
        self.base_version = base_version
        self.deadline = deadline
        self.sleep = sleep

    def _call(self, method, **kwargs):
        # Clients must use bounded connection/read timeouts and disabled retries.
        self.deadline.require(15)
        return method(**kwargs)

    def _stack(self):
        stacks = self._call(self.cf.describe_stacks, StackName=self.stack_name).get("Stacks", [])
        if len(stacks) != 1:
            raise PublicationError("agent stack is missing or ambiguous")
        return stacks[0]

    def _read_object(self, key):
        try:
            response = self._call(self.s3.get_object, Bucket=self.bucket, Key=key)
            body = response["Body"]
            chunks = []
            try:
                while True:
                    self.deadline.require(10)
                    chunk = body.read(1024 * 1024)
                    if not chunk:
                        break
                    chunks.append(chunk)
            finally:
                body.close()
            return b"".join(chunks)
        except Exception as exc:
            if _error_code(exc) in {"NoSuchKey", "NotFound", "404"}:
                return None
            raise

    def _put_immutable(self, key, data):
        try:
            self._call(self.s3.put_object, Bucket=self.bucket, Key=key, Body=data,
                       IfNoneMatch="*", ChecksumAlgorithm="SHA256")
        except Exception as exc:
            if _error_code(exc) not in {"PreconditionFailed", "ConditionalRequestConflict", "412", "409"}:
                raise
            if self._read_object(key) != data:
                raise PublicationError(f"immutable object conflicts: {key}") from exc

    def _pages(self, method, *, list_key="items", **kwargs):
        result = []
        token = None
        seen = set()
        for _ in range(1000):
            arguments = dict(kwargs)
            if token:
                arguments["nextToken"] = token
            page = self._call(method, **arguments)
            items = page.get(list_key)
            if not isinstance(items, list):
                raise PublicationError("incomplete AWS inventory")
            result.extend(items)
            token = page.get("nextToken")
            if not token:
                return result
            if token in seen:
                raise PublicationError("AWS inventory pagination did not advance")
            seen.add(token)
        raise PublicationError("AWS inventory exceeded page limit")

    def _wait(self, seconds):
        self.deadline.require(seconds + 15)
        self.sleep(seconds)

    def _objects(self):
        keys, token, seen = set(), None, set()
        for _ in range(1000):
            args = {"Bucket": self.bucket, "Prefix": "agent/"}
            if token:
                args["ContinuationToken"] = token
            page = self._call(self.s3.list_objects_v2, **args)
            keys.update(item["Key"] for item in page.get("Contents", []))
            if not page.get("IsTruncated"):
                return keys
            token = page.get("NextContinuationToken")
            if not token or token in seen:
                raise PublicationError("object inventory pagination did not advance")
            seen.add(token)
        raise PublicationError("object inventory exceeded page limit")

    def _in_use(self, image_arn, version):
        runs = self._pages(self.vms.list_microvms, imageIdentifier=image_arn, imageVersion=version)
        return any(run.get("state") != "TERMINATED" for run in runs)

    def retain(self, selection):
        """Retire only confirmed unused images and then their immutable bundles."""
        image_arn, selected = selection["imageArn"], selection["imageVersion"]

        def verify_selection():
            if stack_state(self._stack()) != stack_state(selection["stack"]):
                raise PublicationError("agent selection changed during retention")

        versions = self._pages(self.vms.list_microvm_image_versions, imageIdentifier=image_arn)
        keys = self._objects()
        in_use = {item["imageVersion"] for item in versions
                  if item.get("state") != "DELETED" and self._in_use(image_arn, item["imageVersion"])}
        plan = retention_plan(versions, image_arn=image_arn, selected=selected, bucket=self.bucket,
                              object_keys=keys, in_use=in_use)
        for item in plan.retire:
            version = item["imageVersion"]
            verify_selection()
            if self._in_use(image_arn, version):
                raise PublicationError("image became used during retention")
            if item["state"] != "DELETING":
                self._call(self.vms.delete_microvm_image_version, imageIdentifier=image_arn, imageVersion=version)
            while True:
                try:
                    state = self._call(self.vms.get_microvm_image_version, imageIdentifier=image_arn,
                                       imageVersion=version).get("state")
                except Exception as exc:
                    if _error_code(exc) == "ResourceNotFoundException":
                        break
                    raise
                if state == "DELETED":
                    break
                if state not in {"DELETING", "SUCCESSFUL", "FAILED"}:
                    raise PublicationError(f"image deletion did not complete: {state}")
                self._wait(5)
        after = self._pages(self.vms.list_microvm_image_versions, imageIdentifier=image_arn)
        remaining = {item["imageVersion"] for item in after if item.get("state") != "DELETED"}
        expected = {item["imageVersion"] for item in versions if item.get("state") != "DELETED"} - {
            item["imageVersion"] for item in plan.retire}
        if remaining != expected:
            raise PublicationError("image inventory changed or deletion remains incomplete")
        verify_selection()
        pattern = re.compile(r"agent/(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)/")
        stale = sorted(key for key in keys if pattern.match(key)
                       and not any(key.startswith(prefix) for prefix in plan.protected_prefixes))
        for start in range(0, len(stale), 1000):
            response = self._call(self.s3.delete_objects, Bucket=self.bucket,
                                  Delete={"Objects": [{"Key": key} for key in stale[start:start + 1000]]})
            if response.get("Errors"):
                raise PublicationError("one or more retired source objects could not be deleted")
        if set(stale) & self._objects():
            raise PublicationError("retired source objects remain after deletion")
        verify_selection()
        return [item["imageVersion"] for item in plan.keep]

    def build_and_select(self, release: VerifiedRelease):
        """Stage and select the release; retention is a separate verified phase."""
        build_started = time.monotonic()
        before = self._stack()
        if before.get("StackStatus") not in {"CREATE_COMPLETE", "UPDATE_COMPLETE", "UPDATE_ROLLBACK_COMPLETE"}:
            raise PublicationError("agent stack is not stable")
        parameters = {p["ParameterKey"]: p["ParameterValue"] for p in before["Parameters"]}
        outputs = {p["OutputKey"]: p["OutputValue"] for p in before["Outputs"]}
        if outputs.get("ArtifactBucket") != self.bucket:
            raise PublicationError("configured bucket does not match the agent stack")
        if self._call(self.s3.get_bucket_versioning, Bucket=self.bucket).get("Status") is not None:
            raise PublicationError("agent artifact bucket must be unversioned")
        arn_parts = before["StackId"].split(":")
        if len(arn_parts) < 6:
            raise PublicationError("invalid agent stack ARN")
        partition, region, account = arn_parts[1], arn_parts[3], arn_parts[4]
        image_name = parameters["ImageName"]
        create = image_name == "disabled"
        if create:
            image_name = self.stack_name
        image_arn = f"arn:{partition}:lambda:{region}:{account}:microvm-image:{image_name}"
        base_arn = f"arn:{partition}:lambda:{region}:aws:microvm-image:al2023-1"
        managed = self._pages(self.vms.list_managed_microvm_image_versions, imageIdentifier=base_arn)
        if not any(item.get("imageVersion") == self.base_version and item.get("status") == "AVAILABLE" for item in managed):
            raise PublicationError("configured managed base version is not available")
        prefix = f"agent/{release.tag[7:]}/"
        for name, data in release.files.items():
            self._put_immutable(prefix + name, data)
        request = {
            "baseImageArn": base_arn, "baseImageVersion": self.base_version,
            "buildRoleArn": outputs["BuildRoleArn"], "codeArtifact": {"uri": f"s3://{self.bucket}/{prefix}microvm.zip"},
            "description": release.tag, "logging": {"cloudWatch": {"logGroup": outputs["LogGroup"]}},
            "egressNetworkConnectors": [f"arn:{partition}:lambda:{region}:aws:network-connector:aws-network-connector:INTERNET_EGRESS"],
            "cpuConfigurations": [{"architecture": "ARM_64"}], "resources": [{"minimumMemoryInMiB": 4096}],
            "hooks": json.loads(release.files["hooks.json"]),
        }
        saved = self._read_object(prefix + "build-input.json")
        if saved is not None:
            if json.loads(saved) != request:
                raise PublicationError("saved build input conflicts with the configured publication")
        else:
            saved = _json_bytes(request)
            self._put_immutable(prefix + "build-input.json", saved)
        token = hashlib.sha256(saved).hexdigest()
        receipt_data = self._read_object(prefix + "built.json")
        if receipt_data is not None:
            receipt = json.loads(receipt_data)
            if receipt.get("token") != token or receipt.get("imageArn") != image_arn:
                raise PublicationError("saved build receipt conflicts with the request")
            image_version = receipt["imageVersion"]
        else:
            try:
                inventory = self._pages(self.vms.list_microvm_image_versions, imageIdentifier=image_arn)
            except Exception as exc:
                if create and _error_code(exc) == "ResourceNotFoundException":
                    inventory = []
                else:
                    raise
            image_version = recover_build(inventory, request, image_arn)
            if image_version is None:
                arguments = dict(request, clientToken=token)
                if create:
                    result = self._call(self.vms.create_microvm_image, name=image_name, **arguments)
                else:
                    result = self._call(self.vms.update_microvm_image, imageIdentifier=image_arn, **arguments)
                if result.get("imageArn") != image_arn or not result.get("imageVersion"):
                    raise PublicationError("image build returned an unexpected identity")
                image_version = result["imageVersion"]
        while True:
            build = self._call(self.vms.get_microvm_image_version, imageIdentifier=image_arn, imageVersion=image_version)
            state = build.get("state")
            if state == "SUCCESSFUL":
                break
            if state not in {"PENDING", "IN_PROGRESS"}:
                raise PublicationError(f"image build did not succeed: {state}")
            self._wait(10)
        from .state import matching_build
        if (build.get("status") != "ACTIVE" or build.get("imageVersion") != image_version
                or not matching_build(build, request, image_arn)):
            raise PublicationError("built image does not match the saved request")
        image = self._call(self.vms.get_microvm_image, imageIdentifier=image_arn)
        if image.get("state") not in {"CREATED", "UPDATED"}:
            raise PublicationError("image is not ready")
        if receipt_data is None:
            self._put_immutable(prefix + "built.json", _json_bytes({"token": token, "imageArn": image_arn,
                "imageVersion": image_version, "release": release.manifest, "build": build}))
        _LOG.info("agent publication staging_build_seconds=%.3f", time.monotonic() - build_started)
        selection_started = time.monotonic()
        current = self._stack()
        if stack_state(before) != stack_state(current):
            raise PublicationError("agent stack changed during image build")
        current_release = self.github.current(release.tag)
        if current_release.revision != release.revision or current_release.digest != release.archive_digest:
            raise PublicationError("release identity changed before selection")
        replacements = {"ControllerBucket": self.bucket, "ControllerKey": prefix + "controller.zip",
                        "ImageName": image_name, "ImageVersion": image_version, "Release": release.tag[7:]}
        if not replacements.keys() <= parameters.keys():
            raise PublicationError("agent stack is missing selection parameters")
        update = [{"ParameterKey": key, "ParameterValue": replacements[key]} if key in replacements
                  else {"ParameterKey": key, "UsePreviousValue": True} for key in parameters]
        try:
            self._call(self.cf.update_stack, StackName=self.stack_name, UsePreviousTemplate=True,
                       Capabilities=["CAPABILITY_IAM"], Parameters=update)
        except Exception as exc:
            if _error_code(exc) != "ValidationError" or "No updates are to be performed" not in str(exc):
                if type(exc).__name__ in {"ReadTimeoutError", "ConnectionClosedError", "EndpointConnectionError"}:
                    raise SelectionIncomplete("stack update response was lost; retry to verify selection") from exc
                raise
        try:
            while True:
                selected = self._stack()
                if selected.get("StackStatus") not in {"UPDATE_IN_PROGRESS", "UPDATE_COMPLETE_CLEANUP_IN_PROGRESS"}:
                    break
                self._wait(5)
        except Exception as exc:
            raise SelectionIncomplete("stack update may still be running; retry to verify selection") from exc
        selected_parameters = {p["ParameterKey"]: p["ParameterValue"] for p in selected["Parameters"]}
        if selected.get("StackStatus") not in {"CREATE_COMPLETE", "UPDATE_COMPLETE"} or any(
            selected_parameters.get(key) != value for key, value in replacements.items()
        ):
            raise PublicationError("agent stack did not select the intended release")
        for key in parameters.keys() - replacements.keys():
            if selected_parameters.get(key) != parameters[key]:
                raise PublicationError("agent stack parameters changed during selection")
        controller = self._call(self.lambdas.get_function_configuration, FunctionName=outputs["ControllerArn"])
        digest = base64.b64encode(hashlib.sha256(release.files["controller.zip"]).digest()).decode()
        if controller.get("CodeSha256") != digest:
            raise PublicationError("live controller digest does not match the release")
        _LOG.info("agent publication selection_seconds=%.3f", time.monotonic() - selection_started)
        return {"imageArn": image_arn, "imageVersion": image_version, "stack": selected}

    def publish(self, tag: str):
        """Verify, select, and retain a release, returning only after all phases."""
        started = time.monotonic()
        info = self.github.current(tag)
        archive = self.github.download(info)
        release = verify_release(archive, tag=info.tag, revision=info.revision, archive_digest=info.digest)
        _LOG.info("agent publication download_validation_seconds=%.3f", time.monotonic() - started)
        started = time.monotonic()
        selection = self.build_and_select(release)
        _LOG.info("agent publication build_selection_seconds=%.3f", time.monotonic() - started)
        started = time.monotonic()
        try:
            retained = self.retain(selection)
        except Exception as exc:
            raise RetentionIncomplete(selection) from exc
        _LOG.info("agent publication retention_seconds=%.3f", time.monotonic() - started)
        return {"release": release.tag, "revision": release.revision, "archiveDigest": release.archive_digest,
                "imageArn": selection["imageArn"], "imageVersion": selection["imageVersion"], "retained": retained}
