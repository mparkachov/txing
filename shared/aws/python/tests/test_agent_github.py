import unittest

from aws_admin.publish_agent.github import GitHub
from aws_admin.publish_agent.state import Deadline, PublicationError


REVISION = "a" * 40


class StubGitHub(GitHub):
    def __init__(self, records, objects=None):
        super().__init__("owner/repo", Deadline(10**12))
        self.records = records
        self.objects = objects or {"type": "commit", "sha": REVISION}

    def _json(self, url):
        if "/releases?" in url:
            return self.records
        if "/git/ref/" in url:
            return {"object": self.objects}
        if "/git/tags/" in url:
            return {"object": {"type": "commit", "sha": REVISION}}
        raise AssertionError(url)


def record(tag):
    return {"tag_name": tag, "assets": [{"name": "txing-agent-release-linux-arm64.zip",
            "digest": "sha256:" + "b" * 64, "browser_download_url": "https://github.com/owner/repo/archive.zip"}]}


class AgentGitHubTest(unittest.TestCase):
    def test_selects_current_semantic_version_and_resolves_annotated_tag(self):
        client = StubGitHub([record("agent-v1.9.0"), record("agent-v1.10.0")],
                            {"type": "tag", "sha": "c" * 40})
        result = client.current("agent-v1.10.0")
        self.assertEqual(result.revision, REVISION)
        with self.assertRaises(PublicationError):
            client.current("agent-v1.9.0")

    def test_rejects_missing_digest_and_duplicate_asset(self):
        item = record("agent-v1.0.0")
        item["assets"][0]["digest"] = None
        with self.assertRaises(PublicationError):
            StubGitHub([item]).current("agent-v1.0.0")
        item = record("agent-v1.0.0")
        item["assets"].append(item["assets"][0])
        with self.assertRaises(PublicationError):
            StubGitHub([item]).current("agent-v1.0.0")


if __name__ == "__main__":
    unittest.main()
