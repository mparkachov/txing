"""Check the exact packaged HTTP child without AWS or provider access."""

import os
import socket
import subprocess
import sys
import time
import threading

import httpx
from pymavlink.dialects.v20 import ardupilotmega as mavlink


def check(client, sender, vehicle, mode):
    headers = {"Accept": "application/json, text/event-stream", "X-Txing-Run": "synthetic.11111111111111111111111111111111"}
    for _ in range(100):
        try:
            assert client.get("/mcp").status_code == 405
            break
        except httpx.ConnectError:
            time.sleep(0.1)
    else:
        raise AssertionError("MCP listener unavailable")
    for route in ("/mcp/simulator", "/status", "/qualify-live", "/run", "/mcp?run=synthetic.11111111111111111111111111111111"):
        assert client.post(route, headers=headers).status_code == 404
    assert client.post("/mcp").status_code == 403
    for extra in ({"X-Txing-Run": "synthetic.22222222222222222222222222222222"}, {"Origin": "https://example.org"}):
        assert client.post("/mcp", headers=headers | extra).status_code == 403

    def rpc(method, params, notification=False):
        data = {"jsonrpc": "2.0", "method": method, "params": params}
        if not notification:
            data["id"] = 1
        response = client.post("/mcp", json=data, headers=headers)
        if notification:
            assert response.status_code == 202
            return
        assert response.status_code == 200
        return response.json()

    init = rpc("initialize", {"protocolVersion": "2025-06-18", "capabilities": {},
                              "clientInfo": {"name": "smoke", "version": "1"}})
    headers["MCP-Protocol-Version"] = init["result"]["protocolVersion"]
    rpc("notifications/initialized", {}, True)
    listing = rpc("tools/list", {})["result"]
    assert [t["name"] for t in listing["tools"]] == ["get_status"] and not listing.get("nextCursor")
    rejected = rpc("tools/call", {"name": "check_armable", "arguments": {}})
    assert rejected.get("error") or rejected["result"]["isError"]
    protocol = mavlink.MAVLink(None, srcSystem=1, srcComponent=1)
    packet = protocol.heartbeat_encode(vehicle, mavlink.MAV_AUTOPILOT_ARDUPILOTMEGA,
                                       mavlink.MAV_MODE_FLAG_CUSTOM_MODE_ENABLED, 0,
                                       mavlink.MAV_STATE_STANDBY).pack(protocol)
    done = threading.Event()

    def feed():
        while not done.wait(0.1):
            sender.sendto(packet, ("127.0.0.1", 14550))

    thread = threading.Thread(target=feed)
    thread.start()
    try:
        for _ in range(2):
            result = rpc("tools/call", {"name": "get_status", "arguments": {}})["result"]
            text = result["content"][0]["text"]
            assert not result.get("isError") and f"mode={mode}" in text and "armed=False" in text
        sender.settimeout(1)
        try:
            sender.recvfrom(1024)
        except TimeoutError:
            pass
        else:
            raise AssertionError("unexpected outbound MAVLink")
    finally:
        done.set()
        thread.join()


def run(vehicle, mode):
    env = {k: os.environ[k] for k in ("PYTHONHOME", "PYTHONPATH", "LD_LIBRARY_PATH")}
    server = os.environ.get("TXING_TEST_SERVER", "/opt/txing/live-mcp/https_mcp.py")
    with subprocess.Popen([sys.executable, "-B", server],
                          env=env | {"TXING_MCP_RUN": "synthetic.11111111111111111111111111111111"}) as child:
        try:
            with httpx.Client(base_url="http://127.0.0.1:8082", trust_env=False) as client, \
                    socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sender:
                sender.bind(("127.0.0.1", 0))
                check(client, sender, vehicle, mode)
        finally:
            child.terminate()
            try:
                child.wait(3)
            except subprocess.TimeoutExpired:
                child.kill()
                raise


if __name__ == "__main__":
    run(mavlink.MAV_TYPE_QUADROTOR, "STABILIZE")
    run(mavlink.MAV_TYPE_GROUND_ROVER, "MANUAL")
    print("MCP HTTP assignment, discovery, rejection and passive heartbeat checks passed for both profiles")
