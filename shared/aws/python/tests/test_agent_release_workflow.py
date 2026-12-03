import os
from pathlib import Path
import subprocess
import tempfile
import textwrap
import unittest


ROOT = Path(__file__).resolve().parents[4]
WORKFLOW = ROOT / ".github/workflows/release-agent.yml"
TAG = "agent-v1.2.3"
REVISION = "a" * 40


class AgentReleaseWorkflowTest(unittest.TestCase):
    def test_release_wiring_and_timeout_budget(self):
        workflow = WORKFLOW.read_text()
        self.assertIn("- release/versions/agent", workflow)
        self.assertLess(workflow.index("Require the agent publisher URL"), workflow.index("Publish immutable GitHub artifact"))
        self.assertIn("needs: release", workflow)
        self.assertIn("${{ needs.release.outputs.tag }}", workflow)
        self.assertIn("${{ needs.release.outputs.revision }}", workflow)
        self.assertIn("timeout-minutes: 33", workflow)
        self.assertIn("--max-time 1860", workflow)
        self.assertIn("cancel-in-progress: false", workflow)

    def run_publication(self, body, status="200", curl_exit=0):
        workflow = WORKFLOW.read_text()
        script = textwrap.dedent(workflow.split("      - name: Invoke the agent publisher", 1)[1]
                                 .split("        run: |\n", 1)[1])
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="agent-workflow-test-") as temp:
            mock = Path(temp) / "curl"
            mock.write_text(textwrap.dedent('''\
                #!/bin/sh
                set -eu
                output=''
                while [ "$#" -gt 0 ]; do
                  if [ "$1" = --output ]; then output=$2; shift 2; else shift; fi
                done
                printf '%s' "$MOCK_BODY" > "$output"
                printf '%s' "$MOCK_STATUS"
                exit "$MOCK_EXIT"
            '''))
            mock.chmod(0o755)
            env = {**os.environ, "PATH": f"{temp}:{os.environ['PATH']}", "TMPDIR": temp,
                   "TAG": TAG, "REVISION": REVISION, "AGENT_PUBLISH_URL": "https://example.test/",
                   "MOCK_BODY": body, "MOCK_STATUS": status, "MOCK_EXIT": str(curl_exit)}
            return subprocess.run(["sh", "-c", script], env=env, text=True, capture_output=True)

    def test_success_requires_exact_release_revision_and_image(self):
        good = '{"ok":true,"release":"' + TAG + '","revision":"' + REVISION + '","imageVersion":"2.0"}'
        self.assertEqual(self.run_publication(good).returncode, 0)
        for bad in (good.replace(TAG, "agent-v1.2.4"), good.replace(REVISION, "b" * 40),
                    good.replace('"2.0"', '""'), good.replace('"ok":true', '"ok":false'), "not json"):
            with self.subTest(body=bad):
                self.assertNotEqual(self.run_publication(bad).returncode, 0)

    def test_http_failure_incomplete_retention_and_timeout_fail_the_job(self):
        for body, status, exit_code in (("{}", "500", 0), ('{"stage":"retention"}', "503", 0), ("", "000", 28)):
            with self.subTest(status=status):
                self.assertNotEqual(self.run_publication(body, status, exit_code).returncode, 0)


if __name__ == "__main__":
    unittest.main()
