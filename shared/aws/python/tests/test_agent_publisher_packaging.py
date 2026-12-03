import os
import hashlib
from pathlib import Path
import subprocess
import tempfile
import unittest
import zipfile


ROOT = Path(__file__).resolve().parents[4]


class AgentPublisherPackagingTest(unittest.TestCase):
    def test_deploy_packages_locked_microvm_sdk(self):
        (ROOT / "tmp").mkdir(exist_ok=True)
        with tempfile.TemporaryDirectory(dir=ROOT / "tmp", prefix="agent-publisher-package-") as temp:
            output = Path(temp) / "admin.zip"
            script = r'''
                set -eu
                . scripts/aws_lib.sh
                txing_ensure_tmpdir() { :; }
                preflight_named_log_groups() { :; }
                ensure_artifact_bucket() { printf '%s\n' fake-bucket; }
                aws() {
                  case "$1 $2" in
                    'cloudformation package')
                      shift 2
                      while [ "$#" -gt 0 ]; do
                        case "$1" in
                          --template-file) source_template=$2; shift 2 ;;
                          --output-template-file) destination_template=$2; shift 2 ;;
                          *) shift ;;
                        esac
                      done
                      cp "$source_template" "$destination_template" ;;
                    's3api head-object') return 0 ;;
                    'cloudformation deploy') cp "$admin_zip" "$TEST_OUTPUT" ;;
                    *) return 1 ;;
                  esac
                }
                deploy_template fake-stack "$TEST_TEMPLATE"
            '''
            env = {**os.environ, "TMPDIR": temp, "TEST_OUTPUT": str(output),
                   "UV_CACHE_DIR": str(ROOT / "tmp/uv-cache")}
            hashes = []
            for name in ("aws-clean-stack", "aws-enlist-txing", "aws-publish-release", "aws-publish-agent"):
                env["TEST_TEMPLATE"] = f"lambdas/{name}/template.yaml"
                result = subprocess.run(["sh", "-c", script], cwd=ROOT / "shared/aws", env=env,
                                        capture_output=True, text=True, timeout=180)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                hashes.append(hashlib.sha256(output.read_bytes()).hexdigest())
            self.assertEqual(len(set(hashes)), 1, "same locked inputs must produce identical bundles")
            with zipfile.ZipFile(output) as bundle:
                names = {name.removeprefix("./") for name in bundle.namelist()}
                self.assertIn("aws_admin/publish_agent/handler.py", names)
                self.assertIn("boto3/__init__.py", names)
                self.assertIn("botocore/data/lambda-microvms/2025-09-09/service-2.json.gz", names)
                self.assertLess(output.stat().st_size, 50 * 1024 * 1024)
                self.assertLess(sum(info.file_size for info in bundle.infolist()), 250 * 1024 * 1024)

    def test_function_url_is_public_only_through_the_url_and_serialized(self):
        template = (ROOT / "shared/aws/lambdas/aws-publish-agent/template.yaml").read_text()
        for expected in ("Timeout: 1800", "MemorySize: 3008", "ReservedConcurrentExecutions: 1", "AuthType: NONE",
                         "lambda:InvokeFunctionUrl", "lambda:InvokeFunction', FunctionName:",
                         "InvokedViaFunctionUrl: true", "TXING_AGENT_BASE_IMAGE_VERSION: !Ref ManagedBaseVersion",
                         "arn:${AWS::Partition}:s3:::${AgentArtifactBucket}/agent/*",
                         "microvm-image:${AgentImageName}"):
            with self.subTest(expected=expected):
                self.assertIn(expected, template)

    def test_all_admin_templates_use_python_315(self):
        for name in ("aws-clean-stack", "aws-enlist-txing", "aws-publish-release", "aws-publish-agent"):
            with self.subTest(name=name):
                template = (ROOT / "shared/aws/lambdas" / name / "template.yaml").read_text()
                self.assertIn("Runtime: python3.15", template)
                self.assertNotIn("Runtime: python3.12", template)


if __name__ == "__main__":
    unittest.main()
