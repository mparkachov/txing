from __future__ import annotations

import os
import re
import subprocess
import tempfile
from pathlib import Path
import unittest


AWS_DIR = Path(__file__).resolve().parents[2]
REPO_ROOT = AWS_DIR.parents[1]


def _write_fake_aws(bin_dir: Path) -> None:
    aws = bin_dir / "aws"
    aws.write_text(
        """#!/bin/sh
set -eu
case "$1 $2 ${3:-}" in
  "configure get region")
    printf 'eu-central-1\\n'
    ;;
  "sts get-caller-identity "*)
    printf '123456789012\\n'
    ;;
  "cloudformation describe-stacks "*)
    printf 'CREATE_COMPLETE\\n'
    ;;
  "iot describe-endpoint "*)
    printf 'abc123-ats.iot.eu-central-1.amazonaws.com\\n'
    ;;
  "iot get-indexing-configuration "*)
    joined=" $* "
    case "$joined" in
      *ThingConnectivityIndexingMode*|*thingConnectivityIndexingMode*)
      printf 'STATUS\\n'
      ;;
      *ThingIndexingMode*|*thingIndexingMode*)
      printf 'REGISTRY\\n'
      ;;
      *)
      printf '{}\\n'
      ;;
    esac
    ;;
  "ssm put-parameter "*)
    printf '{}\\n'
    ;;
  "ssm delete-parameter "*)
    printf '{}\\n'
    ;;
  "ssm get-parameter "*)
    joined=" $* "
    case "$joined" in
      *"/txing/stack/ReleasePublisherFunctionName"*|*"ReleasePublisherFunctionName"*)
        printf 'town-aws-publish-release\\n'
        ;;
      *"/txing/stack/EnlistFunctionName"*|*"EnlistFunctionName"*)
        printf 'town-aws-enlist-txing\\n'
        ;;
      *"/txing/stack/WitnessFunctionName"*|*"WitnessFunctionName"*)
        printf 'town-witness\\n'
        ;;
      *"/txing/stack/CloudRigRuntimeFunctionName"*|*"CloudRigRuntimeFunctionName"*)
        printf 'town-cloud-rig\\n'
        ;;
      *"/txing/stack/CloudMcuRuntimeFunctionName"*|*"CloudMcuRuntimeFunctionName"*)
        printf 'town-cloud-mcu\\n'
        ;;
      *)
        printf 'txing-parameter-value\\n'
        ;;
    esac
    ;;
  "ssm get-parameters-by-path "*)
    printf '[]\\n'
    ;;
  *)
    printf '{}\\n'
    ;;
esac
""",
        encoding="utf-8",
    )
    aws.chmod(0o755)


def _native_aws_env(bin_dir: Path, *, stack: str | None = "town") -> dict[str, str]:
    env = os.environ.copy()
    env["PATH"] = f"{bin_dir}{os.pathsep}{env.get('PATH', '')}"
    for name in (
        "AWS_REGION",
        "AWS_DEFAULT_REGION",
        "AWS_PROFILE",
        "AWS_DEFAULT_PROFILE",
        "AWS_SELECTED_PROFILE",
        "AWS_SHARED_CREDENTIALS_FILE",
        "TXING_RIG_ID",
        "TXING_THING_ID",
    ):
        env.pop(name, None)
    if stack is None:
        env.pop("TXING_AWS_STACK", None)
        env["AWS_STACK_NAME"] = "legacy-stack"
    else:
        env["TXING_AWS_STACK"] = stack
    return env


def tracked_files_list() -> list[str] | None:
    """Tracked paths, or None when git cannot answer (e.g. ownership checks)."""
    import subprocess

    try:
        result = subprocess.run(
            ["git", "ls-files"],
            cwd=REPO_ROOT,
            capture_output=True,
            text=True,
            check=False,
        )
    except OSError:
        return None
    if result.returncode != 0:
        return None
    return result.stdout.splitlines()


class VersionEnvironmentTests(unittest.TestCase):
    def test_project_git_env_reports_dirty_state_without_root_version(self) -> None:
        with tempfile.TemporaryDirectory() as temp_dir:
            repo = Path(temp_dir)
            root_justfile = (REPO_ROOT / "justfile").read_text(encoding="utf-8")
            version_recipe = root_justfile.split("\n[private]\n_project-aws-env", 1)[0]
            (repo / "justfile").write_text(version_recipe, encoding="utf-8")
            subprocess.run(["git", "init"], cwd=repo, check=True, stdout=subprocess.PIPE)
            subprocess.run(
                ["git", "config", "user.email", "test@example.com"],
                cwd=repo,
                check=True,
            )
            subprocess.run(["git", "config", "user.name", "Test"], cwd=repo, check=True)
            subprocess.run(["git", "add", "justfile"], cwd=repo, check=True)
            subprocess.run(
                ["git", "commit", "-m", "initial"],
                cwd=repo,
                check=True,
                stdout=subprocess.PIPE,
            )

            clean = subprocess.run(
                ["just", "--justfile", str(repo / "justfile"), "_project-git-env"],
                cwd=repo,
                check=True,
                text=True,
                stdout=subprocess.PIPE,
            ).stdout
            self.assertIn("export TXING_GIT_DIRTY='false'", clean)
            self.assertNotIn("TXING_VERSION", clean)

            (repo / "dirty.txt").write_text("dirty\n", encoding="utf-8")
            dirty = subprocess.run(
                ["just", "--justfile", str(repo / "justfile"), "_project-git-env"],
                cwd=repo,
                check=True,
                text=True,
                stdout=subprocess.PIPE,
            ).stdout
            self.assertIn("export TXING_GIT_DIRTY='true'", dirty)
            self.assertNotIn("TXING_VERSION", dirty)
            self.assertNotIn("+g", dirty)

    def test_project_aws_env_uses_txing_stack_and_native_cli_region(self) -> None:
        with tempfile.TemporaryDirectory() as temp_dir:
            bin_dir = Path(temp_dir)
            _write_fake_aws(bin_dir)
            result = subprocess.run(
                [
                    "just",
                    "--justfile",
                    str(REPO_ROOT / "justfile"),
                    "_project-aws-env",
                    "aws",
                ],
                check=True,
                env=_native_aws_env(bin_dir),
                text=True,
                stdout=subprocess.PIPE,
            )

        self.assertIn("export TXING_AWS_STACK='town'", result.stdout)
        self.assertIn("export TXING_AWS_BASE_STACK='town-aws-base'", result.stdout)
        self.assertIn("export TXING_AWS_REGION='eu-central-1'", result.stdout)
        self.assertIn("export TXING_GIT_DIRTY=", result.stdout)
        removed_version_env = "TXING_" + "VERSION"
        self.assertNotIn(removed_version_env, result.stdout)
        self.assertNotIn(removed_version_env + "_BASE", result.stdout)
        self.assertNotIn("AWS_STACK_NAME", result.stdout)
        self.assertNotIn("AWS_SELECTED_PROFILE", result.stdout)
        self.assertNotIn("AWS_SHARED_CREDENTIALS_FILE", result.stdout)
        self.assertNotIn("AWS_COGNITO_DOMAIN_PREFIX", result.stdout)
        self.assertNotIn("AWS_ADMIN_EMAIL", result.stdout)
        self.assertNotIn("AWS_WEB_APP_URL", result.stdout)

    def test_project_aws_env_requires_txing_stack_without_legacy_fallback(self) -> None:
        with tempfile.TemporaryDirectory() as temp_dir:
            bin_dir = Path(temp_dir)
            _write_fake_aws(bin_dir)
            result = subprocess.run(
                [
                    "just",
                    "--justfile",
                    str(REPO_ROOT / "justfile"),
                    "_project-aws-env",
                    "aws",
                ],
                env=_native_aws_env(bin_dir, stack=None),
                text=True,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
            )

        self.assertNotEqual(result.returncode, 0)
        self.assertIn("Missing required TXING_AWS_STACK", result.stderr)

    def test_aws_docs_describe_native_cli_stack_inputs(self) -> None:
        aws_docs = (REPO_ROOT / "docs" / "aws.md").read_text(encoding="utf-8")
        install_docs = (REPO_ROOT / "docs" / "installation.md").read_text(
            encoding="utf-8"
        )

        self.assertTrue((REPO_ROOT / "shared" / "aws" / "deploy-init.example.json").exists())
        self.assertIn("fail unless `TXING_AWS_STACK` is", install_docs)
        self.assertIn("Txing identifiers come from environment variables", aws_docs)
        self.assertIn("native AWS CLI configuration", aws_docs)
        self.assertIn("`TXING_AWS_STACK`", aws_docs)

    def test_deploy_init_stores_web_admin_parameters_in_ssm(self) -> None:
        with tempfile.TemporaryDirectory() as temp_dir:
            bin_dir = Path(temp_dir) / "bin"
            bin_dir.mkdir()
            _write_fake_aws(bin_dir)
            parameter_file = Path(temp_dir) / "deploy-init.json"
            parameter_file.write_text(
                '{"CognitoDomainPrefix":"town","AdminEmail":"admin@example.com","WebAppUrl":"https://office.txing.dev"}',
                encoding="utf-8",
            )
            result = subprocess.run(
                [
                    "just",
                    "--justfile",
                    str(REPO_ROOT / "justfile"),
                    "aws::deploy-init",
                    str(parameter_file),
                ],
                check=True,
                env=_native_aws_env(bin_dir, stack=None),
                text=True,
                stdout=subprocess.PIPE,
            )

        self.assertIn("/txing/stack/CognitoDomainPrefix", result.stdout)
        self.assertIn("/txing/stack/AdminEmail", result.stdout)
        self.assertIn("/txing/stack/WebAppUrl", result.stdout)

    def test_delete_init_removes_web_admin_parameters_from_ssm(self) -> None:
        with tempfile.TemporaryDirectory() as temp_dir:
            bin_dir = Path(temp_dir) / "bin"
            bin_dir.mkdir()
            _write_fake_aws(bin_dir)
            result = subprocess.run(
                [
                    "just",
                    "--justfile",
                    str(REPO_ROOT / "justfile"),
                    "aws::delete-init",
                ],
                check=True,
                env=_native_aws_env(bin_dir, stack=None),
                text=True,
                stdout=subprocess.PIPE,
            )

        self.assertIn("/txing/stack/CognitoDomainPrefix", result.stdout)
        self.assertIn("/txing/stack/AdminEmail", result.stdout)
        self.assertIn("/txing/stack/WebAppUrl", result.stdout)

    def test_office_docs_describe_cognito_pool_user_enrollment(self) -> None:
        aws_docs = (REPO_ROOT / "docs" / "aws.md").read_text(encoding="utf-8")
        office_docs = (REPO_ROOT / "docs" / "components" / "office.md").read_text(
            encoding="utf-8"
        )
        normalized_aws_docs = " ".join(aws_docs.split())
        normalized_office_docs = " ".join(office_docs.split())

        self.assertIn(
            "The configured Cognito User Pool is the office access boundary",
            aws_docs,
        )
        self.assertIn(
            "Add additional office users in the AWS Cognito console",
            normalized_aws_docs,
        )
        self.assertIn("The seed user is named by `WebExpectedAdminEmail`", aws_docs)
        self.assertIn(
            "Office users are enrolled in the configured Cognito User Pool",
            office_docs,
        )
        self.assertIn("users in the AWS Cognito console", normalized_office_docs)
        self.assertNotIn("`VITE_ADMIN_EMAIL`", aws_docs)
        self.assertNotIn("`VITE_ADMIN_EMAIL`", office_docs)

    def test_aws_check_default_does_not_require_rig_or_device_ids(self) -> None:
        with tempfile.TemporaryDirectory() as temp_dir:
            bin_dir = Path(temp_dir)
            _write_fake_aws(bin_dir)
            result = subprocess.run(
                [
                    "just",
                    "--justfile",
                    str(REPO_ROOT / "justfile"),
                    "aws::check",
                ],
                check=True,
                env=_native_aws_env(bin_dir),
                text=True,
                stdout=subprocess.PIPE,
            )

        self.assertIn("ok: CloudFormation stack town-aws-base", result.stdout)
        self.assertIn("ok: AWS IoT Data-ATS endpoint", result.stdout)
        self.assertNotIn("Checking rig Python service environment", result.stdout)
        self.assertNotIn("Checking device Python service environment", result.stdout)

    def test_operator_aws_commands_use_native_cli_config(self) -> None:
        operator_files = [
            REPO_ROOT / "justfile",
            REPO_ROOT / "shared" / "aws" / "justfile",
            REPO_ROOT / "shared" / "aws" / "scripts" / "aws_lib.sh",
            REPO_ROOT / "rig" / "justfile",
            REPO_ROOT / "devices" / "unit" / "justfile",
            REPO_ROOT / "devices" / "common" / "board" / "justfile",
            REPO_ROOT / "devices" / "power-si" / "justfile",
            REPO_ROOT / "devices" / "power-nrf" / "justfile",
            REPO_ROOT / "office" / "justfile",
        ]
        for path in operator_files:
            text = path.read_text(encoding="utf-8")
            with self.subTest(path=path.relative_to(REPO_ROOT)):
                self.assertNotIn("AWS_SELECTED_PROFILE", text)
                self.assertNotIn("AWS_SHARED_CREDENTIALS_FILE", text)
                self.assertNotIn("AWS_COGNITO_DOMAIN_PREFIX", text)
                self.assertNotIn("AWS_ADMIN_EMAIL", text)
                self.assertNotIn("AWS_WEB_APP_URL", text)
                self.assertNotIn("--profile", text)
                self.assertNotRegex(text, r"(?<!aws-)--region\b")

    def test_rig_daemon_justfile_supports_local_control_and_cert(self) -> None:
        rig_justfile = (REPO_ROOT / "rig" / "justfile").read_text(encoding="utf-8")
        mac_justfile = (REPO_ROOT / "devices" / "mac" / "justfile").read_text(
            encoding="utf-8"
        )
        mac_readme = (REPO_ROOT / "devices" / "mac" / "README.md").read_text(
            encoding="utf-8"
        )
        aws_justfile = (REPO_ROOT / "shared" / "aws" / "justfile").read_text(
            encoding="utf-8"
        )
        aws_lib = (
            REPO_ROOT / "shared" / "aws" / "scripts" / "aws_lib.sh"
        ).read_text(encoding="utf-8")
        env_template = (REPO_ROOT / "rig" / "rig-daemon.env.template").read_text(
            encoding="utf-8"
        )

        self.assertIn("start config_dir=config_dir:", rig_justfile)
        self.assertIn("stop:", rig_justfile)
        self.assertIn("restart config_dir=config_dir:", rig_justfile)
        self.assertIn("status:", rig_justfile)
        self.assertIn("printf '%s: running pid=%s'", rig_justfile)
        self.assertIn("ipc: present path={{default_ipc_socket}}", rig_justfile)
        self.assertIn("status:", mac_justfile)
        self.assertIn("daemon_name=txing-mac-daemon", mac_justfile)
        self.assertIn("printf '%s: running pid=%s'", mac_justfile)
        self.assertIn("just mac::status", mac_readme)
        self.assertIn("start_daemon txing-sparkplug-manager", rig_justfile)
        self.assertIn("start_daemon txing-ble-connectivity", rig_justfile)
        self.assertIn("start_daemon txing-thread-connectivity", rig_justfile)
        self.assertIn("TXING_SPARKPLUG_MANAGER_ENABLED", rig_justfile)
        self.assertIn("TXING_BLE_CONNECTIVITY_ENABLED", rig_justfile)
        self.assertIn("TXING_THREAD_CONNECTIVITY_ENABLED", rig_justfile)
        self.assertIn('echo "$!" >"{{run_dir}}/${daemon_name}.pid"', rig_justfile)
        self.assertIn("TXING_RIG_IPC_SOCKET", rig_justfile)
        self.assertIn("install-mise-tools:", rig_justfile)
        self.assertNotIn("TXING_RIG_ENV_FILE", rig_justfile)
        self.assertNotIn("deploy target='auto'", rig_justfile)
        self.assertNotIn("check-greengrass-lite", rig_justfile)
        self.assertNotIn("greengrass", rig_justfile.lower())
        self.assertIn("cert thing_id='':", aws_justfile)
        self.assertIn("txing_generate_iot_certificate_bundle", aws_justfile)
        self.assertIn("RigRuntimeManagedPolicyArn", aws_lib)
        self.assertIn("txing-rig-daemon-$thing_id", aws_lib)
        self.assertIn("rig-daemon.env.template", aws_justfile)
        self.assertNotIn("publish-rig release='latest'", aws_justfile)
        self.assertNotIn("python -m aws_admin.publish_release rig --release", aws_justfile)
        self.assertIn("TXING_RIG_IPC_SOCKET=/run/txing-rig/rig-ipc.sock", env_template)
        self.assertIn("TXING_SPARKPLUG_MANAGER_ENABLED=true", env_template)
        self.assertIn("TXING_BLE_CONNECTIVITY_ENABLED=false", env_template)
        self.assertIn("TXING_THREAD_CONNECTIVITY_ENABLED=false", env_template)
        self.assertIn("TXING_BLE_NO_RADIO=false", env_template)
        self.assertNotIn("TXING_BLE_NO_BLE", env_template)

    def test_component_release_workflows_publish_only_component_assets(self) -> None:
        workflow_dir = REPO_ROOT / ".github" / "workflows"
        self.assertFalse((workflow_dir / "release.yml").exists())

        rig_workflow = (workflow_dir / "release-rig.yml").read_text(encoding="utf-8")
        lambda_workflow = (workflow_dir / "release-lambda.yml").read_text(encoding="utf-8")
        unit_workflow = (workflow_dir / "release-unit.yml").read_text(encoding="utf-8")
        tbot_workflow = (workflow_dir / "release-tbot.yml").read_text(encoding="utf-8")
        cyberbrick_workflow = (workflow_dir / "release-cyberbrick.yml").read_text(
            encoding="utf-8"
        )
        kvs_workflow = (workflow_dir / "release-kvs-master.yml").read_text(
            encoding="utf-8"
        )
        alpine_resolver = (
            workflow_dir.parent / "actions" / "resolve-board-alpine" / "action.yml"
        ).read_text(encoding="utf-8")
        board_musl_assertion = (
            REPO_ROOT / "release" / "scripts" / "assert-board-musl.sh"
        ).read_text(encoding="utf-8")
        board_smoke_script = (
            REPO_ROOT / "release" / "scripts" / "smoke-board-cross-distro.sh"
        ).read_text(encoding="utf-8")
        release_cli = (
            REPO_ROOT / "release" / "src" / "txing_release" / "cli.py"
        ).read_text(encoding="utf-8")
        release_justfile = (REPO_ROOT / "release" / "justfile").read_text(
            encoding="utf-8"
        )
        root_justfile = (REPO_ROOT / "justfile").read_text(encoding="utf-8")
        rig_justfile = (REPO_ROOT / "rig" / "justfile").read_text(encoding="utf-8")
        # All board device types build from the one shared board justfile.
        board_justfile = (
            REPO_ROOT / "devices" / "common" / "board" / "justfile"
        ).read_text(encoding="utf-8")
        unit_daemon_justfile = board_justfile
        cyberbrick_daemon_justfile = board_justfile
        artifacts_docs = (REPO_ROOT / "docs" / "artifacts.md").read_text(
            encoding="utf-8"
        )
        development_docs = (REPO_ROOT / "docs" / "development.md").read_text(
            encoding="utf-8"
        )

        workflows = {
            "rig": rig_workflow,
            "lambda": lambda_workflow,
            "unit": unit_workflow,
            "tbot": tbot_workflow,
            "cyberbrick": cyberbrick_workflow,
        }
        existing_go_workflows = {
            "rig": rig_workflow,
            "lambda": lambda_workflow,
        }
        for component, workflow in workflows.items():
            self.assertIn(f"name: Release {component}", workflow)
            self.assertIn("workflow_dispatch:", workflow)
            self.assertIn(f"group: txing-release-{component}-${{{{ github.ref }}}}", workflow)
            self.assertIn(f"RELEASE_COMPONENT: {component}", workflow)
            self.assertIn(f"RELEASE_VERSION_FILE: release/versions/{component}", workflow)
            self.assertIn(f"RELEASE_TAG_PREFIX: {component}-v", workflow)
            self.assertIn("version=\"$(tr -d '[:space:]' < \"$RELEASE_VERSION_FILE\")\"", workflow)
            self.assertIn('git tag --list "$RELEASE_TAG_PREFIX*"', workflow)
            self.assertIn('tag="${RELEASE_TAG_PREFIX}${version}"', workflow)
            self.assertIn('gh release view "$TAG"', workflow)
            self.assertIn('git ls-remote --exit-code --tags origin "refs/tags/$TAG"', workflow)
            self.assertIn('gh release create "$TAG"', workflow)
            self.assertIn("actions/upload-artifact@v7", workflow)
            self.assertIn("actions/download-artifact@v8", workflow)
            self.assertIn("merge-multiple: true", workflow)
            self.assertIn("--latest=false", workflow)
            self.assertNotIn("inputs:", workflow)
            self.assertNotIn("Pushed " + "VERSION", workflow)
            self.assertNotIn("< " + "VERSION", workflow)
            self.assertNotIn("git tag --list 'v*'", workflow)
            self.assertNotIn("python3 release/src/txing_release/cli.py check", workflow)
            self.assertNotIn("Prune old project releases", workflow)
            self.assertNotIn("gh release delete", workflow)
            self.assertNotIn("Release workflow is only allowed from main", workflow)
            self.assertNotIn("release/src/txing_release/cli.py bump", workflow)
            self.assertNotIn("Commit release bump", workflow)
            self.assertNotIn("git push origin", workflow)
            self.assertNotIn("VERSION_INPUT", workflow)
            self.assertNotIn("workflow-input", workflow)
            self.assertNotIn("curl git just", workflow)
            self.assertNotIn("JUST_VERSION", workflow)

        self.assertIn("name: Release KVS master", kvs_workflow)
        self.assertIn("workflow_dispatch:", kvs_workflow)
        self.assertIn("group: txing-release-kvs-master-${{ github.ref }}", kvs_workflow)
        self.assertIn("RELEASE_COMPONENT: kvs-master", kvs_workflow)
        self.assertIn("RELEASE_VERSION_FILE: release/versions/kvs-master", kvs_workflow)
        self.assertIn("RELEASE_TAG_PREFIX: kvs-master-v", kvs_workflow)
        self.assertIn("KVS_MASTER_BINARY: txing-board-kvs-master", kvs_workflow)
        self.assertIn(
            "KVS_MASTER_ASSET: txing-board-kvs-master-linux-aarch64.tar.gz",
            kvs_workflow,
        )
        self.assertIn('-DTXING_BOARD_KVS_MASTER_VERSION="$VERSION"', kvs_workflow)
        self.assertNotIn("TXING_BOARD_DEVICE_TYPE", kvs_workflow)
        self.assertIn("musl-libcamera", kvs_workflow)
        self.assertIn("release/scripts/assert-board-musl.sh", kvs_workflow)
        self.assertIn("release/scripts/smoke-board-cross-distro.sh", kvs_workflow)
        self.assertIn('gh release create "$TAG"', kvs_workflow)

        self.assertIn("build-go-rig-binary:", rig_workflow)
        self.assertIn("package_path: ./cmd/txing-sparkplug-manager", rig_workflow)
        self.assertIn("package_path: ./cmd/txing-ble-connectivity", rig_workflow)
        self.assertIn("package_path: ./cmd/txing-thread-connectivity", rig_workflow)
        self.assertIn("txing-sparkplug-manager-linux-aarch64.tar.gz", rig_workflow)
        self.assertIn("txing-ble-connectivity-linux-aarch64.tar.gz", rig_workflow)
        self.assertIn("txing-thread-connectivity-linux-aarch64.tar.gz", rig_workflow)
        self.assertIn("GOOS=linux GOARCH=arm64 CGO_ENABLED=1 go test ./...", rig_workflow)
        self.assertIn("github.com/mparkachov/txing/rig/internal/version.Version=${{ needs.metadata.outputs.version }}", rig_workflow)
        self.assertNotIn("build-lambda:", rig_workflow)
        self.assertNotIn("build-go-unit-daemon:", rig_workflow)
        self.assertNotIn("build-kvs-master:", rig_workflow)
        self.assertNotIn("build-hardware-worker:", rig_workflow)
        self.assertNotIn("txing-unit-daemon-linux-aarch64.tar.gz", rig_workflow)
        self.assertNotIn("txing-witness-lambda-linux-aarch64.zip", rig_workflow)
        self.assertNotIn("txing-aws-connectivity-linux-aarch64.tar.gz", rig_workflow)
        self.assertNotIn("txing-rig-deploy-linux-aarch64.tar.gz", rig_workflow)

        self.assertIn("build-lambda:", lambda_workflow)
        self.assertIn("package_path: ./cmd/txing-witness-lambda", lambda_workflow)
        self.assertIn("package_path: ./cmd/txing-cloud-rig-lambda", lambda_workflow)
        self.assertIn("package_path: ./cmd/txing-cloud-mcu-lambda", lambda_workflow)
        self.assertIn("version_package: txing.dev/witness/internal/version", lambda_workflow)
        self.assertIn("version_package: txing.dev/cloud-mcu-lambda/internal/version", lambda_workflow)
        self.assertIn("txing-witness-lambda-linux-aarch64.zip", lambda_workflow)
        self.assertIn("txing-cloud-rig-lambda-linux-aarch64.zip", lambda_workflow)
        self.assertIn("txing-cloud-mcu-lambda-linux-aarch64.zip", lambda_workflow)
        self.assertIn("GOOS=linux GOARCH=arm64 CGO_ENABLED=0 go test -tags lambda.norpc ./...", lambda_workflow)
        self.assertIn(
            '-ldflags="-s -w -X ${{ matrix.version_package }}.Version=${{ needs.metadata.outputs.version }}"',
            lambda_workflow,
        )
        self.assertIn("ELF 64-bit LSB executable, ARM aarch64", lambda_workflow)
        self.assertIn("statically linked", lambda_workflow)
        self.assertIn('zip -q "$asset_path" bootstrap', lambda_workflow)
        self.assertIn('archive_listing="$(unzip -Z1 "$asset_path")"', lambda_workflow)
        self.assertNotIn("build-go-rig-binary:", lambda_workflow)
        self.assertNotIn("build-go-unit-daemon:", lambda_workflow)
        self.assertNotIn("build-kvs-master:", lambda_workflow)
        self.assertNotIn("build-hardware-worker:", lambda_workflow)
        self.assertNotIn("txing-sparkplug-manager-linux-aarch64.tar.gz", lambda_workflow)
        self.assertNotIn("txing-unit-daemon-linux-aarch64.tar.gz", lambda_workflow)
        self.assertNotIn("txing-enlist-lambda-linux-aarch64.zip", lambda_workflow)

        self.assertIn("build:", unit_workflow)
        self.assertIn("matrix:", unit_workflow)
        self.assertIn("component: daemon", unit_workflow)
        self.assertIn("component: hardware-worker", unit_workflow)
        self.assertIn("txing-unit-daemon-linux-aarch64.tar.gz", unit_workflow)
        self.assertIn("txing-unit-hardware-worker-linux-aarch64.tar.gz", unit_workflow)
        self.assertIn("UNIT_DAEMON_ASSET: txing-unit-daemon-linux-aarch64.tar.gz", unit_workflow)
        self.assertIn("HARDWARE_WORKER_ASSET: txing-unit-hardware-worker-linux-aarch64.tar.gz", unit_workflow)
        self.assertNotIn("component: kvs-master", unit_workflow)
        self.assertNotIn("KVS_MASTER_ASSET", unit_workflow)
        self.assertNotIn("txing-board-kvs-master", unit_workflow)
        self.assertIn(
            "board-static-toolchain-alpine${{ needs.metadata.outputs.alpine_version }}",
            unit_workflow,
        )
        self.assertIn('test "$(uname -m)" = "aarch64"', unit_workflow)
        self.assertIn("libusrsctp-dev", unit_workflow)
        self.assertIn("libcamera-dev", unit_workflow)
        self.assertIn("grpc-plugins", unit_workflow)
        self.assertIn("cd devices/common/board/daemon", unit_workflow)
        self.assertIn("GOOS=linux GOARCH=arm64 CGO_ENABLED=0 go test ./...", unit_workflow)
        self.assertIn(
            "github.com/mparkachov/txing/devices/common/board/daemon"
            "/internal/daemon.DaemonVersion=$VERSION",
            unit_workflow,
        )
        # The device identity is injected alongside the version: one shared
        # implementation serves every board device type.
        self.assertIn(
            "github.com/mparkachov/txing/devices/common/board/daemon"
            "/internal/daemon.DeviceType=unit",
            unit_workflow,
        )
        self.assertNotIn("-linkmode=external", unit_workflow)
        self.assertNotIn("TXING_AWS_KVS_WEBRTC_SDK_GIT_TAG", unit_workflow)
        self.assertIn(
            "release/scripts/build-board-static-toolchain.sh", unit_workflow
        )
        self.assertIn("-DCMAKE_EXE_LINKER_FLAGS=-static", unit_workflow)
        self.assertIn("-DBUILD_TESTING=ON", unit_workflow)
        self.assertIn("ctest --test-dir", unit_workflow)
        self.assertIn("strip \"$package_dir/$BINARY\"", unit_workflow)
        self.assertIn("sh release/scripts/assert-board-musl.sh", unit_workflow)
        self.assertIn("kind: static", unit_workflow)
        self.assertNotIn("kind: musl-libcamera", unit_workflow)
        self.assertIn('archive_listing="$(tar -tzf "$asset_path")"', unit_workflow)
        self.assertIn('release_asset_paths+=("$asset_path")', unit_workflow)
        self.assertNotIn("build-go-rig-binary:", unit_workflow)
        self.assertNotIn("build-lambda:", unit_workflow)
        self.assertNotIn("txing-sparkplug-manager-linux-aarch64.tar.gz", unit_workflow)
        self.assertNotIn("txing-witness-lambda-linux-aarch64.zip", unit_workflow)
        self.assertNotIn("docker run --rm -i", unit_workflow)
        self.assertNotIn("just common::board::kvs-submodules", unit_workflow)
        self.assertNotIn("just unit::daemon::kvs-build-native", unit_workflow)
        self.assertNotIn("just unit::board::", unit_workflow)
        self.assertNotIn("image: debian:trixie", unit_workflow)
        self.assertNotIn("apt-get", unit_workflow)
        self.assertNotIn("archive.raspberrypi.com", unit_workflow)
        self.assertNotIn("raspberrypi.gpg.key", unit_workflow)
        self.assertNotIn("Signed-By:", unit_workflow)
        self.assertNotIn("libcamera.so.0.6", unit_workflow)
        self.assertNotIn("libcamera-base.so.0.6", unit_workflow)
        self.assertNotIn("curl https://mise.run | sh", unit_workflow)
        self.assertNotIn("mise/shims", unit_workflow)

        self.assertIn("Build static board artifacts", tbot_workflow)
        self.assertIn("docker run --rm -i", tbot_workflow)
        self.assertIn("TBOT_DAEMON_ASSET: txing-tbot-daemon-linux-aarch64.tar.gz", tbot_workflow)
        self.assertIn("MAVLINK_BINARY: txing-tbot-mavlink", tbot_workflow)
        self.assertIn("MAVLINK_ASSET: txing-tbot-mavlink-linux-aarch64.tar.gz", tbot_workflow)
        self.assertIn("DeviceType=tbot", tbot_workflow)
        self.assertIn("proto_root=devices/common/board/proto", tbot_workflow)
        self.assertNotIn("devices/cyberbrick/proto", tbot_workflow)
        self.assertIn("txing/board/mavlink_bridge/v1/mavlink_bridge.proto", tbot_workflow)
        self.assertIn("go test ./...", tbot_workflow)
        self.assertIn("protobuf-dev", tbot_workflow)
        self.assertIn("./cmd/txing-board-mavlink", tbot_workflow)
        self.assertIn("sh release/scripts/assert-board-musl.sh", tbot_workflow)
        self.assertIn("release/scripts/smoke-board-cross-distro.sh", tbot_workflow)
        self.assertNotIn("txing-tbot-hardware-worker", tbot_workflow)
        self.assertNotIn("TXING_BOARD_HARDWARE_WORKER", tbot_workflow)
        self.assertNotIn("ctest --test-dir", tbot_workflow)
        self.assertNotIn("component: kvs-master", tbot_workflow)
        self.assertNotIn("txing-board-kvs-master", tbot_workflow)
        self.assertNotIn("apt-get", tbot_workflow)

        self.assertIn("build:", cyberbrick_workflow)
        self.assertIn("matrix:", cyberbrick_workflow)
        self.assertIn("component: daemon", cyberbrick_workflow)
        self.assertIn("component: mavlink", cyberbrick_workflow)
        self.assertIn(
            "CYBERBRICK_DAEMON_ASSET: txing-cyberbrick-daemon-linux-aarch64.tar.gz",
            cyberbrick_workflow,
        )
        self.assertNotIn("component: kvs-master", cyberbrick_workflow)
        self.assertNotIn("KVS_MASTER_ASSET", cyberbrick_workflow)
        self.assertNotIn("txing-board-kvs-master", cyberbrick_workflow)
        self.assertIn(
            "MAVLINK_ASSET: txing-cyberbrick-mavlink-linux-aarch64.tar.gz",
            cyberbrick_workflow,
        )
        self.assertIn(
            "ARDUPILOT_DEFAULTS: txing-cyberbrick-ardupilot.defaults.parm",
            cyberbrick_workflow,
        )
        self.assertIn('test "$(uname -m)" = "aarch64"', cyberbrick_workflow)
        self.assertIn("libusrsctp-dev", cyberbrick_workflow)
        self.assertIn("libcamera-dev", cyberbrick_workflow)
        self.assertIn("grpc-plugins", cyberbrick_workflow)
        self.assertIn("GOOS=linux GOARCH=arm64 CGO_ENABLED=0", cyberbrick_workflow)
        self.assertNotIn("-linkmode=external", cyberbrick_workflow)
        self.assertIn(
            "github.com/mparkachov/txing/devices/common/board/daemon"
            "/internal/daemon.DaemonVersion=$VERSION",
            cyberbrick_workflow,
        )
        self.assertNotIn("TXING_BOARD_KVS_MASTER_VERSION", cyberbrick_workflow)
        self.assertNotIn("-DBUILD_TESTING=ON", cyberbrick_workflow)
        self.assertNotIn("ctest --test-dir", cyberbrick_workflow)
        self.assertIn("strip \"$package_dir/$BINARY\"", cyberbrick_workflow)
        self.assertIn("sh release/scripts/assert-board-musl.sh", cyberbrick_workflow)
        self.assertIn("kind: static", cyberbrick_workflow)
        self.assertNotIn("kind: musl-libcamera", cyberbrick_workflow)
        self.assertIn('archive_listing="$(tar -tzf "$asset_path")"', cyberbrick_workflow)
        self.assertIn(
            'release_asset_paths+=("$asset_path")', cyberbrick_workflow
        )
        self.assertIn('"$CYBERBRICK_DAEMON_ASSET"', cyberbrick_workflow)
        self.assertIn('"$MAVLINK_ASSET"', cyberbrick_workflow)
        self.assertIn('"$ARDUPILOT_DEFAULTS"', cyberbrick_workflow)
        self.assertIn('cmp "$smoke_dir/$ARDUPILOT_DEFAULTS"', cyberbrick_workflow)
        self.assertNotIn("txing-cyberbrick-hardware-worker", cyberbrick_workflow)
        self.assertNotIn("HARDWARE_WORKER_ASSET", cyberbrick_workflow)
        self.assertNotIn("build-board-static-toolchain.sh", cyberbrick_workflow)
        self.assertNotIn("image: debian:trixie", cyberbrick_workflow)
        self.assertNotIn("apt-get", cyberbrick_workflow)
        self.assertNotIn("archive.raspberrypi.com", cyberbrick_workflow)

        self.assertIn("ELF 64-bit LSB.*ARM aarch64", board_musl_assertion)
        self.assertIn("/lib/ld-musl-aarch64.so.1", board_musl_assertion)
        self.assertIn("libc.musl-aarch64.so.1", board_musl_assertion)
        self.assertIn('ldd "$binary" 2>&1', board_musl_assertion)
        self.assertIn("for library in libcamera libcamera-base", board_musl_assertion)
        self.assertIn('readelf -d "/usr/lib/$library.so"', board_musl_assertion)
        self.assertIn("statically linked|static-pie linked", board_musl_assertion)
        self.assertIn("grep -Fq 'INTERP'", board_musl_assertion)
        self.assertIn("static|musl-libcamera", board_musl_assertion)

        self.assertIn('debian_image="debian:trixie"', board_smoke_script)
        self.assertIn('alpine_image="${TXING_BOARD_SMOKE_ALPINE_IMAGE:?', board_smoke_script)
        self.assertIn('platform="linux/arm64"', board_smoke_script)
        self.assertIn(
            'container_cli="${TXING_CONTAINER_CLI:-docker}"', board_smoke_script
        )
        self.assertIn('TXING_BOARD_SMOKE_ALPINE_IMAGE', board_smoke_script)
        self.assertIn("libcamera-dev", board_smoke_script)
        self.assertIn("static|musl-libcamera", board_smoke_script)
        self.assertIn("docker.io/library/alpine:latest", alpine_resolver)
        self.assertIn("docker pull --platform linux/arm64", alpine_resolver)
        self.assertIn(".RepoDigests", alpine_resolver)
        for workflow in (unit_workflow, tbot_workflow, cyberbrick_workflow, kvs_workflow):
            self.assertIn("uses: ./.github/actions/resolve-board-alpine", workflow)
            self.assertIn("alpine_image: ${{ steps.alpine.outputs.image }}", workflow)
            self.assertIn("BOARD_ALPINE_IMAGE: ${{ needs.metadata.outputs.alpine_image }}", workflow)
            self.assertIn("TXING_BOARD_SMOKE_ALPINE_IMAGE: ${{ needs.metadata.outputs.alpine_image }}", workflow)
            self.assertIn('"- Alpine version: $BOARD_ALPINE_VERSION"', workflow)
            self.assertNotRegex(workflow, r"docker\.io/library/alpine:\d+")
        self.assertIn("apk list --installed libcamera", kvs_workflow)
        self.assertIn('"- libcamera package: $BOARD_LIBCAMERA_PACKAGE"', kvs_workflow)
        for workflow in (unit_workflow, cyberbrick_workflow, kvs_workflow):
            self.assertIn("name: Cross-distro smoke", workflow)
            self.assertIn("TXING_CONTAINER_CLI: docker", workflow)
            self.assertIn(
                "release/scripts/smoke-board-cross-distro.sh", workflow
            )
            self.assertIn("- smoke", workflow)
        self.assertIn("needs: [metadata, build, ardupilot, smoke]", tbot_workflow)
        # One shared board justfile serves both device types; only the
        # device-neutral KVS recipes omit the device argument.
        self.assertIn("alpine-smoke device:", board_justfile)
        self.assertIn("kvs-test-native:", board_justfile)
        self.assertIn("release/scripts/smoke-board-cross-distro.sh", board_justfile)

        for workflow in existing_go_workflows.values():
            self.assertIn("for version in 1.26 1.25 1.24", workflow)
            self.assertIn('candidate="golang-${version}-go"', workflow)
            self.assertIn('echo "$go_root/bin" >>"$GITHUB_PATH"', workflow)
            self.assertIn("Restore Go cache", workflow)
            self.assertIn("~/go/pkg/mod", workflow)
            self.assertIn("~/.cache/go-build", workflow)
            self.assertIn('release_asset_paths+=("$asset_path")', workflow)
            self.assertNotIn("txing-greengrass-lite-linux-aarch64.tar.gz", workflow)
            self.assertNotIn("Build Greengrass Lite", workflow)
            self.assertNotIn("Package Greengrass Lite release asset", workflow)
            self.assertNotIn("Publish Greengrass Lite release", workflow)
            self.assertNotIn("greengrass_lite_version", workflow)
            self.assertNotIn("greengrass-lite-v", workflow)
            self.assertNotIn("modules/aws-greengrass/aws-greengrass-lite/version", workflow)
            self.assertNotIn("txing-greengrass-lite-payload/root", workflow)
            self.assertNotIn('run_nucleus "$payload_dir', workflow)

        # Board versions are injected at build time from their component files,
        # so the release CLI manages no source literal that can drift.
        self.assertNotIn('Path("devices/', release_cli)
        self.assertNotIn("KVS_MASTER_VERSION", release_cli)
        self.assertNotIn("HARDWARE_WORKER_VERSION", release_cli)
        self.assertNotIn("packageVersion", release_cli)
        self.assertIn(
            'components := "agent rig lambda unit tbot cyberbrick kvs-master office"', release_justfile
        )
        self.assertIn('tbot) workflow="release-tbot.yml"', release_justfile)
        self.assertIn('cyberbrick) workflow="release-cyberbrick.yml"', release_justfile)
        self.assertIn('kvs-master) workflow="release-kvs-master.yml"', release_justfile)
        self.assertIn("unit|tbot|cyberbrick|kvs-master|office)", release_justfile)
        self.assertNotIn("kTxingBoardKvsMasterVersion", release_cli)
        self.assertNotIn("shared/aws/python/pyproject.toml", release_cli)
        self.assertNotIn("shared/aws/python/uv.lock", release_cli)
        removed_version_env = "TXING_" + "VERSION"
        self.assertNotIn("_project-" + "version-env", root_justfile)
        self.assertNotIn(removed_version_env + "_BASE", root_justfile)
        self.assertNotIn("export_line " + removed_version_env, root_justfile)
        self.assertIn("_project-git-env", root_justfile)
        self.assertIn("mod power-si 'devices/power-si/justfile'", root_justfile)
        self.assertIn("mod power-nrf 'devices/power-nrf/justfile'", root_justfile)
        self.assertIn("release/versions/rig", rig_justfile)
        self.assertNotIn("/" + "VERSION", rig_justfile)
        # The shared board justfile resolves the release stream from the device
        # it is invoked with rather than naming one device type.
        self.assertIn("release/versions/{{device}}", board_justfile)
        self.assertIn("release/versions/$device", board_justfile)
        self.assertNotIn("release/versions/unit", board_justfile)
        self.assertNotIn("release/versions/cyberbrick", board_justfile)
        self.assertNotIn("/" + "VERSION", unit_daemon_justfile)
        self.assertIn(
            'alpine_justfile := board_dir + "/alpine.just"',
            cyberbrick_daemon_justfile,
        )
        self.assertIn(
            "GOOS=linux GOARCH=arm64 CGO_ENABLED=0", cyberbrick_daemon_justfile
        )
        self.assertNotIn("-linkmode=external", cyberbrick_daemon_justfile)
        self.assertIn(
            "release/scripts/build-board-static-toolchain.sh",
            cyberbrick_daemon_justfile,
        )
        self.assertIn("-DCMAKE_EXE_LINKER_FLAGS=-static", cyberbrick_daemon_justfile)
        self.assertIn("release/versions/rig", artifacts_docs)
        self.assertIn("release/versions/lambda", artifacts_docs)
        self.assertIn("release/versions/unit", artifacts_docs)
        self.assertIn("release/versions/cyberbrick", artifacts_docs)
        self.assertIn("release/versions/kvs-master", artifacts_docs)
        self.assertIn("release/versions/office", artifacts_docs)
        self.assertIn("office version metadata only", artifacts_docs)
        self.assertIn("Cloudflare Pages", artifacts_docs)
        self.assertIn("component-scoped under `release/versions/`", development_docs)
        self.assertIn("Office tracks its version for Cloudflare Pages", development_docs)

    def test_unit_daemon_manual_alpine_build_replaces_release_channel(self) -> None:
        removed_workflow = "unit-daemon-feature-" + "prerelease.yml"
        removed_dockerfile = "Dockerfile." + "prerelease-" + "builder"
        removed_cli_flag = "--" + "prerelease"
        removed_publish_recipe = "prerelease-" + "publish"
        removed_version_suffix = "-feature" + "."
        workflow_path = REPO_ROOT / ".github" / "workflows" / removed_workflow
        board_dir = REPO_ROOT / "devices" / "common" / "board"
        daemon_dir = board_dir / "daemon"
        justfile = (board_dir / "justfile").read_text(encoding="utf-8")
        alpine_justfile = (board_dir / "alpine.just").read_text(encoding="utf-8")

        self.assertFalse(workflow_path.exists())
        self.assertFalse((daemon_dir / "Dockerfile.docker-builder").exists())
        self.assertFalse((daemon_dir / removed_dockerfile).exists())
        self.assertIn("go test ./...", justfile)
        self.assertIn("go run -ldflags=", justfile)
        self.assertIn("./cmd/txing-board-daemon", justfile)
        self.assertNotIn("docker-builder-image", justfile)
        self.assertNotIn("docker-builder-shell", justfile)
        self.assertIn("alpine-build device:", justfile)
        self.assertIn(
            '"{{board_dir}}/target/alpine-build-$device"', justfile
        )
        self.assertIn("container run --progress none --memory 6g --rm -i", justfile)
        self.assertIn('container image pull --platform linux/arm64', alpine_justfile)
        self.assertIn('"$repo:latest"', alpine_justfile)
        self.assertIn("Expected a stable Alpine release", alpine_justfile)
        self.assertNotIn("debian:trixie", justfile)
        self.assertIn("GOOS=linux GOARCH=arm64 CGO_ENABLED=0 go test ./...", justfile)
        self.assertIn("DaemonVersion=$version", justfile)
        self.assertNotIn("TXING_DAEMON_BUILD_VERSION", justfile)
        self.assertNotIn("just common::board::kvs-submodules", justfile)
        self.assertNotIn("just unit::daemon::kvs-build-native", justfile)
        self.assertNotIn("just unit::board::", justfile)
        self.assertNotIn("archive.raspberrypi.com", justfile)
        self.assertNotIn("libcamera.so.0.6", justfile)
        self.assertNotIn("libcamera-base.so.0.6", justfile)
        self.assertIn("release/scripts/assert-board-musl.sh", justfile)
        self.assertIn("jq -er '.buildImage'", justfile)
        self.assertIn("-DCMAKE_EXE_LINKER_FLAGS=-static", justfile)
        self.assertIn("statically linked|static-pie linked", justfile)
        self.assertIn("outputs: {", justfile)
        # Device binaries keep device names; the KVS artifact is board-wide.
        self.assertIn("txing-$device-daemon", justfile)
        self.assertIn("txing-board-kvs-master", justfile)
        self.assertNotIn("txing-$device-kvs-master", justfile)
        self.assertIn("txing-$device-hardware-worker", justfile)
        self.assertNotIn("txing-unit-daemon", justfile)
        self.assertNotIn("txing-cyberbrick-daemon", justfile)
        self.assertNotIn("gh release create", justfile)
        self.assertNotIn(removed_cli_flag, justfile)
        self.assertNotIn(removed_publish_recipe, justfile)
        self.assertNotIn(removed_version_suffix, justfile)

    def test_unit_daemon_root_owned_installer_removed(self) -> None:
        removed_installer = "install-" + "systemd.sh"
        removed_mise_env = "MISE_" + "PRERELEASES"
        daemon_dir = REPO_ROOT / "devices" / "common" / "board" / "daemon"
        # The board documentation split into the current Alpine runbook and the
        # frozen Debian material during the runbook consolidation. These
        # assertions guard that content survived the split; which file each
        # piece landed in is covered by the consolidation tests below.
        board_docs = "\n".join(
            (REPO_ROOT / "docs" / "components" / name).read_text(encoding="utf-8")
            for name in ("board.md", "board-debian-frozen.md")
        )
        installation_docs = (REPO_ROOT / "docs" / "installation.md").read_text(
            encoding="utf-8"
        )
        office_docs = (REPO_ROOT / "docs" / "components" / "office.md").read_text(
            encoding="utf-8"
        )

        self.assertFalse((daemon_dir / removed_installer).exists())
        self.assertIn("root-owned Go `txing-unit-daemon`", board_docs)
        self.assertIn("Go `txing-unit-daemon`", installation_docs)
        self.assertIn("Go unit daemon publishes retained", office_docs)
        self.assertIn('txing-unit-daemon = "github:mparkachov/txing"', board_docs)
        self.assertIn('txing-unit-kvs-master = "github:mparkachov/txing"', board_docs)
        self.assertIn('txing-unit-hardware-worker = "github:mparkachov/txing"', board_docs)
        self.assertIn('asset_pattern = "txing-unit-daemon-linux-aarch64.tar.gz"', board_docs)
        self.assertIn('asset_pattern = "txing-unit-kvs-master-linux-aarch64.tar.gz"', board_docs)
        self.assertIn('asset_pattern = "txing-unit-hardware-worker-linux-aarch64.tar.gz"', board_docs)
        self.assertIn('version_prefix = "unit-v"', board_docs)
        self.assertIn("model is forward-only", board_docs)
        self.assertIn("MISE_TRUSTED_CONFIG_PATHS=/root/.config/mise", board_docs)
        self.assertIn("cat >/etc/systemd/system/txing-unit.target", board_docs)
        self.assertIn("Wants=txing-unit-daemon.service txing-unit-kvs-master.service txing-unit-hardware-worker.service", board_docs)
        self.assertIn("WantedBy=txing-unit.target", board_docs)
        self.assertIn("PartOf=txing-unit.target", board_docs)
        self.assertIn("systemctl enable txing-unit.target", board_docs)
        self.assertIn("txing-unit-kvs-master.service", board_docs)
        self.assertIn("txing-unit-hardware-worker.service", board_docs)
        self.assertIn(
            "Environment=TXING_BOARD_VIDEO_BRIDGE_SOCKET_PATH=/run/"
            "txing-unit-daemon/board-video-bridge.sock",
            board_docs,
        )
        self.assertIn(
            "ExecStart=/root/.local/share/mise/installs/"
            "txing-unit-daemon/latest/txing-unit-daemon",
            board_docs,
        )
        self.assertIn(
            "/root/.local/bin/mise upgrade txing-unit-daemon txing-unit-hardware-worker",
            board_docs,
        )
        self.assertNotIn(
            "mise upgrade txing-unit-daemon txing-unit-kvs-master",
            board_docs,
        )
        self.assertIn(
            "systemctl disable --now txing-board.target txing-board-kvs-master.service || true",
            board_docs,
        )
        self.assertIn("rm -f /etc/systemd/system/txing-board.target", board_docs)
        self.assertIn(
            "rm -f /etc/systemd/system/txing-board-kvs-master.service",
            board_docs,
        )
        self.assertIn("sudo su -", board_docs)
        self.assertNotIn(removed_installer, board_docs)
        self.assertNotIn(removed_mise_env, board_docs)
        self.assertNotIn("MISE_SHARED_INSTALL_DIRS", board_docs)
        self.assertNotIn("txing-unit-daemon-service", board_docs)
        self.assertNotIn("txing-unit-kvs-master-service", board_docs)
        self.assertNotIn("txing-unit-hardware-worker-service", board_docs)
        self.assertNotIn("mise exec -- txing-unit-daemon", board_docs)
        self.assertNotIn("mise exec -- txing-unit-kvs-master", board_docs)
        self.assertNotIn("mise exec -- txing-unit-hardware-worker", board_docs)

    def test_board_docs_use_daemon_kvs_master_release_path(self) -> None:
        removed_installer = "install-" + "systemd.sh"
        removed_mise_env = "MISE_" + "PRERELEASES"
        installation_docs = (REPO_ROOT / "docs" / "installation.md").read_text(
            encoding="utf-8"
        )
        artifacts_docs = (REPO_ROOT / "docs" / "artifacts.md").read_text(
            encoding="utf-8"
        )
        # The board documentation split into the current Alpine runbook and the
        # frozen Debian material during the runbook consolidation. These
        # assertions guard that content survived the split; which file each
        # piece landed in is covered by the consolidation tests below.
        board_docs = "\n".join(
            (REPO_ROOT / "docs" / "components" / name).read_text(encoding="utf-8")
            for name in ("board.md", "board-debian-frozen.md")
        )
        self.assertIn("root-owned mise release tools", installation_docs)
        self.assertIn("sudo su -", board_docs)
        self.assertIn(
            "/root/.local/share/mise/installs/txing-board-kvs-master/latest/"
            "txing-board-kvs-master",
            board_docs,
        )
        self.assertIn("just unit::board::role-policy <thing-id>", board_docs)
        self.assertIn("dynamic `mcp`", board_docs)
        self.assertIn("txing-board-kvs-master-linux-aarch64.tar.gz", artifacts_docs)
        self.assertIn("txing-unit-hardware-worker-linux-aarch64.tar.gz", artifacts_docs)
        self.assertIn("The Go daemon consumes the daemon/cloud/video", artifacts_docs)
        self.assertIn("/etc/init.d/txing-unit-daemon", artifacts_docs)
        self.assertIn("/etc/init.d/txing-unit-hardware-worker", artifacts_docs)
        self.assertIn("OpenRC starts the three root-owned binaries", artifacts_docs)
        self.assertNotIn("txing-unit.target", installation_docs)
        self.assertIn("common KVS script", installation_docs)
        self.assertIn("txing-unit.target", board_docs)
        self.assertNotIn("TXING_KVS_MASTER_COMMAND", board_docs)
        self.assertIn("daemon.env", installation_docs)
        self.assertIn("daemon.env", artifacts_docs)
        self.assertIn("static musl binaries that run unchanged", board_docs)
        self.assertIn("last Debian-built KVS master", board_docs)
        self.assertIn("reimaged to Alpine", board_docs)
        self.assertIn("not a dynamic executable", board_docs)
        self.assertIn("Check KVS compatibility", board_docs)
        self.assertIn("installed libcamera", artifacts_docs)
        self.assertNotIn("libcamera.so.0.6", artifacts_docs)
        self.assertIn("assert-board-musl.sh", artifacts_docs)
        self.assertIn("legacy per-device KVS master", artifacts_docs)
        self.assertIn("mount /tmp ; mount /var/tmp", board_docs)
        self.assertIn(
            "/root/.local/share/mise/installs/txing-unit-daemon/latest/"
            "txing-unit-daemon",
            artifacts_docs,
        )
        self.assertIn("do not invoke mise", artifacts_docs)
        self.assertIn("generated shims", artifacts_docs)
        self.assertIn("Service starts are offline", board_docs)
        self.assertIn("Release does not upgrade a board", artifacts_docs)
        self.assertIn("/etc/init.d/txing-unit-kvs-master", artifacts_docs)
        self.assertIn("`rc-update add <service> default`", artifacts_docs)
        self.assertIn("Release artifacts are split by component", artifacts_docs)
        self.assertIn('version_prefix = "unit-v"', artifacts_docs)
        self.assertNotIn("MISE_OFFLINE=1", artifacts_docs)
        self.assertNotIn("txing-unit-daemon-service", artifacts_docs)
        self.assertNotIn("txing-unit-kvs-master-service", artifacts_docs)
        self.assertNotIn("txing-unit-hardware-worker-service", artifacts_docs)
        self.assertNotIn(removed_installer, installation_docs)
        self.assertNotIn(removed_installer, artifacts_docs)
        self.assertNotIn(removed_mise_env, artifacts_docs)
        self.assertNotIn(f"{removed_installer} | sudo bash", installation_docs)
        self.assertNotIn(f"{removed_installer} | sudo bash", artifacts_docs)
        self.assertNotIn("MISE_SHARED_INSTALL_DIRS", artifacts_docs)
        self.assertNotIn("sudo -u txing env HOME=/home/txing", installation_docs)
        self.assertNotIn("sudo -u txing env HOME=/home/txing", artifacts_docs)
        self.assertNotIn("mise-txing-unit-daemon-feature", artifacts_docs)
        self.assertNotIn("just unit::board::build-native", installation_docs)
        self.assertNotIn("sudo systemctl status board", installation_docs)
        self.assertNotIn("git clone <repo-url>", installation_docs)
        self.assertNotIn("$TXING_HOME", installation_docs)

    def test_release_workflow_containers_receive_every_variable_they_use(self) -> None:
        # The build steps run a quoted heredoc inside `docker exec`, which only
        # sees variables forwarded with -e. Under `set -eu` a missing one aborts
        # the job, and nothing outside CI exercises that path.
        import re

        for component in ("unit", "cyberbrick", "kvs-master"):
            workflow = (
                REPO_ROOT / ".github" / "workflows" / f"release-{component}.yml"
            ).read_text(encoding="utf-8")
            blocks = re.findall(
                r"(docker exec.*?<<'EOF'\n)(.*?)\n\s*EOF\n", workflow, re.S
            )
            self.assertTrue(blocks, f"no docker exec heredoc found in {component}")
            for head, body in blocks:
                forwarded = set(re.findall(r"-e (\w+)=", head))
                assigned = set(re.findall(r"^\s*(\w+)=", body, re.M))
                defaulted = set(re.findall(r"\$\{([A-Z][A-Z0-9_]*):-", body))
                used = set(re.findall(r"\$\{?([A-Z][A-Z0-9_]{2,})\b", body))
                missing = used - forwarded - assigned - defaulted - {"PWD", "HOME", "PATH"}
                with self.subTest(component=component):
                    self.assertEqual(set(), missing)

    def test_board_card_files_are_base_os_setup_only(self) -> None:
        # The card is the one place the repository configures a board without an
        # operator at the console, so what it may contain is a constraint.
        # These are the files as they land on the FAT partition; nothing is
        # generated from them.
        card_dir = REPO_ROOT / "devices" / "common" / "board" / "card"
        present = {p.name for p in card_dir.iterdir()}
        self.assertEqual(
            {
                "README.md",
                "wpa_supplicant.conf",
                "authorized_keys",
                "interfaces",
                "opt-out",
                "unattended.sh",
                "usercfg.txt",
            },
            present,
        )

        blob = "\n".join(
            (card_dir / name).read_text(encoding="utf-8")
            for name in present
            if (card_dir / name).stat().st_size
        )
        for forbidden in (
            "daemon.env", "AmazonRootCA", "TXING_THING_ID", "aws_access_key",
            "certificate.pem", "BEGIN OPENSSH PRIVATE KEY",
        ):
            with self.subTest(forbidden=forbidden):
                self.assertNotIn(forbidden, blob)

        # The apkovl is used as published; the repository must not carry a copy
        # to drift from, or instructions to edit inside it.
        self.assertNotIn("apkovl.tar.gz", present)
        readme = (card_dir / "README.md").read_text(encoding="utf-8")
        self.assertIn("alpine-linux-headless-bootstrap", readme)
        self.assertIn("used unmodified", readme)

        # The failure modes that make a board look dead must stay documented.
        runbook = (
            REPO_ROOT / "docs" / "components" / "board.md"
        ).read_text(encoding="utf-8")
        for gotcha in ("LF line endings", "authorized_keys", "country="):
            with self.subTest(gotcha=gotcha):
                self.assertIn(gotcha, runbook)

        # The privilege exception exists and is bounded at both ends.
        rules = (
            REPO_ROOT / "docs" / "agent-guidance" / "editing-boundaries.md"
        ).read_text(encoding="utf-8")
        self.assertIn("Narrow exception, board initial installation only", rules)
        self.assertIn("fixed board runtime-package baseline", rules)

    def test_board_first_boot_provisioning_installs_os_baseline(self) -> None:
        card_dir = REPO_ROOT / "devices" / "common" / "board" / "card"
        script = (card_dir / "unattended.sh").read_text(encoding="utf-8")
        runbook = (
            REPO_ROOT / "docs" / "components" / "board.md"
        ).read_text(encoding="utf-8")

        # The card owns the fixed OS baseline. Device releases and configuration
        # still belong in the runbook, over ssh.
        self.assertIn("apk upgrade", script)
        self.assertIn("setup-alpine -ef", script)
        # setup-alpine's disk stage rejects a partition target; setup-disk
        # called directly accepts one, which is the documented form.
        # Any question the answer file misses must fail on EOF, not block: a
        # hang leaves a half-provisioned board with nothing in the log.
        self.assertIn("</dev/null", script)
        # The script must never end silently.
        self.assertIn("trap", script)
        # Check what the script *does*, not what its comments explain, so the
        # boundary can stay documented in the file that enforces it.
        # Comments and operator log messages name the boundary on purpose; the
        # check is about what the script installs or runs.
        actions = "\n".join(
            line
            for line in script.splitlines()
            if not line.lstrip().startswith("#") and not line.lstrip().startswith("log ")
        )
        # mise and the runtime package baseline are installed by the card so the
        # board comes up ready to install releases on its read-only root.
        self.assertIn("mise.run", script)
        # Installed from inside the new root, so the download stages on the
        # card rather than the RAM-backed diskless tmpfs, and the bind
        # mounts are torn down before the final umount.
        self.assertIn("chroot \"$NEW_ROOT\"", script)
        self.assertIn("chroot_teardown", script)
        self.assertIn('export PATH="$HOME/.local/bin:$PATH"', script)
        for package in (
            "curl",
            "jq",
            "curl-dev",
            "openssl-dev",
            "log4cplus-dev",
            "libsrtp-dev",
            "libusrsctp-dev",
            "libwebsockets-dev",
            "zlib-dev",
            "libcamera-dev",
            "protobuf-dev",
            "grpc-dev",
            "libcamera-raspberrypi",
            "eudev",
            "v4l-utils",
            "iproute2",
        ):
            with self.subTest(package=package):
                self.assertIn(package, actions)
        for beyond_scope in (
            "kvs-master",
            "hardware-worker",
            "daemon.env",
            ".tar.gz",
            "txing-unit",
            "txing-cyberbrick",
        ):
            with self.subTest(beyond_scope=beyond_scope):
                self.assertNotIn(beyond_scope, actions)

        # The overlay is not applied again after the board boots from mmcblk0p2,
        # so the config is written onto the new root and verified before reboot.
        # Without this a converted board comes back needing physical recovery.
        self.assertIn("wpa_supplicant.conf", script)
        self.assertIn("authorized_keys", script)
        self.assertIn("runlevels/default", script)
        verify = script.split("verifying the new root")[1].split("checking the boot")[0]
        for required in ("wpa_supplicant.conf", "authorized_keys", "networking", "sshd"):
            with self.subTest(required=required):
                self.assertIn(required, verify)
        # Runlevel entries are symlinks into /etc/init.d. -e follows the link and
        # resolves it against the running system, so it reads a correct link as
        # missing; the check must be -L plus the init script on the new root.
        self.assertIn("-L", verify)
        self.assertIn("/etc/init.d/", verify)
        # A fresh sys install has neither package, so the links would dangle and
        # the board would reboot with the right config and nothing running it.
        self.assertIn('apk --root "$NEW_ROOT"', script)
        self.assertIn("wpa_supplicant openssh", script)
        self.assertIn("installing Alpine runtime package baseline", script)

        manual_baseline = runbook.split("### 2. Confirm OS Baseline", 1)[1].split(
            "### 2a. Enable Udev", 1
        )[0]
        self.assertNotIn("apk add", manual_baseline)
        self.assertIn("apk info -e", manual_baseline)

        # Re-running must not destroy a board that already converted.
        self.assertIn("refusing to reinstall", script)

        # setup-disk partitions the whole disk itself, which is what the
        # interactive install does. Pre-partitioning and handing it a partition
        # is rejected as "not a block device suitable for partitioning".
        self.assertIn("DISKOPTS=\"-m sys ${DISK}\"", script)
        self.assertNotIn("sfdisk", script)
        self.assertNotIn("partx", script)
        # setup-alpine writes APKREPOSOPTS into /etc/apk/repositories verbatim,
        # so "none" lands as a literal keyword and every package install fails.
        self.assertNotIn('APKREPOSOPTS="none"', script)
        self.assertIn("repositories.txing", script)
        # setup-disk erases the whole disk, so the card files must be stashed in
        # the tmpfs root before the install and re-imported from there; reading
        # them back off the boot partition afterwards finds nothing.
        self.assertIn("ERASE_DISKS", script)
        # Nothing repopulates /dev after setup-disk repartitions, so the
        # partition nodes can be missing and the probe silently finds no root.
        self.assertIn("mdev -s", script)
        self.assertIn("mknod", script)
        self.assertIn("stashing card files before the disk is erased", script)
        self.assertIn('install -m 600 "$STASH/wpa_supplicant.conf"', script)

        # A diskless boot has no network repositories to enable, only the apks
        # directory on the boot media, so they are written rather than
        # uncommented, and the branch tracks the running release.
        self.assertIn("/etc/alpine-release", script)
        self.assertIn("dl-cdn.alpinelinux.org", script)
        self.assertNotIn("setup-apkrepos", script)
        # Depending on the network without waiting for it turns a Wi-Fi problem
        # into a confusing apk failure.
        self.assertIn("waiting for network", script)
        # A diskless boot has no CA bundle, so the mirror is unreachable over
        # TLS until ca-certificates is installed from it. Bootstrap over http,
        # then move to https once the bundle exists, so neither the running
        # board nor the sys install is left on plain http.
        self.assertIn("ca-certificates", script)
        # A Pi has no RTC and boots months behind. TLS validation checks
        # certificate dates, so a skewed clock presents as an untrusted
        # certificate regardless of the CA bundle; step it before any TLS.
        self.assertIn("ntpd -q", script)
        # The transient diskless root stays on http, which apk verifies by
        # signature anyway; the sys install that outlives it gets https, and the
        # script refuses to reboot into a root that did not.
        self.assertIn("sys install repositories are not on https", script)

        # The board now boots read-only per the runbook, and stays recoverable
        # through the root-rw alias rather than by leaving the root writable.
        self.assertIn("ro,noatime", script)
        self.assertIn("alias root-rw", script)
        self.assertIn("alias root-ro", script)
        # A read-only root cannot refresh a regular resolv.conf, and cannot
        # write logs without the tmpfs mounts.
        self.assertIn("/run/resolv.conf", script)
        # sshd generates host keys on first start; on a read-only root that
        # write fails and the board pings but refuses connections on port 22.
        self.assertIn("ssh_host_ed25519_key", script)
        self.assertIn("ssh-keygen", script)
        self.assertIn("tmpfs  /var/log", script)
        self.assertIn('NTPOPTS="-c busybox"', script)
        self.assertIn('TIMEZONE="Europe/Berlin"', script)
        # The sys install is a fresh base and does not inherit the
        # timezone setup-alpine applied to the diskless system.
        self.assertIn("etc/localtime", script)
        # swclock restores a stale timestamp it can never update on a
        # read-only root, and a plausible wrong date defeats the clock gate.
        self.assertIn("runlevels/boot/swclock", script)

        # Script and runbook describe the same install rather than drifting.
        self.assertIn("unattended.sh", runbook)
        self.assertIn("refuses to reboot", runbook)
        self.assertIn("The installed root boots read-only", runbook)
        # The image ships with an empty root password, so key-only ssh is a
        # security control and must be verified rather than assumed.
        self.assertIn("sshd -T", runbook)

    def test_board_components_build_from_one_shared_implementation(self) -> None:
        board_dir = REPO_ROOT / "devices" / "common" / "board"
        # There is exactly one copy of each board component.
        for component in ("daemon", "kvs_master", "hardware_worker"):
            self.assertTrue((board_dir / component).is_dir())
        for device_type in ("unit", "tbot", "cyberbrick"):
            device_dir = REPO_ROOT / "devices" / device_type
            self.assertFalse((device_dir / "board").exists())
            self.assertFalse((device_dir / "daemon").exists())
            # Genuinely per-device material stays with the device.
            self.assertTrue((device_dir / "manifest.toml").is_file())
            self.assertTrue((device_dir / "aws").is_dir())
        # Unit and TBot have no per-device local protocol packages. MAVLink's
        # neutral flight-control boundary is a single shared board contract.
        self.assertFalse((REPO_ROOT / "devices" / "unit" / "proto").exists())
        self.assertFalse((REPO_ROOT / "devices" / "tbot" / "proto").exists())
        board_mavlink = (
            board_dir
            / "proto"
            / "txing"
            / "board"
            / "mavlink"
            / "v1"
            / "mavlink.proto"
        ).read_text(encoding="utf-8")
        self.assertIn("package txing.board.mavlink.v1;", board_mavlink)
        self.assertIn("service BoardMavlink {", board_mavlink)
        self.assertTrue((board_dir / "mavlink" / "PROVENANCE.md").is_file())
        self.assertTrue((board_dir / "protocol" / "mavlink-webrtc.schema.json").is_file())

        # Hardware remains device-named. KVS is a device-neutral build whose
        # service supplies identity and sockets at runtime.
        hardware_cmake = (
            board_dir / "hardware_worker" / "CMakeLists.txt"
        ).read_text(encoding="utf-8")
        self.assertIn("TXING_BOARD_DEVICE_TYPE", hardware_cmake)
        kvs_cmake = (board_dir / "kvs_master" / "CMakeLists.txt").read_text(
            encoding="utf-8"
        )
        self.assertNotIn("TXING_BOARD_DEVICE_TYPE", kvs_cmake)
        self.assertIn('set(_txing_kvs_bin "txing-board-kvs-master")', kvs_cmake)
        for text in (hardware_cmake, kvs_cmake):
            self.assertNotIn("txing-unit-", text)
            self.assertNotIn("txing-cyberbrick-", text)

        kvs_config = (board_dir / "kvs_master" / "src" / "config.cpp").read_text(
            encoding="utf-8"
        )
        kvs_service = (
            board_dir / "kvs_master" / "openrc" / "txing-kvs-master"
        ).read_text(encoding="utf-8")
        self.assertIn("TXING_KVS_WORKER_NAME", kvs_config)
        self.assertIn("TXING_MAVLINK_BRIDGE_SOCKET_PATH", kvs_config)
        self.assertNotIn("DefaultMavlinkBridgeSocketPath", kvs_config)
        self.assertIn('export TXING_KVS_WORKER_NAME="$service_name"', kvs_service)
        self.assertIn('. "$daemon_env"', kvs_service)

        device_go = (
            board_dir / "daemon" / "internal" / "daemon" / "device.go"
        ).read_text(encoding="utf-8")
        self.assertIn("var DeviceType", device_go)
        for derived in (
            "AdapterID",
            "DefaultConfigSubdir",
            "DefaultKVSMasterCommand",
            "DefaultHardwareSocketPath",
        ):
            self.assertIn(derived, derived_source := device_go)
        self.assertNotIn('"unit"', derived_source)
        self.assertNotIn('"cyberbrick"', derived_source)

        # Both local contracts live in one device-independent package.
        proto_root = board_dir / "proto" / "txing" / "board"
        hardware = (proto_root / "hardware" / "v1" / "hardware.proto").read_text(
            encoding="utf-8"
        )
        board_video = (
            proto_root / "board_video" / "v1" / "board_video.proto"
        ).read_text(encoding="utf-8")
        self.assertIn("package txing.board.hardware.v1;", hardware)
        self.assertIn("service BoardHardware {", hardware)
        self.assertIn("package txing.board.board_video.v1;", board_video)
        self.assertIn("service BoardVideoBridge {", board_video)
        for text in (hardware, board_video):
            self.assertNotIn("txing.unit", text)
            self.assertNotIn("txing.cyberbrick", text)

        # The mac daemon is the other speaker of the bridge contract and follows
        # the same rule as the board: bindings generated from the shared proto
        # with pinned plugins, never checked in, so the two ends cannot drift.
        mac_justfile = (REPO_ROOT / "devices" / "mac" / "justfile").read_text(
            encoding="utf-8"
        )
        board_justfile_text = (board_dir / "justfile").read_text(encoding="utf-8")
        self.assertIn("proto-gen:", mac_justfile)
        self.assertIn("devices/common/board/proto", mac_justfile)
        self.assertIn("txing/board/board_video/v1/board_video.proto", mac_justfile)
        for pin in ('protoc_gen_go_version := "', 'protoc_gen_go_grpc_version := "'):
            mac_pin = mac_justfile.split(pin)[1].split('"')[0]
            board_pin = board_justfile_text.split(pin)[1].split('"')[0]
            self.assertEqual(board_pin, mac_pin)
        mac_ignore = (REPO_ROOT / "devices" / "mac" / ".gitignore").read_text(
            encoding="utf-8"
        )
        self.assertIn("daemon/internal/proto/", mac_ignore)
        tracked = tracked_files_list()
        if tracked is not None:
            self.assertEqual(
                [],
                [f for f in tracked if "devices/mac/daemon/internal/proto/" in f],
            )

    def test_board_kvs_master_selects_the_signaling_trust_anchor_at_runtime(
        self,
    ) -> None:
        # The KVS SDK's TLS layer verifies against a single trust anchor and
        # cannot consume a full OS CA bundle, so a board must be able to point
        # it at a provisioned single-anchor file without a rebuild.
        kvs_session_real = (
            REPO_ROOT
            / "devices"
            / "common"
            / "board"
            / "kvs_master"
            / "src"
            / "kvs_session_real.cpp"
        ).read_text(encoding="utf-8")
        self.assertIn('"TXING_KVS_SYSTEM_CA_CERT_PATH"', kvs_session_real)
        self.assertIn("std::getenv(kSystemCaCertPathEnvVar)", kvs_session_real)

    def test_board_release_versions_are_injected_at_build_time(self) -> None:
        # Device binaries and the shared KVS master have independent release
        # streams, with no source literal left to mirror.
        board_dir = REPO_ROOT / "devices" / "common" / "board"
        kvs_version = (
            board_dir / "kvs_master" / "include" / "kvs_master" / "version.hpp"
        ).read_text(encoding="utf-8")
        worker_version = (
            board_dir
            / "hardware_worker"
            / "include"
            / "hardware_worker"
            / "version.hpp"
        ).read_text(encoding="utf-8")
        daemon_version = (
            board_dir / "daemon" / "internal" / "daemon" / "version.go"
        ).read_text(encoding="utf-8")
        self.assertIn("#ifndef TXING_BOARD_KVS_MASTER_VERSION", kvs_version)
        self.assertIn("#ifndef TXING_BOARD_HARDWARE_WORKER_VERSION", worker_version)
        self.assertIn("var DaemonVersion", daemon_version)
        self.assertNotIn("packageVersion", daemon_version)

        self.assertTrue((REPO_ROOT / "release" / "versions" / "kvs-master").is_file())
        kvs_workflow = (
            REPO_ROOT / ".github" / "workflows" / "release-kvs-master.yml"
        ).read_text(encoding="utf-8")
        self.assertIn('-DTXING_BOARD_KVS_MASTER_VERSION="$VERSION"', kvs_workflow)
        self.assertIn("txing-board-kvs-master", kvs_workflow)
        self.assertNotIn("TXING_BOARD_DEVICE_TYPE", kvs_workflow)

        for device_type in ("unit", "tbot", "cyberbrick"):
            with self.subTest(device_type=device_type):
                self.assertTrue(
                    (REPO_ROOT / "release" / "versions" / device_type).is_file()
                )
                workflow = (
                    REPO_ROOT
                    / ".github"
                    / "workflows"
                    / f"release-{device_type}.yml"
                ).read_text(encoding="utf-8")
                self.assertNotIn("TXING_BOARD_KVS_MASTER_VERSION", workflow)
                self.assertNotIn("component: kvs-master", workflow)
                if device_type == "unit":
                    self.assertIn(
                        '-DTXING_BOARD_HARDWARE_WORKER_VERSION="$VERSION"', workflow
                    )
                elif device_type == "tbot":
                    self.assertIn("MAVLINK_BINARY: txing-tbot-mavlink", workflow)
                    self.assertIn("./cmd/txing-board-mavlink", workflow)
                    self.assertNotIn("txing-tbot-hardware-worker", workflow)
                else:
                    self.assertIn("component: mavlink", workflow)
                    self.assertNotIn("txing-cyberbrick-hardware-worker", workflow)
                self.assertIn(
                    "github.com/mparkachov/txing/devices/common/board/daemon"
                    f"/internal/daemon.DeviceType={device_type}",
                    workflow,
                )

    def test_board_runbook_describes_alpine_openrc_for_both_device_types(self) -> None:
        cyberbrick_board_docs = (
            REPO_ROOT / "docs" / "components" / "board.md"
        ).read_text(encoding="utf-8")
        installation_docs = (REPO_ROOT / "docs" / "installation.md").read_text(
            encoding="utf-8"
        )
        artifacts_docs = (REPO_ROOT / "docs" / "artifacts.md").read_text(
            encoding="utf-8"
        )
        docs_index = (REPO_ROOT / "docs" / "README.md").read_text(encoding="utf-8")
        card_script = (
            REPO_ROOT / "devices" / "common" / "board" / "card" / "unattended.sh"
        ).read_text(encoding="utf-8")
        unit_daemon_service = (
            REPO_ROOT
            / "devices"
            / "common"
            / "board"
            / "daemon"
            / "openrc"
            / "txing-unit-daemon"
        ).read_text(encoding="utf-8")
        unit_kvs_service = (
            REPO_ROOT
            / "devices"
            / "common"
            / "board"
            / "kvs_master"
            / "openrc"
            / "txing-kvs-master"
        ).read_text(encoding="utf-8")
        cyberbrick_ardupilot_service = (
            REPO_ROOT
            / "devices"
            / "cyberbrick"
            / "ardupilot"
            / "openrc"
            / "txing-cyberbrick-ardupilot"
        ).read_text(encoding="utf-8")
        cyberbrick_mavlink_service = (
            REPO_ROOT
            / "devices"
            / "common"
            / "board"
            / "daemon"
            / "openrc"
            / "txing-cyberbrick-mavlink"
        ).read_text(encoding="utf-8")
        cyberbrick_daemon_service = (
            REPO_ROOT
            / "devices"
            / "common"
            / "board"
            / "daemon"
            / "openrc"
            / "txing-cyberbrick-daemon"
        ).read_text(encoding="utf-8")
        kvs_session_real = (
            REPO_ROOT / "devices" / "common" / "board"
            / "kvs_master"
            / "src"
            / "kvs_session_real.cpp"
        ).read_text(encoding="utf-8")
        # The signaling CA path must stay runtime-selectable so boards can point
        # the SDK's TLS layer at a single-anchor file instead of the OS bundle.
        self.assertIn('"TXING_KVS_SYSTEM_CA_CERT_PATH"', kvs_session_real)
        self.assertIn("std::getenv(kSystemCaCertPathEnvVar)", kvs_session_real)
        normalized_cyberbrick_board_docs = " ".join(cyberbrick_board_docs.split())
        normalized_installation_docs = " ".join(installation_docs.split())
        normalized_artifacts_docs = " ".join(artifacts_docs.split())

        self.assertIn("setup-alpine", cyberbrick_board_docs)
        self.assertIn("setup-disk -m sys /dev/mmcblk0p2", cyberbrick_board_docs)
        self.assertIn("busybox ntpd", cyberbrick_board_docs)
        self.assertIn(
            'txing-${TXING_DEVICE}-daemon = "github:mparkachov/txing"',
            cyberbrick_board_docs,
        )
        self.assertIn(
            'txing-board-kvs-master = "github:mparkachov/txing"',
            cyberbrick_board_docs,
        )
        self.assertIn(
            'txing-${TXING_DEVICE}-hardware-worker = "github:mparkachov/txing"',
            cyberbrick_board_docs,
        )
        self.assertIn('version_prefix = "${TXING_DEVICE}-v"', cyberbrick_board_docs)
        self.assertIn(
            'asset_pattern = "txing-${TXING_DEVICE}-daemon-linux-aarch64.tar.gz"',
            cyberbrick_board_docs,
        )
        self.assertIn(
            'asset_pattern = "txing-board-kvs-master-linux-aarch64.tar.gz"',
            cyberbrick_board_docs,
        )
        self.assertIn('version_prefix = "kvs-master-v"', cyberbrick_board_docs)
        self.assertIn(
            'asset_pattern = "txing-${TXING_DEVICE}-hardware-worker-linux-aarch64.tar.gz"',
            cyberbrick_board_docs,
        )
        self.assertIn(
            "MISE_TRUSTED_CONFIG_PATHS=/root/.config/mise", cyberbrick_board_docs
        )
        self.assertIn("/root/.config/txing/cyberbrick-daemon", cyberbrick_board_docs)
        self.assertIn(
            'just ${TXING_DEVICE}::board::role-policy "$THING_ID"',
            cyberbrick_board_docs,
        )
        self.assertIn(
            'install -m 755 "$SERVICE_DIR/txing-kvs-master"',
            cyberbrick_board_docs,
        )
        self.assertNotIn("cat >/etc/init.d", cyberbrick_board_docs)
        self.assertIn("supervisor=supervise-daemon", unit_daemon_service)
        self.assertIn(
            "rc-update add txing-${TXING_DEVICE}-hardware-worker default",
            cyberbrick_board_docs,
        )
        self.assertIn(
            "rc-update add txing-${TXING_DEVICE}-daemon default", cyberbrick_board_docs
        )
        self.assertIn(
            "rc-update add txing-${TXING_DEVICE}-kvs-master default",
            cyberbrick_board_docs,
        )
        self.assertIn(
            "command=/root/.local/share/mise/installs/"
            "txing-unit-daemon/latest/txing-unit-daemon",
            unit_daemon_service,
        )
        self.assertIn(
            "TXING_BOARD_VIDEO_BRIDGE_SOCKET_PATH=/run/"
            "txing-${device}-daemon/board-video-bridge.sock",
            unit_kvs_service,
        )
        self.assertIn(
            "command=/root/.local/share/mise/installs/"
            "txing-board-kvs-master/latest/txing-board-kvs-master",
            unit_kvs_service,
        )
        self.assertIn('export TXING_KVS_WORKER_NAME="$service_name"', unit_kvs_service)
        self.assertIn(
            "TXING_MAVLINK_BRIDGE_SOCKET_PATH=/run/"
            "txing-${device}-daemon/mavlink-bridge.sock",
            unit_kvs_service,
        )
        self.assertIn("tbot | cyberbrick)", unit_kvs_service)
        self.assertIn('service_name="${RC_SVCNAME:-${0##*/}}"', unit_kvs_service)
        self.assertIn('device="${service_name#txing-}"', unit_kvs_service)
        self.assertNotIn("txing-unit-kvs-master/latest", unit_kvs_service)
        self.assertNotIn("txing-cyberbrick-kvs-master/latest", unit_kvs_service)
        self.assertIn(
            "/run/txing-<device>-hardware-worker/<device>-hardware.sock",
            cyberbrick_board_docs,
        )
        # A Pi has no RTC and boots far in the past; TLS fails until the
        # clock is stepped, so the daemon gates on it.
        self.assertIn("clock is not confirmed synchronized", unit_daemon_service)
        self.assertIn("dtoverlay=pwm-2chan", cyberbrick_board_docs)
        # Camera capture needs more than libcamera linkage: the rpi pipeline
        # handler and IPA, a udev daemon for libcamera's enumerator, firmware
        # autodetection, and the codec/ISP modules. Every one of these missing
        # surfaces as the same "configured camera index is not available".
        self.assertIn(
            "libcamera-raspberrypi eudev v4l-utils iproute2",
            card_script,
        )
        self.assertIn(
            'for s in udev udev-trigger udev-settle; do\n'
            '  rc-update add "$s" sysinit\n'
            '  rc-service "$s" start\n'
            "done",
            cyberbrick_board_docs,
        )
        # udev-trigger is what populates the database libcamera reads. Without
        # it udevd runs, /run/udev exists and rc-service reports started, while
        # the camera enumerates zero — so `ls -d /run/udev` must not be offered
        # as the check anywhere in the runbook.
        self.assertIn("rc-service udev-trigger start", cyberbrick_board_docs)
        self.assertIn(
            "udevadm info --export-db | grep -c '^P:'", cyberbrick_board_docs
        )
        self.assertNotIn(
            "\nls -d /run/udev\n", cyberbrick_board_docs
        )
        self.assertIn("camera_auto_detect=1", cyberbrick_board_docs)
        self.assertIn(
            "for m in bcm2835-codec bcm2835-isp; do", cyberbrick_board_docs
        )
        self.assertIn("ipa_rpi_vc4.so", cyberbrick_board_docs)
        self.assertIn("/usr/share/libcamera/ipa/rpi/vc4/", cyberbrick_board_docs)
        self.assertIn("--camera-probe", cyberbrick_board_docs)
        self.assertIn("TXING_KVS_READY", cyberbrick_board_docs)
        self.assertIn(
            "configured camera index is not available", cyberbrick_board_docs
        )
        self.assertIn("ld-musl-aarch64.so.1", cyberbrick_board_docs)
        self.assertIn("`libcamera.so.*`", cyberbrick_board_docs)
        self.assertIn("`libcamera-base.so.*`", cyberbrick_board_docs)
        # Both mise time settings must be off on a board. minimum_release_age
        # left at its 24h default resolves `latest` to nothing and warns; a
        # non-zero fetch_remote_versions_cache is worse because it is silent —
        # `mise upgrade` reports everything up to date and stays on the old
        # release. Boards install first-party releases minutes after publish,
        # so both defaults are tuned against exactly this case. Matches
        # rig/install-mise-tools.sh, guarded below.
        self.assertIn('minimum_release_age = "0s"', cyberbrick_board_docs)
        self.assertIn('fetch_remote_versions_cache = "0s"', cyberbrick_board_docs)
        self.assertIn(
            "/root/.config/txing/${TXING_DEVICE}-daemon/SFSRootCAG2.pem",
            cyberbrick_board_docs,
        )
        self.assertIn("TXING_KVS_SYSTEM_CA_CERT_PATH", cyberbrick_board_docs)
        self.assertIn(
            "Starfield Services Root Certificate Authority - G2",
            cyberbrick_board_docs,
        )
        self.assertNotIn("/etc/txing/kvs-ca.pem", cyberbrick_board_docs)
        self.assertIn('RESOLV_CONF="/run/resolv.conf"', cyberbrick_board_docs)
        self.assertIn("alias root-rw=", cyberbrick_board_docs)
        self.assertIn("alias root-ro=", cyberbrick_board_docs)
        self.assertIn("mount /tmp ; mount /var/tmp", cyberbrick_board_docs)
        self.assertIn("tmpfs  /var/log", cyberbrick_board_docs)
        # All three Unit components move in one command even though KVS has its
        # own release stream. A partial upgrade leaves the gRPC contracts
        # mismatched, so the guard is on the single invocation.
        self.assertIn(
            "/root/.local/bin/mise upgrade \\\n"
            "    txing-${TXING_DEVICE}-daemon \\\n"
            "    txing-board-kvs-master \\\n"
            "    txing-${TXING_DEVICE}-hardware-worker\n",
            cyberbrick_board_docs,
        )
        self.assertIn("#### Unit runtime", cyberbrick_board_docs)
        self.assertIn("#### Cyberbrick runtime", cyberbrick_board_docs)
        self.assertNotIn("#### Cyberbrick MAVLink cutover", cyberbrick_board_docs)
        self.assertIn("txing-cyberbrick-mavlink", cyberbrick_board_docs)
        self.assertIn("txing-cyberbrick-ardupilot.defaults.parm", cyberbrick_board_docs)
        self.assertIn("udpin:127.0.0.1:14550", cyberbrick_ardupilot_service)
        self.assertIn("FS_GCS_TIMEOUT 1", cyberbrick_board_docs)
        self.assertIn("SERVO1_FUNCTION 73", cyberbrick_board_docs)
        self.assertIn("SERVO2_FUNCTION 74", cyberbrick_board_docs)
        self.assertIn("ss -uanp | grep -F '127.0.0.1:14550'", cyberbrick_board_docs)
        self.assertNotIn("ss -lunp | grep", cyberbrick_board_docs)
        self.assertIn("two loopback `ESTAB` rows", cyberbrick_board_docs)
        self.assertIn("after txing-cyberbrick-ardupilot", cyberbrick_mavlink_service)
        self.assertIn("after txing-cyberbrick-mavlink", cyberbrick_daemon_service)
        self.assertIn("test ! -e /etc/init.d/txing-cyberbrick-hardware-worker", cyberbrick_board_docs)
        self.assertNotIn("udpin:0.0.0.0:14550", cyberbrick_board_docs)
        self.assertIn(
            "Run `apk upgrade` and `mise upgrade` in the same "
            "maintenance window",
            normalized_cyberbrick_board_docs,
        )
        self.assertIn(
            "Confirm the release notes name the target branch",
            normalized_cyberbrick_board_docs,
        )
        self.assertNotIn("systemctl", cyberbrick_board_docs)
        self.assertNotIn("apt-get", cyberbrick_board_docs)
        # The unified runbook lists both device types in its identifier table,
        # so unit binaries appear by design. What must not come back is the
        # per-device duplication: no second board runbook, and no device name
        # outside that table in the body.
        self.assertFalse(
            (REPO_ROOT / "docs" / "components" / "cyberbrick-board.md").exists()
        )
        table, _, body = cyberbrick_board_docs.partition("## Local Protocol Contracts")
        self.assertIn("txing-unit-daemon", table)
        self.assertIn("txing-cyberbrick-daemon", table)
        for stale in ("just cyberbrick::daemon::", "just unit::daemon::"):
            self.assertNotIn(stale, cyberbrick_board_docs)
        self.assertNotIn("libcamera.so.0.6", cyberbrick_board_docs)

        self.assertIn("components/board.md", installation_docs)
        self.assertIn("rc-update add <service> default", installation_docs)
        self.assertIn("setup-disk -m sys", installation_docs)
        self.assertIn(
            "from the `cyberbrick-v*` and `kvs-master-v*` GitHub Release "
            "streams through root-owned `mise`, supervised by OpenRC on a "
            "read-only root filesystem",
            normalized_installation_docs,
        )

        self.assertIn("components/board.md", artifacts_docs)
        self.assertIn(
            "/root/.config/txing/cyberbrick-daemon/daemon.env", artifacts_docs
        )
        self.assertIn(
            "/root/.config/mise/conf.d/txing-cyberbrick-runtime.toml",
            artifacts_docs,
        )
        self.assertIn(
            "/root/.local/share/mise/installs/"
            "txing-cyberbrick-daemon/latest/txing-cyberbrick-daemon",
            artifacts_docs,
        )
        self.assertIn("/etc/init.d/txing-cyberbrick-daemon", artifacts_docs)
        self.assertIn("/etc/init.d/txing-cyberbrick-kvs-master", artifacts_docs)
        self.assertIn("/etc/init.d/txing-cyberbrick-mavlink", artifacts_docs)
        self.assertIn("/etc/init.d/txing-cyberbrick-ardupilot", artifacts_docs)
        self.assertNotIn("txing-cyberbrick-hardware-worker", artifacts_docs)
        self.assertIn("/lib/ld-musl-aarch64.so.1", artifacts_docs)
        self.assertIn(
            "`apk upgrade` and `mise upgrade` happen together",
            normalized_artifacts_docs,
        )
        self.assertIn(
            "an Alpine release bump requires a shared KVS release built on "
            "that Alpine version first",
            normalized_artifacts_docs,
        )

        self.assertIn("components/board.md", docs_index)
        self.assertIn(
            "`cyberbrick`: `sparkplug`, `ble`, `power`, `board`, `mavlink`, `video`",
            docs_index,
        )

    def test_board_runbook_enables_hardware_before_starting_services(self) -> None:
        """The PWM overlay and camera are configured before the services start.

        Both need a reboot to take effect and both are probed at every service
        start. Configured afterwards, the first start of the hardware worker
        fails on a missing pwmchip0 and the KVS master on zero enumerated
        cameras — neither a real fault, but indistinguishable from one in the
        logs, which is exactly where a bring-up gets read past.
        """
        runbook = (REPO_ROOT / "docs" / "components" / "board.md").read_text(
            encoding="utf-8"
        )
        pwm = runbook.index("### 5. Enable PWM Overlay And Camera")
        services = runbook.index("### 6. Install Device Runtime And OpenRC Services")
        read_only = runbook.index("### 7. Configure Read-Only Root")
        self.assertLess(pwm, services)
        self.assertLess(services, read_only)

        # The overlay step ends by confirming the hardware it just enabled,
        # so the next step starts against a board that already has it.
        self.assertIn("ls -d /sys/class/pwm/pwmchip0", runbook[pwm:services])
        # And the services step treats a missing chip as a fault rather than
        # as a step still to come.
        self.assertIn(
            "`PWM chip path does not exist` is a **failure** here",
            " ".join(runbook[services:read_only].split()),
        )

    def test_cyberbrick_ardupilot_defaults_and_release_cutover_are_tracked(self) -> None:
        """Cyberbrick boots deterministic ArduPilot defaults beside the release binary."""
        defaults = (
            REPO_ROOT / "devices" / "cyberbrick" / "ardupilot" / "defaults.parm"
        ).read_text(encoding="utf-8")
        workflow = (
            REPO_ROOT / ".github" / "workflows" / "release-cyberbrick.yml"
        ).read_text(encoding="utf-8")
        runbook = (REPO_ROOT / "docs" / "components" / "board.md").read_text(
            encoding="utf-8"
        )
        ardupilot_service = (
            REPO_ROOT
            / "devices"
            / "cyberbrick"
            / "ardupilot"
            / "openrc"
            / "txing-cyberbrick-ardupilot"
        ).read_text(encoding="utf-8")
        mavlink_service = (
            REPO_ROOT
            / "devices"
            / "common"
            / "board"
            / "daemon"
            / "openrc"
            / "txing-cyberbrick-mavlink"
        ).read_text(encoding="utf-8")
        kvs_service = (
            REPO_ROOT
            / "devices"
            / "common"
            / "board"
            / "kvs_master"
            / "openrc"
            / "txing-kvs-master"
        ).read_text(encoding="utf-8")

        expected = {
            "SERIAL0_PROTOCOL 2",
            "SYSID_MYGCS 255",
            "FS_GCS_ENABLE 1",
            "FS_GCS_TIMEOUT 1",
            "FS_ACTION 2",
            "INITIAL_MODE 0",
            "MODE2 4",
            "MOT_PWM_TYPE 0",
            "SERVO1_FUNCTION 73",
            "SERVO2_FUNCTION 74",
            "SERVO1_MIN 1000",
            "SERVO1_TRIM 1500",
            "SERVO1_MAX 2000",
            "SERVO2_MIN 1000",
            "SERVO2_TRIM 1500",
            "SERVO2_MAX 2000",
            "RC_OPTIONS 1",
            "FS_THR_ENABLE 0",
            "ARMING_CHECK 0",
        }
        for value in expected:
            with self.subTest(value=value):
                self.assertIn(value, defaults)
        self.assertNotIn("MOT_PWM_FREQ", defaults)
        self.assertNotIn("GPIO", defaults)
        self.assertIn("txing-cyberbrick-ardupilot.defaults.parm", workflow)
        self.assertIn('"$ARDUPILOT_BINARY" "$ARDUPILOT_DEFAULTS"', workflow)
        self.assertIn(
            'expected_listing="$(printf \'%s\\n%s\' "$ARDUPILOT_BINARY" "$ARDUPILOT_DEFAULTS")"',
            workflow,
        )
        ardupilot_smoke = workflow.split("- name: Run Alpine ArduPilot smoke", 1)[1]
        self.assertIn('-e GITHUB_WORKSPACE="$GITHUB_WORKSPACE"', ardupilot_smoke)
        cyberbrick_runtime = runbook.split("#### Cyberbrick runtime", 1)[1]
        self.assertNotIn(
            "/root/.config/mise/conf.d/txing-cyberbrick-daemon.toml",
            cyberbrick_runtime,
        )
        self.assertIn("--defaults ${defaults}", ardupilot_service)
        self.assertIn("udpin:127.0.0.1:14550", ardupilot_service)
        self.assertNotIn("udpin:0.0.0.0:14550", ardupilot_service)
        self.assertIn(
            'eerror "MAVLink daemon environment is missing: $daemon_env"',
            mavlink_service,
        )
        self.assertIn(
            'eerror "KVS master CA certificate is missing: $ca_cert"',
            kvs_service,
        )
        self.assertIn(
            "checkpath --directory --mode 0755 --owner root:root "
            "/var/tmp/txing-cyberbrick-ardupilot || return 1\n"
            "    checkpath --directory --mode 0755 --owner root:root "
            "/var/tmp/txing-cyberbrick-ardupilot/storage || return 1",
            ardupilot_service,
        )

    def test_tbot_ardupilot_is_the_loopback_mavlink_motor_owner(self) -> None:
        """TBot boots ArduPilot and MAVLink without a hardware-worker fallback."""
        defaults = (
            REPO_ROOT / "devices" / "tbot" / "ardupilot" / "defaults.parm"
        ).read_text(encoding="utf-8")
        diagnostic_defaults = (
            REPO_ROOT / "devices" / "tbot" / "ardupilot" / "diagnostic.parm"
        ).read_text(encoding="utf-8")
        hwdef = (
            REPO_ROOT / "devices" / "tbot" / "ardupilot" / "hwdef.dat"
        ).read_text(encoding="utf-8")
        patch = (
            REPO_ROOT
            / "devices"
            / "tbot"
            / "ardupilot"
            / "patches"
            / "0001-linux-tbot-sysfs-pwm.patch"
        ).read_text(encoding="utf-8")
        workflow = (
            REPO_ROOT / ".github" / "workflows" / "release-tbot.yml"
        ).read_text(encoding="utf-8")
        service = (
            REPO_ROOT
            / "devices"
            / "tbot"
            / "ardupilot"
            / "openrc"
            / "txing-tbot-ardupilot"
        ).read_text(encoding="utf-8")
        mavlink_service = (
            REPO_ROOT
            / "devices"
            / "common"
            / "board"
            / "daemon"
            / "openrc"
            / "txing-tbot-mavlink"
        ).read_text(encoding="utf-8")
        tbot_daemon_service = (
            REPO_ROOT
            / "devices"
            / "common"
            / "board"
            / "daemon"
            / "openrc"
            / "txing-tbot-daemon"
        ).read_text(encoding="utf-8")
        aws_lib = (AWS_DIR / "scripts" / "aws_lib.sh").read_text(encoding="utf-8")
        board_justfile = (
            REPO_ROOT / "devices" / "common" / "board" / "justfile"
        ).read_text(encoding="utf-8")
        artifacts_docs = (REPO_ROOT / "docs" / "artifacts.md").read_text(
            encoding="utf-8"
        )
        runbook = (REPO_ROOT / "docs" / "components" / "board.md").read_text(
            encoding="utf-8"
        )
        tbot_runtime = runbook.split("#### TBot MAVLink runtime", 1)[1].split(
            "#### Historical TBot direct-QGroundControl proof of concept", 1
        )[0]
        tbot_artifacts = artifacts_docs.split("### TBot board", 1)[1].split(
            "### Cyberbrick board", 1
        )[0]

        for value in {
            "SERIAL0_PROTOCOL -1",
            "SERIAL1_PROTOCOL 2",
            "FS_GCS_ENABLE 1",
            "FS_TIMEOUT 1",
            "FS_ACTION 2",
            "LOG_BACKEND_TYPE 0",
            "MOT_PWM_TYPE 3",
            "SERVO1_FUNCTION 73",
            "SERVO2_FUNCTION 74",
            "RELAY1_FUNCTION 5",
            "RELAY1_PIN 5",
            "RELAY2_FUNCTION 6",
            "RELAY2_PIN 6",
            "ARMING_SKIPCHK -1",
        }:
            with self.subTest(value=value):
                self.assertIn(value, defaults)
        for value in {
            "LOG_BACKEND_TYPE 1",
            "LOG_BITMASK 65535",
            "LOG_DISARMED 1",
        }:
            with self.subTest(value=value):
                self.assertIn(value, diagnostic_defaults)
        self.assertNotRegex(defaults, r"(?m)^ARMING_CHECK(?:\s|$)")
        self.assertNotRegex(defaults, r"(?m)^FS_GCS_TIMEOUT(?:\s|$)")
        self.assertNotRegex(defaults, r"(?m)^MOT_PWM_FREQ(?:\s|$)")
        self.assertIn("HAL_LINUX_GPIO_TBOT_ENABLED 1", hwdef)
        self.assertIn("HAL_LINUX_GPIO_TBOT_CHIP 0", hwdef)
        self.assertNotIn("HAL_LINUX_GPIO_RPI_ENABLED", hwdef)
        self.assertIn("GPIO_GET_LINEHANDLE_IOCTL", patch)
        self.assertIn("GPIOHANDLE_SET_LINE_VALUES_IOCTL", patch)
        self.assertIn("AP_INERTIALSENSOR_DUMMY_BACKEND", patch)
        self.assertIn("AP_InertialSensor_NONE::detect", patch)
        self.assertIn("synthetic IMU backend", hwdef)
        self.assertIn('"/dev/gpiochip%u"', patch)
        self.assertNotIn("Failed to get GPIO memory map", patch)
        self.assertIn("txing-tbot-ardupilot-linux-aarch64.tar.gz", workflow)
        self.assertIn("txing-tbot-ardupilot-source.tar.gz", workflow)
        self.assertIn(
            "ARDUPILOT_DIAGNOSTIC_DEFAULTS: txing-tbot-ardupilot.diagnostic.parm",
            workflow,
        )
        self.assertIn("MAVLINK_ASSET: txing-tbot-mavlink-linux-aarch64.tar.gz", workflow)
        self.assertNotIn("txing-tbot-hardware-worker", workflow)
        self.assertIn(
            'txing_cert_install_board_service "$devices_dir/tbot/ardupilot/openrc/txing-tbot-ardupilot"',
            aws_lib,
        )
        self.assertIn(
            'txing_cert_install_board_service "$devices_dir/common/board/daemon/openrc/txing-tbot-mavlink"',
            aws_lib,
        )
        self.assertNotIn("txing-tbot-hardware-worker\" \"$services_dir", aws_lib)
        self.assertFalse(
            (
                REPO_ROOT
                / "devices"
                / "common"
                / "board"
                / "hardware_worker"
                / "openrc"
                / "txing-tbot-hardware-worker"
            ).exists()
        )

        self.assertIn("#!/sbin/openrc-run", service)
        self.assertIn("supervisor=supervise-daemon", service)
        self.assertIn("--serial1 udpin:127.0.0.1:14550", service)
        self.assertNotIn("udpin:0.0.0.0:14550", service)
        self.assertNotIn("--serial0 udpin:", service)
        self.assertIn("/var/tmp/txing-tbot-ardupilot/storage", service)
        self.assertIn("/var/tmp/txing-tbot-ardupilot/terrain", service)
        self.assertIn("/var/log/txing-tbot-ardupilot", service)
        self.assertIn("diagnostic-logging.enabled", service)
        self.assertIn("/var/tmp/txing-tbot-ardupilot/logs", service)
        self.assertIn("stop_post()", service)
        self.assertIn('rm -f "$diagnostic_marker"', service)
        self.assertIn("respawn_delay=5", service)
        self.assertIn("respawn_max=5", service)
        self.assertIn("respawn_period=600", service)
        self.assertNotIn("txing-tbot-hardware-worker", service)
        self.assertNotIn("txing-tbot-daemon", service)
        self.assertNotIn("rc-update", service)

        self.assertIn(
            "ArduPilot, the local MAVLink service, the daemon, and the shared\n"
            "KVS master in that order",
            tbot_runtime,
        )
        self.assertIn("txing-tbot-mavlink", tbot_runtime)
        self.assertIn("TBot has no MCP, hardware-worker, or\nautomatic fallback path", tbot_runtime)
        self.assertIn(
            'install -m 755 "$SERVICE_DIR/txing-tbot-ardupilot" /etc/init.d/txing-tbot-ardupilot',
            tbot_runtime,
        )
        self.assertIn(
            'install -m 755 "$SERVICE_DIR/txing-tbot-mavlink" '
            "/etc/init.d/txing-tbot-mavlink",
            tbot_runtime,
        )
        self.assertIn(
            "rc-update del txing-tbot-hardware-worker default || true",
            tbot_runtime,
        )
        self.assertIn(
            "test ! -e /etc/init.d/txing-tbot-hardware-worker", tbot_runtime
        )
        self.assertIn("127.0.0.1:14550", tbot_runtime)
        self.assertIn(
            "Production disables ArduPilot's DataFlash file backend", tbot_runtime
        )
        self.assertIn("diagnostic-logging.enabled", tbot_runtime)
        self.assertNotIn("udpin:0.0.0.0:14550", tbot_runtime)
        self.assertIn("Rover.stg.pre-mavlink-cutover", tbot_runtime)
        self.assertIn('just aws::deploy-device "$RIG_THING_ID" tbot "$TBOT_DEVICE_NAME"', tbot_runtime)
        self.assertIn("just aws::cert \"$THING_ID\"", tbot_runtime)
        self.assertLess(
            tbot_runtime.index('just aws::deploy-device "$RIG_THING_ID" tbot "$TBOT_DEVICE_NAME"'),
            tbot_runtime.index("root-rw"),
        )
        self.assertIn("deploy the matching Office source after board validation", tbot_runtime)
        self.assertIn("manually remove the obsolete retained TBot MCP topics", tbot_runtime)
        self.assertIn(
            "500 ms gap in\n"
            "`MANUAL_CONTROL` is only a drive-input watchdog: it requests neutral without\n"
            "changing mode or disarming",
            tbot_runtime,
        )
        self.assertIn("after txing-tbot-ardupilot", mavlink_service)
        self.assertIn("after txing-tbot-mavlink", tbot_daemon_service)
        self.assertIn("tbot | cyberbrick) build_mavlink", board_justfile)
        self.assertIn(
            'tbot | cyberbrick) component_binary="txing-$device-mavlink"',
            board_justfile,
        )
        self.assertNotIn("unit | tbot) build_hardware_worker", board_justfile)
        for asset in (
            "txing-tbot-daemon-linux-aarch64.tar.gz",
            "txing-tbot-mavlink-linux-aarch64.tar.gz",
            "txing-tbot-ardupilot-linux-aarch64.tar.gz",
            "txing-board-kvs-master-linux-aarch64.tar.gz",
            "txing-tbot-ardupilot-source.tar.gz",
            "txing-tbot-ardupilot.diagnostic.parm",
        ):
            with self.subTest(asset=asset):
                self.assertIn(asset, tbot_artifacts)
        self.assertNotIn("txing-tbot-hardware-worker", tbot_artifacts)
        self.assertIn("does not publish, install, or start a hardware worker", tbot_artifacts)

    def test_board_runbook_shell_blocks_are_copy_pasteable(self) -> None:
        """Every `sh` block in the board runbook must run as pasted.

        The runbook is followed by hand against live hardware, so a block that
        carries a `<placeholder>` cannot be pasted and a block with unbalanced
        quoting or an unterminated heredoc fails halfway through, part-applied.
        The device type is the only thing that varies and it travels in
        TXING_DEVICE, which the shell expands.
        """
        runbook = (REPO_ROOT / "docs" / "components" / "board.md").read_text(
            encoding="utf-8"
        )

        blocks: list[tuple[int, str]] = []
        language: str | None = None
        start_line = 0
        current: list[str] = []
        for number, line in enumerate(runbook.splitlines(), start=1):
            if line.startswith("```"):
                if language is None:
                    language = line[3:].strip()
                    start_line = number
                    current = []
                else:
                    if language == "sh":
                        blocks.append((start_line, "\n".join(current) + "\n"))
                    language = None
                continue
            if language is not None:
                current.append(line)

        self.assertIsNone(language, "unterminated code fence in board.md")
        self.assertGreater(len(blocks), 20, "board runbook shell blocks not found")

        placeholder = re.compile(r"<[a-z][a-z0-9-]*>")
        bash_brace_expansion = re.compile(
            r"(?<!\$)\{[^\s{},]+(?:,[^\s{},]+)+\}"
        )
        for start_line, block in blocks:
            with self.subTest(line=start_line):
                found = placeholder.findall(block)
                self.assertEqual(
                    found,
                    [],
                    f"board.md:{start_line} shell block has placeholders {found}; "
                    "use ${TXING_DEVICE} so the block can be pasted as written",
                )
                parsed = subprocess.run(
                    ["sh", "-n"],
                    input=block,
                    capture_output=True,
                    text=True,
                    check=False,
                )
                self.assertEqual(
                    parsed.returncode,
                    0,
                    f"board.md:{start_line} shell block does not parse: "
                    f"{parsed.stderr.strip()}",
                )
                self.assertNotRegex(
                    block,
                    r"(?m)^\s*reboot\s*$",
                    f"board.md:{start_line} must leave reboot as a separate "
                    "operator action",
                )
                self.assertIsNone(
                    bash_brace_expansion.search(block),
                    f"board.md:{start_line} uses Bash-only brace expansion; "
                    "board commands must work in BusyBox ash",
                )

    def test_board_docs_keep_reboot_out_of_copy_paste_blocks(self) -> None:
        """A pasted maintenance block must never reboot the board unexpectedly."""
        for name in ("board.md", "board-debian-frozen.md"):
            with self.subTest(document=name):
                document = (
                    REPO_ROOT / "docs" / "components" / name
                ).read_text(encoding="utf-8")
                blocks = re.findall(r"```(?:sh|bash)\n(.*?)```", document, re.DOTALL)
                self.assertGreater(len(blocks), 0)
                for block in blocks:
                    self.assertNotRegex(block, r"(?m)^\s*reboot\s*$")

    def test_board_runbook_installs_service_owned_openrc_scripts(self) -> None:
        runbook = (REPO_ROOT / "docs" / "components" / "board.md").read_text(
            encoding="utf-8"
        )
        service_paths = (
            REPO_ROOT / "devices" / "common" / "board" / "hardware_worker" / "openrc" / "txing-unit-hardware-worker",
            REPO_ROOT / "devices" / "common" / "board" / "daemon" / "openrc" / "txing-unit-daemon",
            REPO_ROOT / "devices" / "common" / "board" / "daemon" / "openrc" / "txing-tbot-mavlink",
            REPO_ROOT / "devices" / "common" / "board" / "daemon" / "openrc" / "txing-tbot-daemon",
            REPO_ROOT / "devices" / "tbot" / "ardupilot" / "openrc" / "txing-tbot-ardupilot",
            REPO_ROOT / "devices" / "common" / "board" / "kvs_master" / "openrc" / "txing-kvs-master",
            REPO_ROOT / "devices" / "cyberbrick" / "ardupilot" / "openrc" / "txing-cyberbrick-ardupilot",
            REPO_ROOT / "devices" / "common" / "board" / "daemon" / "openrc" / "txing-cyberbrick-mavlink",
            REPO_ROOT / "devices" / "common" / "board" / "daemon" / "openrc" / "txing-cyberbrick-daemon",
        )

        self.assertNotIn("cat >/etc/init.d", runbook)
        self.assertIn(
            'SERVICE_DIR=/root/.config/txing/${TXING_DEVICE}-daemon/services',
            runbook,
        )
        self.assertIn(
            "SERVICE_DIR=/root/.config/txing/cyberbrick-daemon/services",
            runbook,
        )
        self.assertIn(
            'install -m 755 "$SERVICE_DIR/txing-kvs-master" '
            "/etc/init.d/txing-${TXING_DEVICE}-kvs-master",
            runbook,
        )
        self.assertIn(
            'install -m 755 "$SERVICE_DIR/txing-kvs-master" '
            "/etc/init.d/txing-cyberbrick-kvs-master",
            runbook,
        )
        for path in service_paths:
            with self.subTest(service=path.name):
                self.assertTrue(path.is_file())
                self.assertTrue(os.access(path, os.X_OK))
                self.assertTrue(
                    path.read_text(encoding="utf-8").startswith("#!/sbin/openrc-run\n")
                )
                subprocess.run(["sh", "-n", str(path)], check=True)

    def test_rig_mise_config_uses_github_assets_without_greengrass(self) -> None:
        installer = (REPO_ROOT / "rig" / "install-mise-tools.sh").read_text(
            encoding="utf-8"
        )

        self.assertIn('txing-sparkplug-manager = "github:$owner/$repo"', installer)
        self.assertIn('txing-ble-connectivity = "github:$owner/$repo"', installer)
        self.assertIn('txing-thread-connectivity = "github:$owner/$repo"', installer)
        self.assertNotIn('txing-aws-connectivity = "github:$owner/$repo"', installer)
        self.assertNotIn('txing-rig-deploy = "github:$owner/$repo"', installer)
        self.assertIn('[settings]', installer)
        self.assertIn('fetch_remote_versions_cache = "0s"', installer)
        self.assertIn('minimum_release_age = "0s"', installer)
        self.assertIn('version_prefix = "rig-v"', installer)
        self.assertIn('asset_pattern = "txing-sparkplug-manager-linux-aarch64.tar.gz"', installer)
        self.assertIn('asset_pattern = "txing-ble-connectivity-linux-aarch64.tar.gz"', installer)
        self.assertIn('asset_pattern = "txing-thread-connectivity-linux-aarch64.tar.gz"', installer)
        self.assertNotIn('asset_pattern = "txing-rig-deploy-linux-aarch64.tar.gz"', installer)
        self.assertNotIn("txing-greengrass-lite", installer)
        self.assertNotIn("aws-greengrass-lite-deb-arm64.zip", installer)
        self.assertNotIn('version_prefix = "greengrass-lite-v"', installer)
        self.assertNotIn("prerelease = true", installer)
        self.assertNotIn("sudo", installer)
        self.assertNotIn("run as root", installer)
        self.assertNotIn("chown", installer)

    def test_rig_docs_describe_standalone_daemons(self) -> None:
        rig_justfile = (REPO_ROOT / "rig" / "justfile").read_text(encoding="utf-8")
        rig_docs = (REPO_ROOT / "docs" / "components" / "rig.md").read_text(
            encoding="utf-8"
        )
        sparkplug_lifecycle = (
            REPO_ROOT / "docs" / "sparkplug-lifecycle.md"
        ).read_text(encoding="utf-8")
        milestone_docs = (
            REPO_ROOT
            / "docs"
            / "history"
            / "milestones"
            / "doc-26 - Milestone-rig-idle-cost-parity.md"
        ).read_text(encoding="utf-8")
        installation_docs = (REPO_ROOT / "docs" / "installation.md").read_text(
            encoding="utf-8"
        )

        self.assertNotIn("RequiresPrivilege: true", rig_justfile)
        self.assertIn("Canonical `raspi` rig installation", installation_docs)
        self.assertIn("components/rig.md", installation_docs)
        self.assertIn("txing-sparkplug-manager", rig_docs)
        self.assertIn("txing-ble-connectivity", rig_docs)
        self.assertIn("txing-thread-connectivity", rig_docs)
        self.assertIn("just rig::status", rig_docs)
        self.assertIn("## Cost Posture", rig_docs)
        self.assertIn("REDCON 1 is the normal affordable resting state", rig_docs)
        self.assertIn("TXING_INVENTORY_INTERVAL_SECONDS=300", rig_docs)
        self.assertIn("NCMD redcon=4 -> 1", rig_docs)
        self.assertIn("AWS Budgets monthly cost alert", rig_docs)
        self.assertIn("rig-daemon.target", rig_docs)
        self.assertIn("/root/.config/txing/rig-daemon", rig_docs)
        self.assertIn("/run/txing-rig/rig-ipc.sock", rig_docs)
        self.assertIn("PartOf=rig-daemon.target", rig_docs)
        self.assertIn("sudo systemctl restart rig-daemon.target", rig_docs)
        self.assertIn("mise upgrade", rig_docs)
        self.assertIn("rename `TXING_BLE_NO_BLE` to `TXING_BLE_NO_RADIO`", rig_docs)
        self.assertIn("the old name is not\nread by current daemons", rig_docs)
        self.assertIn('version_prefix = "rig-v"', rig_docs)
        self.assertIn("model is forward-only", rig_docs)
        self.assertIn("bluetooth", rig_docs)
        self.assertNotIn("aws-greengrass-lite-deb-arm64.zip", rig_docs)
        self.assertNotIn("/etc/greengrass", rig_docs)
        self.assertNotIn("/var/lib/greengrass", rig_docs)
        self.assertNotIn("just aws::publish-rig latest", rig_docs)
        self.assertNotIn("gg_component", rig_docs)
        self.assertIn("root-owned `mise`", rig_docs)
        self.assertIn("expected affordable idle-awake posture", sparkplug_lifecycle)
        self.assertIn("## Measurement evidence", milestone_docs)
        self.assertIn("searchIndex=2/3/4/5", milestone_docs)
        self.assertIn("8,640 refreshes/month", milestone_docs)
        self.assertIn("43,200 ticks/device/month", milestone_docs)
        self.assertIn("<= ~$0.50/month/device met", milestone_docs)

    def test_lambda_release_publish_uses_shared_python_only(self) -> None:
        aws_justfile = (REPO_ROOT / "shared" / "aws" / "justfile").read_text(
            encoding="utf-8"
        )
        release_justfile = (REPO_ROOT / "release" / "justfile").read_text(
            encoding="utf-8"
        )
        witness_justfile = (REPO_ROOT / "witness" / "justfile").read_text(
            encoding="utf-8"
        )
        cloud_mcu_justfile = (REPO_ROOT / "devices" / "cloud-mcu" / "justfile").read_text(
            encoding="utf-8"
        )
        cloud_mcu_lambda_justfile = (
            REPO_ROOT / "devices" / "cloud-mcu" / "lambda" / "justfile"
        ).read_text(encoding="utf-8")
        artifacts_docs = (REPO_ROOT / "docs" / "artifacts.md").read_text(
            encoding="utf-8"
        )
        aws_docs = (REPO_ROOT / "docs" / "aws.md").read_text(encoding="utf-8")
        cloud_mcu_docs = (REPO_ROOT / "devices" / "cloud-mcu" / "README.md").read_text(
            encoding="utf-8"
        )
        aws_lib = (REPO_ROOT / "shared" / "aws" / "scripts" / "aws_lib.sh").read_text(
            encoding="utf-8"
        )
        scripts_dir = REPO_ROOT / "shared" / "aws" / "scripts"

        self.assertIn("bump component='' target=''", release_justfile)
        self.assertIn("build component='' ref=''", release_justfile)
        self.assertIn("publish component='' release='latest'", release_justfile)
        self.assertIn("release components: {{components}}", release_justfile)
        self.assertIn("release publish components: lambda rig", release_justfile)
        self.assertIn("usage: just release::publish <component> [release]", release_justfile)
        self.assertIn("release-lambda.yml", release_justfile)
        self.assertIn('gh workflow run "$workflow" --ref "$release_ref"', release_justfile)
        self.assertIn("ssh rig", release_justfile)
        self.assertIn('sudo su - -c "mise upgrade"', release_justfile)
        self.assertIn("sudo systemctl restart rig-daemon.target", release_justfile)
        self.assertIn("stack_parameter ReleasePublisherFunctionName", release_justfile)
        self.assertIn("aws lambda invoke", release_justfile)
        self.assertIn("Deploy And Publish", aws_docs)
        self.assertIn("CloudFormation **deploy**", artifacts_docs)
        self.assertIn("**publish** promotes already-built artifacts", artifacts_docs)
        self.assertIn("just release::publish lambda", cloud_mcu_docs)
        self.assertNotIn("just release::publish\n", artifacts_docs)
        self.assertNotIn("just release::publish\n", aws_docs)
        self.assertNotIn("just release::publish\n", cloud_mcu_docs)
        self.assertNotIn("publish release='latest'", aws_justfile)
        self.assertNotIn("publish-lambda release='latest'", aws_justfile)
        self.assertNotIn("publish release='latest'", witness_justfile)
        self.assertNotIn("publish release='latest'", cloud_mcu_justfile)
        self.assertNotIn("publish release='latest'", cloud_mcu_lambda_justfile)
        self.assertNotIn("publish-cloud-rig", cloud_mcu_lambda_justfile)
        self.assertNotIn("publish-cloud-mcu", cloud_mcu_lambda_justfile)
        self.assertNotIn("publish-rig release='latest'", aws_justfile)
        self.assertNotIn("deploy-lambdas release='latest'", aws_justfile)
        self.assertNotIn("deploy-lambdas stack_name=stack_name", aws_justfile)
        self.assertNotIn("deploy-local-lambda", aws_justfile)
        self.assertIn("latest|lambda-v[0-9]*|v[0-9]*|[0-9]*)", release_justfile)
        self.assertIn("lambda-vX.Y.Z", release_justfile)
        self.assertIn("deploy stack_name=stack_name", aws_justfile)
        self.assertIn("deploy-base stack_name=stack_name", aws_justfile)
        self.assertIn("_deploy-clean-stack stack_name=stack_name", aws_justfile)
        self.assertIn("_deploy-enlist-lambda stack_name=stack_name", aws_justfile)
        self.assertIn("_deploy-publish-release-lambda stack_name=stack_name", aws_justfile)
        self.assertIn("lambda_stack_name aws-clean-stack", aws_justfile)
        self.assertIn("lambda_stack_name aws-enlist-txing", aws_justfile)
        self.assertIn("lambda_stack_name aws-publish-release", aws_justfile)
        self.assertIn("witness::deploy", aws_justfile)
        self.assertIn("cloud-mcu::deploy", aws_justfile)
        self.assertNotIn("clean-stack::deploy", aws_justfile)
        self.assertNotIn("enlist-lambda::deploy", aws_justfile)
        self.assertNotIn("publish-release-lambda::deploy", aws_justfile)
        self.assertNotIn("mod clean-stack", aws_justfile)
        self.assertNotIn("mod enlist-lambda", aws_justfile)
        self.assertNotIn("mod publish-release-lambda", aws_justfile)
        self.assertNotIn("scripts/txing-lambda-deploy", aws_justfile)
        self.assertNotIn("witness::build", aws_justfile)
        self.assertNotIn('enlist/justfile" build', aws_justfile)
        self.assertIn("LambdaArtifactsBucketName=$artifact_bucket", aws_lib)
        self.assertIn("AwsAdminCodeS3Bucket=$artifact_bucket", aws_lib)
        self.assertIn("AwsAdminCodeS3Key=$admin_key", aws_lib)
        self.assertIn("cfn/aws-admin/$admin_hash.zip", aws_lib)
        self.assertFalse(
            (
                REPO_ROOT / "shared" / "aws" / "lambdas" / "aws-clean-stack" / "justfile"
            ).exists()
        )
        self.assertFalse(
            (
                REPO_ROOT / "shared" / "aws" / "lambdas" / "aws-enlist-txing" / "justfile"
            ).exists()
        )
        self.assertFalse(
            (
                REPO_ROOT / "shared" / "aws" / "lambdas" / "aws-publish-release" / "justfile"
            ).exists()
        )
        self.assertFalse((scripts_dir / "txing-lambda-deploy-release").exists())
        self.assertFalse((scripts_dir / "txing-lambda-deploy-local").exists())

    def test_greengrass_lite_submodule_removed_for_distribution_install(self) -> None:
        self.assertFalse((REPO_ROOT / "rig" / "greengrass-lite-build.env").exists())
        self.assertFalse(
            (REPO_ROOT / "rig" / "scripts" / "greengrass-lite-version").exists()
        )

        gitmodules_path = REPO_ROOT / ".gitmodules"
        gitmodules = (
            gitmodules_path.read_text(encoding="utf-8")
            if gitmodules_path.exists()
            else ""
        )
        self.assertNotIn(
            '[submodule "aws-greengrass/aws-greengrass-lite"]', gitmodules
        )
        self.assertNotIn(
            "path = modules/aws-greengrass/aws-greengrass-lite", gitmodules
        )
        self.assertNotIn(
            '[submodule "awslabs/amazon-kinesis-video-streams-webrtc-sdk-c"]',
            gitmodules,
        )
        self.assertNotIn(
            "path = modules/awslabs/amazon-kinesis-video-streams-webrtc-sdk-c",
            gitmodules,
        )
        self.assertNotIn('[submodule "nrfconnect/sdk-nrf"]', gitmodules)
        self.assertNotIn("path = modules/nrfconnect/sdk-nrf", gitmodules)

    def test_greengrass_lite_helper_removed(self) -> None:
        self.assertFalse(
            (REPO_ROOT / "rig" / "scripts" / "txing-greengrass-lite").exists()
        )

    def test_release_version_is_manual(self) -> None:
        self.assertFalse((REPO_ROOT / ".github" / "workflows" / "release-version.yml").exists())
        self.assertFalse((REPO_ROOT / "scripts" / "release_version.py").exists())


if __name__ == "__main__":
    unittest.main()
