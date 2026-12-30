"""Packaged MCP child with a synthetic host and no connection to a vehicle."""

import os
import socket
import subprocess
import sys
import threading
import time

import httpx
from pymavlink.dialects.v20 import ardupilotmega as mavlink

TOOLS = set("""get_status check_armable describe_vehicle get_param capture_camera arm disarm
takeoff land rtl goto move set_altitude orbit wait set_mode set_param point_camera emergency_stop""".split())
BINDING = "synthetic." + "1" * 32
BASE = {"X-Txing-Run": BINDING, "Accept": "application/json, text/event-stream"}
TURN = (1).to_bytes(8, "little")
LIST = {"jsonrpc": "2.0", "id": 0, "method": "tools/list", "params": {}}
PLAN = [{"name": "get_status", "arguments": {}}, {"uri": "mavlink://telemetry"},
        {"name": "get_param", "arguments": {"name": "FENCE_ENABLE"}},
        {"name": "set_mode", "arguments": {"mode": "GUIDED"}},
        {"name": "get_status", "arguments": {}},
        {"name": "wait", "arguments": {"seconds": 5}},
        {"name": "get_status", "arguments": {}},
        {"name": "set_param", "arguments": {"name": "WPNAV_SPEED", "value": 500}},
        {"name": "capture_camera", "arguments": {}}]


def simulate(host, done, seen):
    protocol = mavlink.MAVLink(None, srcSystem=1, srcComponent=1)
    heartbeat = protocol.heartbeat_encode(2, 3, 1, 0, 3).pack(protocol)
    sim = protocol.sim_state_encode(1, *([0] * 20)).pack(protocol)
    home = protocol.home_position_encode(100, 100, 0, 0, 0, 0, [1, 0, 0, 0], 0, 0, 0).pack(protocol)
    params = {"FENCE_ENABLE": 0, "FENCE_RADIUS": 100, "FENCE_MARGIN": 2, "FENCE_ALT_MAX": 30, "FS_GCS_ENABLE": 5}
    host.settimeout(0.03)
    while not done.is_set():
        try:
            packet = host.recv(512)
        except TimeoutError:
            for data in (heartbeat, sim, home):
                host.send(data)
            continue
        assert packet[:8] == TURN
        packet = packet[8:]
        if packet == b"X":
            seen.append("ended")
            break
        if packet == b"A":
            seen.append("lease")
            host.send(b"G")
        elif packet == b"V":
            seen.append("verified")
            host.send(b"V")
        elif packet != b"K":
            frame = protocol.decode(bytearray(packet))
            assert "lease" in seen and frame.get_srcSystem() == 255 and frame.get_srcComponent() == 190
            if frame.get_type() == "HEARTBEAT":
                continue
            assert frame.target_system == 1 and frame.target_component == 1
            if frame.get_type() == "PARAM_SET":
                assert frame.param_id == "WPNAV_SPEED" and frame.param_value == 500
                seen.append("set")
                params[frame.param_id] = frame.param_value
                host.send(protocol.param_value_encode(frame.param_id.encode(), frame.param_value, 9, 6, 5).pack(protocol))
            elif frame.get_type() == "PARAM_REQUEST_READ":
                seen.append(frame.param_id)
                host.send(protocol.param_value_encode(frame.param_id.encode(), params[frame.param_id], 9, 5, 0).pack(protocol))
            else:
                assert frame.get_type() == "COMMAND_LONG"
                seen.append(frame.command)
                assert frame.command in (mavlink.MAV_CMD_GET_HOME_POSITION, mavlink.MAV_CMD_DO_SET_MODE)
                if frame.command == mavlink.MAV_CMD_DO_SET_MODE:
                    assert frame.param2 == 4
                    heartbeat = protocol.heartbeat_encode(2, 3, 1, 4, 3).pack(protocol)
                    host.send(heartbeat)


def check(client, host):
    for _ in range(150):
        try:
            if client.get("/mcp").status_code == 405:
                break
        except httpx.ConnectError:
            time.sleep(0.1)

    def post(data, headers=BASE):
        return client.post("/mcp/simulator", headers=headers, json=data)

    def call(number, entry):
        method = "resources/read" if "uri" in entry else "tools/call"
        return post({**LIST, "method": method, "id": number, "params": entry}, {**BASE, "X-Txing-Turn": "1"})

    def passive():
        listing = client.post("/mcp", headers=BASE, json=LIST)
        assert [t["name"] for t in listing.json()["result"]["tools"]] == ["get_status"]

    init = post({**LIST, "method": "initialize", "params": {"protocolVersion": "2025-06-18", "capabilities": {},
                                                          "clientInfo": {"name": "smoke", "version": "1"}}})
    assert "result" in init.json()
    assert {t["name"] for t in post(LIST).json()["result"]["tools"]} == TOOLS
    resources = post({**LIST, "method": "resources/list"}).json()["result"]["resources"]
    assert {r["uri"] for r in resources} == {"mavlink://vehicle", "mavlink://telemetry"}
    assert post(LIST, {**BASE, "X-Txing-Run": "other"}).status_code == 403
    passive()
    assert call(1, {"name": "arm", "arguments": {}}).status_code == 409
    host.send(b"P" + TURN)
    time.sleep(0.1)
    for fields in ([], ["0"], ["01"], ["1", "1"], ["2"]):
        headers = [*BASE.items(), *(("X-Txing-Turn", value) for value in fields)]
        for method, params in (("tools/call", PLAN[3]), ("resources/read", PLAN[1]),
                               ("notifications/cancelled", {"requestId": 1})):
            assert post({**LIST, "method": method, "params": params}, headers).status_code == 409
    assert "error" in call(0, {"name": "set_param", "arguments": {"name": "FS_GCS_ENABLE", "value": 0}}).json()
    seen = []
    done = threading.Event()
    thread = threading.Thread(target=simulate, args=(host, done, seen))
    thread.start()
    try:
        for index, entry in enumerate(PLAN, 1):
            if index == 3:
                assert seen == ["verified", "verified"]
            # Independent HTTP requests can reuse the same JSON-RPC ID.
            number = 1 if entry.get("name") == "get_status" else index
            response = call(number, entry)
            assert response.status_code == 200, (index, response.status_code, seen)
            assert "result" in response.json()
            if entry.get("name") == "get_status":
                expected = "STABILIZE" if index == 1 else "GUIDED"
                assert expected in response.json()["result"]["content"][0]["text"]
                assert "error" in call(number, entry).json()
            if entry.get("name") == "wait":
                assert "waited 5s" in response.json()["result"]["content"][0]["text"]
            if index == 3:
                assert "FENCE_ENABLE = 0" in response.json()["result"]["content"][0]["text"]
                assert "error" in call(3, entry).json()
        assert "no camera configured" in response.json()["result"]["content"][0]["text"].lower()
        assert seen.count("set") == 1 and seen.count("WPNAV_SPEED") == 1
        # A fresh status sample never authorizes replaying a command under a new ID.
        for action in ("set_mode", "wait", "set_param"):
            assert "error" in call("new", next(p for p in PLAN if p.get("name") == action)).json()
        # Count actual calls, including the two status ID reuses, toward the limit.
        for number in range(len(PLAN) + 1, 17):
            assert "result" in call(number, {"name": "check_armable", "arguments": {}}).json()
        assert "error" in call(17, PLAN[0]).json()
        host.send(b"X")
        time.sleep(0.05)
        assert call(len(PLAN), PLAN[-1]).status_code == 409
        assert seen.count("lease") == 1 and seen.count("FENCE_ENABLE") == 2 and seen.count("verified") == 16
        assert seen.count(mavlink.MAV_CMD_DO_SET_MODE) == 1
        passive()
    finally:
        done.set()
        thread.join()


if __name__ == "__main__":
    env = {k: os.environ[k] for k in ("PYTHONHOME", "PYTHONPATH", "LD_LIBRARY_PATH")}
    server = os.environ.get("TXING_TEST_SERVER", "/opt/txing/live-mcp/https_mcp.py")
    host, peer = socket.socketpair(type=socket.SOCK_DGRAM)
    with host, peer, subprocess.Popen(
            [sys.executable, "-B", server], pass_fds=(peer.fileno(),),
            env=env | {"TXING_MCP_RUN": BINDING, "TXING_MCP_FD": str(peer.fileno())}) as child:
        try:
            with httpx.Client(base_url="http://127.0.0.1:8082", timeout=12, trust_env=False) as client:
                check(client, host)
        finally:
            child.terminate()
            try:
                child.wait(3)
            except subprocess.TimeoutExpired:
                child.kill()
                raise
    print("Isolated catalog, Office turn scope, SITL reads, mode confirmation and release passed")
