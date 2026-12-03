"""Resolve the current agent release and its immutable GitHub identity."""

from __future__ import annotations

from dataclasses import dataclass
import json
import re
import urllib.error
import urllib.parse
import urllib.request

from .state import Deadline, PublicationError, StaleRelease


_TAG = re.compile(r"agent-v(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\Z")
_SHA = re.compile(r"[0-9a-f]{40}\Z")
_DIGEST = re.compile(r"sha256:[0-9a-f]{64}\Z")
_ASSET = "txing-agent-release-linux-arm64.zip"


@dataclass(frozen=True)
class Release:
    tag: str
    revision: str
    digest: str
    asset_url: str


class GitHub:
    def __init__(self, repository: str, deadline: Deadline):
        if not re.fullmatch(r"[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+", repository):
            raise PublicationError("invalid configured GitHub repository")
        self.api = f"https://api.github.com/repos/{repository}"
        self.deadline = deadline

    def _open(self, url: str):
        self.deadline.require(1)
        request = urllib.request.Request(url, headers={"User-Agent": "txing-agent-publisher",
                                                       "Accept": "application/vnd.github+json"})
        try:
            return urllib.request.urlopen(request, timeout=min(30, self.deadline.remaining()))
        except (urllib.error.URLError, OSError) as exc:
            raise PublicationError("GitHub request failed") from exc

    def _json(self, url: str):
        try:
            with self._open(url) as response:
                return json.load(response)
        except (ValueError, OSError) as exc:
            raise PublicationError("invalid GitHub response") from exc

    def current(self, requested: str) -> Release:
        if not _TAG.fullmatch(requested):
            raise PublicationError("invalid agent release tag")
        candidates = []
        for page in range(1, 101):
            records = self._json(f"{self.api}/releases?per_page=100&page={page}")
            if not isinstance(records, list):
                raise PublicationError("invalid GitHub release inventory")
            for record in records:
                if not isinstance(record, dict) or record.get("draft") or record.get("prerelease"):
                    continue
                match = _TAG.fullmatch(record.get("tag_name", ""))
                if match:
                    candidates.append((tuple(map(int, match.groups())), record))
            if len(records) < 100:
                break
        else:
            raise PublicationError("GitHub release inventory exceeded page limit")
        if not candidates:
            raise PublicationError("no current agent release")
        record = max(candidates, key=lambda item: item[0])[1]
        if record["tag_name"] != requested:
            raise StaleRelease("requested agent release is not current")
        assets = [asset for asset in record.get("assets", []) if asset.get("name") == _ASSET]
        if len(assets) != 1:
            raise PublicationError("agent release must have exactly one archive")
        asset = assets[0]
        digest, url = asset.get("digest"), asset.get("browser_download_url")
        if not isinstance(digest, str) or not _DIGEST.fullmatch(digest):
            raise PublicationError("GitHub archive digest is unavailable")
        if not isinstance(url, str) or not url.startswith("https://github.com/"):
            raise PublicationError("invalid GitHub asset URL")
        tag = urllib.parse.quote(requested, safe="")
        ref = self._json(f"{self.api}/git/ref/tags/{tag}")
        obj = ref.get("object", {}) if isinstance(ref, dict) else {}
        for _ in range(5):
            kind, revision = obj.get("type"), obj.get("sha")
            if not isinstance(revision, str) or not _SHA.fullmatch(revision):
                raise PublicationError("invalid Git tag revision")
            if kind == "commit":
                return Release(requested, revision, digest, url)
            if kind != "tag":
                raise PublicationError("Git tag does not resolve to a commit")
            record = self._json(f"{self.api}/git/tags/{revision}")
            obj = record.get("object", {}) if isinstance(record, dict) else {}
        raise PublicationError("Git tag nesting limit exceeded")

    def download(self, release: Release) -> bytes:
        parts = []
        try:
            with self._open(release.asset_url) as response:
                while True:
                    self.deadline.require(1)
                    chunk = response.read(1024 * 1024)
                    if not chunk:
                        break
                    parts.append(chunk)
        except OSError as exc:
            raise PublicationError("agent archive download failed") from exc
        if not parts:
            raise PublicationError("agent archive is empty")
        return b"".join(parts)
