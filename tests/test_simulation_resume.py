"""验证独立进程恢复、事件顺序及检查点身份校验。"""

import json
import subprocess
import sys
import tempfile
from pathlib import Path


def run(runner: Path, scenario: Path, *arguments: str) -> list[str]:
    """运行一个独立推演进程并返回非空输出行。"""
    result = subprocess.run(
        [str(runner), str(scenario), *arguments],
        text=True,
        capture_output=True,
        check=True,
    )
    return [line for line in result.stdout.splitlines() if line]


def split_output(lines: list[str]) -> tuple[list[str], list[str]]:
    """区分事件记录和终态摘要。"""
    events = [line for line in lines if "," in line]
    summary = [line for line in lines if "," not in line]
    return events, summary


def main() -> None:
    """比较连续运行与跨进程恢复的完整结果。"""
    runner = Path(sys.argv[1]).resolve()
    scenario = Path(sys.argv[2]).resolve()
    with tempfile.TemporaryDirectory(prefix="simulation-resume-") as directory:
        checkpoint = Path(directory) / "run.chk"
        full_events, full_summary = split_output(run(runner, scenario))
        first_events, _ = split_output(
            run(
                runner,
                scenario,
                "--checkpoint",
                str(checkpoint),
                "--until-us",
                "1000000",
                "--checkpoint-every-us",
                "500000",
            )
        )
        last_events, last_summary = split_output(
            run(runner, scenario, "--resume", str(checkpoint))
        )
        assert first_events + last_events == full_events
        assert last_summary == full_summary

        changed = Path(directory) / "changed.json"
        document = json.loads(scenario.read_text(encoding="utf-8"))
        document["seed"] += 1
        changed.write_text(json.dumps(document), encoding="utf-8")
        rejected = subprocess.run(
            [str(runner), str(changed), "--resume", str(checkpoint)],
            text=True,
            capture_output=True,
        )
        assert rejected.returncode != 0
        assert "identity mismatch" in rejected.stderr

        contents = bytearray(checkpoint.read_bytes())
        contents[-1] ^= 1
        checkpoint.write_bytes(contents)
        corrupted = subprocess.run(
            [str(runner), str(scenario), "--resume", str(checkpoint)],
            text=True,
            capture_output=True,
        )
        assert corrupted.returncode != 0
        assert "integrity check failed" in corrupted.stderr


if __name__ == "__main__":
    main()
