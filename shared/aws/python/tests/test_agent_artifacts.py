import hashlib
import io
import json
import tarfile
import unittest
import zipfile

from aws_admin.publish_agent.artifacts import ArtifactError, verify_release


REVISION = "a" * 40


def sha(data):
    return hashlib.sha256(data).hexdigest()


def archive(files):
    files = dict(files)
    files["SHA256SUMS"] = "".join(f"{sha(value)}  {name}\n" for name, value in sorted(files.items())).encode()
    output = io.BytesIO()
    with zipfile.ZipFile(output, "w") as z:
        for name, value in files.items():
            z.writestr(name, value)
    return output.getvalue()


def release(*, manifest_changes=None, provenance_changes=None, inner=None):
    source = b"int main() {}\n"
    source_hashes = f"{sha(source)}  agent/main.cpp\n".encode()
    output = io.BytesIO()
    with tarfile.open(fileobj=output, mode="w") as tar:
        item = tarfile.TarInfo("agent/main.cpp")
        item.size = len(source)
        tar.addfile(item, io.BytesIO(source))
    provenance = {
        "source-revision.txt": (REVISION + "\n").encode(),
        "source-status.txt": b"",
        "source-sha256.txt": source_hashes,
        "build-id.txt": (sha(source_hashes) + "\n").encode(),
        "source.tar": output.getvalue(),
    }
    provenance.update(provenance_changes or {})
    files = {
        "microvm.zip": inner or archive({"Dockerfile": b"FROM example"}),
        "controller.zip": archive({"bootstrap": b"binary"}),
        "provenance.zip": archive(provenance),
        "hooks.json": b"{}",
        "stack.yaml": b"Resources: {}",
    }
    manifest = {
        "component": "agent", "version": "1.2.3", "architecture": "linux/arm64",
        "revision": REVISION, "clean": True, "buildId": sha(source_hashes),
        "files": {name: sha(value) for name, value in files.items()},
    }
    manifest.update(manifest_changes or {})
    files["release.json"] = json.dumps(manifest).encode()
    return archive(files)


class AgentArtifactsTest(unittest.TestCase):
    def verify(self, data, **kwargs):
        return verify_release(data, tag=kwargs.get("tag", "agent-v1.2.3"),
                              revision=kwargs.get("revision", REVISION),
                              archive_digest=kwargs.get("digest", "sha256:" + sha(data)))

    def test_valid_release(self):
        result = self.verify(release())
        self.assertEqual(result.revision, REVISION)
        self.assertEqual(result.manifest["version"], "1.2.3")

    def test_rejects_bad_identity_digest_and_dirty_provenance(self):
        data = release()
        for kwargs in ({"tag": "agent-v01.2.3"}, {"revision": "b" * 40}, {"digest": "sha256:" + "0" * 64}):
            with self.subTest(kwargs=kwargs), self.assertRaises(ArtifactError):
                self.verify(data, **kwargs)
        for kwargs in ({"manifest_changes": {"clean": False}},
                       {"provenance_changes": {"source-status.txt": b" M source\n"}},
                       {"provenance_changes": {"source-sha256.txt": b"altered"}},
                       {"provenance_changes": {"source.tar": b"altered"}}):
            with self.subTest(kwargs=kwargs), self.assertRaises(ArtifactError):
                self.verify(release(**kwargs))

    def test_rejects_inner_checksum_failure_even_with_valid_outer_hashes(self):
        output = io.BytesIO()
        with zipfile.ZipFile(output, "w") as z:
            z.writestr("Dockerfile", b"changed")
            z.writestr("SHA256SUMS", f"{'0' * 64}  Dockerfile\n")
        with self.assertRaises(ArtifactError):
            self.verify(release(inner=output.getvalue()))

    def test_rejects_unsafe_archive_paths(self):
        with self.assertRaises(ArtifactError):
            self.verify(release(inner=archive({"../escape": b"x"})))


if __name__ == "__main__":
    unittest.main()
