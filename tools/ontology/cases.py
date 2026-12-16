"""Run one competency case in a fresh process with a wall-clock limit."""

from dataclasses import dataclass
import json
import subprocess
import sys

from paths import REPO, TOOLS


@dataclass(frozen=True)
class Result:
    passed: bool
    text: str


def run(path, timeout=20):
    path = (REPO / path).resolve()
    if not path.is_relative_to(REPO) or path.suffix != ".ttl" or not path.is_file():
        return Result(False, f"ERROR {path}: expected a local Turtle case inside the repository")
    try:
        job = subprocess.run(
            [sys.executable, "-m", "competency", str(path)], cwd=TOOLS, timeout=timeout,
            capture_output=True, text=True,
        )
    except subprocess.TimeoutExpired:
        return Result(False, f"TIMEOUT {path} after {timeout}s. No verdict.")
    if job.returncode:
        reason = job.stderr.strip() or f"worker exited {job.returncode}"
        return Result(False, f"ERROR {path}: {reason}. No verdict.")
    try:
        passed, report = json.loads(job.stdout)
        if type(passed) is not bool or not isinstance(report, str) or not report.strip():
            raise ValueError
    except (ValueError, TypeError):
        return Result(False, f"ERROR {path}: incomplete worker response. No verdict.")
    status = "PASS" if passed else "FAIL"
    return Result(passed, f"{status} {path.relative_to(REPO)}\n{report}")


if __name__ == "__main__":
    result = run(sys.argv[1])
    print(result.text)
    sys.exit(0 if result.passed else 1)
