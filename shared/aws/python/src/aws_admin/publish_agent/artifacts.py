"""Verify the complete immutable agent release before touching AWS."""

from __future__ import annotations

from dataclasses import dataclass
import hashlib
import io
import json
import re
import tarfile
import zipfile


class ArtifactError(ValueError):
    """The release cannot be proven to be the requested artifact."""


_TAG = re.compile(r"agent-v(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\Z")
_REVISION = re.compile(r"[0-9a-f]{40}\Z")
_CHECKSUM = re.compile(r"([0-9a-f]{64})  (.+)\Z")
_FILES = frozenset({"microvm.zip", "controller.zip", "provenance.zip", "hooks.json", "stack.yaml"})


@dataclass(frozen=True)
class VerifiedRelease:
    tag: str
    revision: str
    archive_digest: str
    manifest: dict
    files: dict[str, bytes]


def _sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _verified_zip(data: bytes) -> dict[str, bytes]:
    try:
        with zipfile.ZipFile(io.BytesIO(data)) as archive:
            entries = archive.infolist()
            names = [entry.filename for entry in entries]
            if len(names) != len(set(names)) or any(
                entry.is_dir() or entry.filename.startswith("/")
                or any(part in ("", ".", "..") for part in entry.filename.split("/"))
                or "\\" in entry.filename
                for entry in entries
            ):
                raise ArtifactError("unsafe or duplicate archive entries")
            files = {entry.filename: archive.read(entry) for entry in entries}
    except (zipfile.BadZipFile, RuntimeError, OSError) as exc:
        raise ArtifactError("invalid release archive") from exc
    try:
        lines = files["SHA256SUMS"].decode("utf-8").splitlines()
        checksums = {}
        for line in lines:
            match = _CHECKSUM.fullmatch(line)
            if match is None or match[2] in checksums:
                raise ArtifactError("invalid archive checksum list")
            checksums[match[2]] = match[1]
        if set(checksums) != set(files) - {"SHA256SUMS"}:
            raise ArtifactError("archive checksum list does not cover its contents")
        if any(_sha(files[name]) != digest for name, digest in checksums.items()):
            raise ArtifactError("archive checksum mismatch")
    except (KeyError, UnicodeDecodeError) as exc:
        raise ArtifactError("archive checksum list is missing or invalid") from exc
    return files


def _verify_source(provenance: dict[str, bytes]) -> None:
    try:
        checksums = {}
        for line in provenance["source-sha256.txt"].decode("utf-8").splitlines():
            match = _CHECKSUM.fullmatch(line)
            if match is None or match[2] in checksums:
                raise ArtifactError("invalid source checksum manifest")
            checksums[match[2]] = match[1]
        if not checksums:
            raise ArtifactError("empty source checksum manifest")
        with tarfile.open(fileobj=io.BytesIO(provenance["source.tar"]), mode="r:") as source:
            members = source.getmembers()
            names = [member.name for member in members]
            if (len(names) != len(set(names)) or set(names) != set(checksums)
                    or any(not member.isfile() or member.name.startswith("/")
                           or any(part in ("", ".", "..") for part in member.name.split("/"))
                           for member in members)):
                raise ArtifactError("source archive does not match the manifest")
            for member in members:
                stream = source.extractfile(member)
                if stream is None or _sha(stream.read()) != checksums[member.name]:
                    raise ArtifactError("source archive checksum mismatch")
    except (KeyError, UnicodeDecodeError, tarfile.TarError, OSError) as exc:
        raise ArtifactError("invalid source provenance") from exc


def verify_release(data: bytes, *, tag: str, revision: str, archive_digest: str) -> VerifiedRelease:
    """Check GitHub's archive digest and every archive's checksums and identity."""
    match = _TAG.fullmatch(tag)
    if not match or not _REVISION.fullmatch(revision):
        raise ArtifactError("invalid release identity")
    if archive_digest != "sha256:" + _sha(data):
        raise ArtifactError("GitHub archive digest mismatch")
    files = _verified_zip(data)
    if set(files) != _FILES | {"release.json", "SHA256SUMS"}:
        raise ArtifactError("unexpected release contents")
    try:
        manifest = json.loads(files["release.json"])
        if not isinstance(manifest, dict):
            raise ArtifactError("invalid release manifest")
        if (manifest.get("component") != "agent" or manifest.get("version") != tag[7:]
                or manifest.get("architecture") != "linux/arm64" or manifest.get("clean") is not True
                or manifest.get("revision") != revision):
            raise ArtifactError("release manifest does not match the requested clean ARM64 revision")
        hashes = manifest.get("files")
        if not isinstance(hashes, dict) or set(hashes) != _FILES or any(
            hashes[name] != _sha(files[name]) for name in _FILES
        ):
            raise ArtifactError("release manifest file digests do not match")
        for name in ("microvm.zip", "controller.zip"):
            _verified_zip(files[name])
        provenance = _verified_zip(files["provenance.zip"])
        if (provenance["source-revision.txt"].decode("utf-8").strip() != revision
                or provenance["source-status.txt"] != b""
                or provenance["build-id.txt"].decode("utf-8").strip() != manifest.get("buildId")
                or _sha(provenance["source-sha256.txt"]) != manifest.get("buildId")):
            raise ArtifactError("source provenance does not match the release manifest")
        _verify_source(provenance)
    except (KeyError, UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise ArtifactError("invalid release manifest or provenance") from exc
    return VerifiedRelease(tag=tag, revision=revision, archive_digest=archive_digest, manifest=manifest, files=files)
