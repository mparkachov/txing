"""Conservative decisions shared by the agent publisher's AWS operations."""

from __future__ import annotations

from dataclasses import dataclass
import re
import time


class PublicationError(RuntimeError):
    pass


class StaleRelease(PublicationError):
    pass


class SelectionIncomplete(PublicationError):
    """An issued stack update may still be running; verify on retry."""


class RetentionIncomplete(PublicationError):
    """The release was selected but retention did not complete."""

    def __init__(self, selection):
        super().__init__("release selected but retention is incomplete")
        self.selection = selection


@dataclass(frozen=True)
class Deadline:
    """Leave time to return a structured response before Lambda terminates."""

    end: float
    reserve: float = 15.0

    @classmethod
    def from_remaining_ms(cls, milliseconds: int, *, now=time.monotonic) -> "Deadline":
        return cls(now() + min(milliseconds / 1000, 1800))

    def remaining(self, *, now=time.monotonic) -> float:
        return max(0.0, self.end - now() - self.reserve)

    def require(self, seconds: float = 0, *, now=time.monotonic) -> None:
        if self.remaining(now=now) <= seconds:
            raise PublicationError("publication deadline reached")


def stack_state(stack: dict) -> tuple:
    """Include all parameters and timestamps in the concurrent-change guard."""
    parameters = stack.get("Parameters", [])
    if len({item["ParameterKey"] for item in parameters}) != len(parameters):
        raise PublicationError("duplicate stack parameters")
    return (stack.get("StackId"), stack.get("StackStatus"), stack.get("LastUpdatedTime"),
            tuple(sorted((item["ParameterKey"], item.get("ParameterValue")) for item in parameters)))


def _matches_base(actual: str, requested: str) -> bool:
    if not isinstance(actual, str) or not isinstance(requested, str):
        return False
    if re.fullmatch(r"0|[1-9][0-9]*", requested):
        return re.fullmatch(rf"{requested}(?:\.(?:0|[1-9][0-9]*))?", actual) is not None
    return actual == requested


def matching_build(candidate: dict, request: dict, image_arn: str) -> bool:
    if candidate.get("imageArn") != image_arn:
        return False
    if candidate.get("additionalOsCapabilities", []) != request.get("additionalOsCapabilities", []):
        return False
    if candidate.get("environmentVariables", {}) != request.get("environmentVariables", {}):
        return False
    return all((_matches_base(candidate.get(key), value) if key == "baseImageVersion"
                else candidate.get(key) == value) for key, value in request.items())


def recover_build(versions: list[dict], request: dict, image_arn: str) -> str | None:
    matches = [item for item in versions if matching_build(item, request, image_arn)]
    if len(matches) > 1:
        raise PublicationError("multiple versions match the saved build")
    if matches:
        version = matches[0].get("imageVersion")
        if not isinstance(version, str) or not version:
            raise PublicationError("matching build has no image version")
        return version
    uri = request["codeArtifact"]["uri"]
    if any(item.get("codeArtifact", {}).get("uri") == uri for item in versions):
        raise PublicationError("artifact already has a conflicting image build")
    return None


_PREFIX = re.compile(r"agent/(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)/microvm\.zip\Z")
_BUNDLE = frozenset({"microvm.zip", "controller.zip", "provenance.zip", "hooks.json", "stack.yaml",
                     "release.json", "SHA256SUMS", "build-input.json", "built.json"})


@dataclass(frozen=True)
class RetentionPlan:
    keep: tuple[dict, ...]
    retire: tuple[dict, ...]
    protected_prefixes: frozenset[str]


def retention_plan(versions: list[dict], *, image_arn: str, selected: str,
                   bucket: str, object_keys: set[str], in_use: set[str]) -> RetentionPlan:
    """Refuse cleanup on incomplete inventory, missing bundles, or stale selection."""
    base = f"s3://{bucket}/"
    active = [item for item in versions if item.get("state") != "DELETED"]
    prefixes = {}
    seen = set()
    for item in active:
        version, uri = item.get("imageVersion"), item.get("codeArtifact", {}).get("uri", "")
        if (item.get("imageArn") != image_arn or not isinstance(version, str) or not version
                or version in seen or item.get("state") not in {"SUCCESSFUL", "FAILED", "DELETING", "DELETE_FAILED"}
                or not uri.startswith(base) or not _PREFIX.fullmatch(uri[len(base):])):
            raise PublicationError("incomplete or foreign image inventory")
        seen.add(version)
        prefixes[version] = uri[len(base):-len("microvm.zip")]
    successful = [item for item in active if item["state"] == "SUCCESSFUL"]
    try:
        successful.sort(key=lambda item: (item["createdAt"], item["imageVersion"]), reverse=True)
    except (KeyError, TypeError) as exc:
        raise PublicationError("image inventory has invalid creation times") from exc
    keep = successful[:2]
    if selected not in {item["imageVersion"] for item in keep}:
        raise PublicationError("selected image is outside the two newest successful builds")
    protected = {item["imageVersion"] for item in keep} | in_use
    protected_prefixes = frozenset(prefixes[version] for version in protected if version in prefixes)
    if any(prefix + name not in object_keys for prefix in protected_prefixes for name in _BUNDLE):
        raise PublicationError("retained image bundle is incomplete")
    return RetentionPlan(tuple(keep), tuple(item for item in active if item["imageVersion"] not in protected),
                         protected_prefixes)
