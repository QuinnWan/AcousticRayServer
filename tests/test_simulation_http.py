"""通过真实 HTTP 服务验证任务持久化和进程重启恢复。"""

import json
import os
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path


def free_port() -> int:
    """获取一个用于本次测试的本地端口。"""
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def request(port: int, method: str, path: str, body: dict | None = None) -> tuple[int, dict]:
    """发送 JSON 请求并保留错误状态码供断言。"""
    payload = json.dumps(body).encode() if body is not None else None
    headers = {"Content-Type": "application/json"} if payload is not None else {}
    call = urllib.request.Request(
        f"http://127.0.0.1:{port}{path}", data=payload, headers=headers, method=method
    )
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    try:
        with opener.open(call, timeout=30) as response:
            return response.status, json.load(response)
    except urllib.error.HTTPError as error:
        raw = error.read()
        try:
            return error.code, json.loads(raw)
        except json.JSONDecodeError as invalid:
            raise AssertionError(
                f"Non-JSON HTTP error {error.code}: {raw[:200]!r}"
            ) from invalid


def wait_state(port: int, task_id: str, expected: str, timeout: float = 30) -> dict:
    """等待后台推演完成指定阶段。"""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        status, value = request(port, "GET", f"/api/simulations/{task_id}")
        assert status == 200
        if value["state"] == expected:
            return value
        if value["state"] == "failed":
            raise AssertionError(value)
        time.sleep(0.05)
    raise AssertionError(f"Task did not reach {expected}")


def start_server(executable: Path, port: int, runs: Path) -> subprocess.Popen:
    """在独立进程启动完整 C++ 服务。"""
    env = os.environ.copy()
    env["SIMULATION_RUN_DIR"] = str(runs)
    process = subprocess.Popen(
        [str(executable), "--port", str(port)],
        cwd=executable.parent,
        env=env,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.PIPE,
        text=True,
    )
    deadline = time.monotonic() + 15
    while time.monotonic() < deadline:
        if process.poll() is not None:
            raise AssertionError(f"Server exited: {process.stderr.read()}")
        try:
            request(port, "GET", "/api/simulations")
            return process
        except urllib.error.URLError:
            time.sleep(0.05)
    process.terminate()
    process.wait(timeout=5)
    raise AssertionError("Server did not start")


def stop_server(process: subprocess.Popen) -> None:
    """结束服务进程并等待端口释放。"""
    process.terminate()
    try:
        process.wait(timeout=10)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait(timeout=5)


def main() -> None:
    """比较服务重启续跑和命令行连续运行的事件与终态。"""
    server = Path(sys.argv[1]).resolve()
    runner = Path(sys.argv[2]).resolve()
    scenario = Path(sys.argv[3]).resolve()
    port = free_port()
    with tempfile.TemporaryDirectory(prefix="simulation-http-") as directory:
        runs = Path(directory) / "runs"
        process = start_server(server, port, runs)
        try:
            status, rejected = request(
                port, "POST", "/api/simulations", {"scenarioFile": "../first_phase.json"}
            )
            assert status == 400 and rejected["code"] == 400
            invalid_scenario = json.loads(scenario.read_text(encoding="utf-8"))
            invalid_scenario["events"][0]["type"] = "unregistered"
            status, rejected = request(
                port, "POST", "/api/simulations", {"scenario": invalid_scenario}
            )
            assert status == 400 and "Unknown scenario event type" in rejected["message"]
            status, created = request(
                port, "POST", "/api/simulations", {"scenarioFile": scenario.name}
            )
            assert status == 201 and created["state"] == "created"
            task_id = created["id"]
            status, _ = request(
                port, "POST", f"/api/simulations/{task_id}/run", {"untilUs": 1000000}
            )
            assert status == 202
            first = wait_state(port, task_id, "paused")
            assert first["nowUs"] == 1000000 and first["eventCount"] > 0
            status, extra = request(
                port, "POST", "/api/simulations", {"scenarioFile": scenario.name}
            )
            assert status == 201
            extra_id = extra["id"]
            status, stepped = request(port, "POST", f"/api/simulations/{extra_id}/step")
            assert status == 200 and stepped["state"] == "paused"
            assert stepped["eventCount"] > 0
            status, stopped = request(port, "POST", f"/api/simulations/{extra_id}/stop")
            assert status == 202 and stopped["state"] == "stopped"
            status, conflict = request(
                port, "POST", f"/api/simulations/{extra_id}/run", {"untilUs": 2000000}
            )
            assert status == 409 and conflict["code"] == 409
        finally:
            stop_server(process)

        process = start_server(server, port, runs)
        try:
            status, restored = request(port, "GET", f"/api/simulations/{task_id}")
            assert status == 200 and restored["state"] == "paused"
            assert restored["nowUs"] == first["nowUs"]
            status, _ = request(
                port, "POST", f"/api/simulations/{task_id}/run", {"untilUs": 2000000}
            )
            assert status == 202
            finished = wait_state(port, task_id, "completed")
            assert finished["eventCount"] >= first["eventCount"]
            status, page = request(
                port, "GET", f"/api/simulations/{task_id}/events?cursor=0&limit=100"
            )
            assert status == 200 and page["nextCursor"] == finished["eventCount"]
            assert page["total"] == finished["eventCount"]
            status, empty = request(
                port,
                "GET",
                f"/api/simulations/{task_id}/events?cursor={page['nextCursor']}",
            )
            assert status == 200 and empty["events"] == []
            status, listing = request(port, "GET", "/api/simulations")
            assert status == 200 and any(item["id"] == task_id for item in listing["tasks"])

            baseline = subprocess.run(
                [str(runner), str(scenario)], text=True, capture_output=True, check=True
            ).stdout.splitlines()
            expected = [line for line in baseline if line.count(",") == 3]
            actual = [
                f"{event['atUs']},{event['sequence']},{event['type']},{event['entity']}"
                for event in page["events"]
            ]
            assert actual == expected
            assert finished["entities"][0]["mode"] == "survey"
            assert finished["nowUs"] == 2000000

            # 同一时刻的声学事件使推进持续数秒；中断须停在完整事件边界。
            slow_scenario = json.loads(scenario.read_text(encoding="utf-8"))
            slow_scenario["durationUs"] = 1000000
            acoustic = next(event for event in slow_scenario["events"]
                            if event["type"] == "observe_acoustic")
            slow_scenario["events"] = [dict(acoustic) for _ in range(160)]
            for action, terminal in (("pause", "paused"), ("stop", "stopped")):
                status, item = request(
                    port, "POST", "/api/simulations", {"scenario": slow_scenario}
                )
                assert status == 201
                slow_id = item["id"]
                status, _ = request(
                    port, "POST", f"/api/simulations/{slow_id}/run",
                    {"untilUs": 1000000},
                )
                assert status == 202
                started = time.monotonic()
                status, running = request(port, "GET", f"/api/simulations/{slow_id}")
                status_list, listing = request(port, "GET", "/api/simulations")
                status_control, _ = request(
                    port, "POST", f"/api/simulations/{slow_id}/{action}"
                )
                latency = time.monotonic() - started
                assert status == 200 and running["state"] == "running"
                assert status_list == 200 and any(
                    task["id"] == slow_id for task in listing["tasks"]
                )
                assert status_control == 202 and latency < 1.0, (action, latency)
                terminal_started = time.monotonic()
                interrupted = wait_state(port, slow_id, terminal)
                assert time.monotonic() - terminal_started < 2.0
                assert interrupted["eventCount"] < 160, interrupted
                status, prefix = request(
                    port, "GET", f"/api/simulations/{slow_id}/events?limit=1000"
                )
                assert status == 200 and prefix["total"] == interrupted["eventCount"]
                assert len(prefix["events"]) == interrupted["eventCount"]
                if action == "pause":
                    slow_pause_id = slow_id
                    slow_pause_count = interrupted["eventCount"]
                else:
                    slow_stop_id = slow_id
                    slow_stop_count = interrupted["eventCount"]

            long_scenario = json.loads(scenario.read_text(encoding="utf-8"))
            long_scenario["durationUs"] = 1000000000000
            long_ids = []
            for _ in range(3):
                status, item = request(
                    port, "POST", "/api/simulations", {"scenario": long_scenario}
                )
                assert status == 201
                long_ids.append(item["id"])
            for task in long_ids[:2]:
                status, _ = request(
                    port,
                    "POST",
                    f"/api/simulations/{task}/run",
                    {"untilUs": 1000000000000},
                )
                assert status == 202
            status, capacity = request(
                port,
                "POST",
                f"/api/simulations/{long_ids[2]}/run",
                {"untilUs": 1000000000000},
            )
            assert status == 503 and capacity["code"] == 503
            for task in long_ids[:2]:
                status, _ = request(port, "POST", f"/api/simulations/{task}/pause")
                assert status == 202
                paused = wait_state(port, task, "paused")
                assert paused["nowUs"] < 1000000000000
            status, _ = request(port, "POST", f"/api/simulations/{long_ids[2]}/run",
                                {"untilUs": 0})
            assert status == 202
            wait_state(port, long_ids[2], "paused")
            status, _ = request(
                port, "POST", f"/api/simulations/{long_ids[2]}/run",
                {"untilUs": 1000000000000},
            )
            assert status == 202
        finally:
            stop_server(process)

        process = start_server(server, port, runs)
        try:
            status, resumed_stop = request(
                port, "GET", f"/api/simulations/{slow_stop_id}"
            )
            assert status == 200 and resumed_stop["state"] == "stopped"
            assert resumed_stop["eventCount"] == slow_stop_count
            status, resumed_slow = request(
                port, "GET", f"/api/simulations/{slow_pause_id}"
            )
            assert status == 200 and resumed_slow["state"] == "paused"
            assert resumed_slow["eventCount"] == slow_pause_count
            status, _ = request(
                port, "POST", f"/api/simulations/{slow_pause_id}/run",
                {"untilUs": 1000000},
            )
            assert status == 202
            completed_slow = wait_state(port, slow_pause_id, "completed")
            status, slow_page = request(
                port, "GET", f"/api/simulations/{slow_pause_id}/events?limit=1000"
            )
            assert status == 200 and slow_page["total"] == completed_slow["eventCount"]
            slow_file = Path(directory) / "slow_scenario.json"
            slow_file.write_text(json.dumps(slow_scenario), encoding="utf-8")
            baseline_slow = subprocess.run(
                [str(runner), str(slow_file)], text=True, capture_output=True, check=True
            ).stdout.splitlines()
            expected_slow = [line for line in baseline_slow if line.count(",") == 3]
            actual_slow = [
                f"{event['atUs']},{event['sequence']},{event['type']},{event['entity']}"
                for event in slow_page["events"]
            ]
            assert actual_slow == expected_slow
            interrupted = wait_state(port, long_ids[2], "paused")
            assert interrupted["nowUs"] < 1000000000000
            target = interrupted["nowUs"] + 1000000
            status, _ = request(
                port, "POST", f"/api/simulations/{long_ids[2]}/run",
                {"untilUs": target},
            )
            assert status == 202
            continued = wait_state(port, long_ids[2], "paused")
            assert continued["nowUs"] == target
        finally:
            stop_server(process)


if __name__ == "__main__":
    main()
