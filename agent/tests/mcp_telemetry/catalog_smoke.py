"""Exercise the packaged simulator catalog through the pinned MCP client.

No AWS or OpenAI access. The only peer is a socketpair with synthetic acks,
positions and heartbeats. This checks the adapter, not vehicle dynamics.
"""

import asyncio
import os
import socket
import subprocess
import sys
import threading
import time

import httpx
from mcp import ClientSession
from mcp.client.streamable_http import streamable_http_client
from mcp.shared.exceptions import McpError
from pymavlink.dialects.v20 import ardupilotmega as mavlink

from simulator_smoke import BASE, TOOLS


def respond(host, done, errors):
    protocol = mavlink.MAVLink(None, srcSystem=1, srcComponent=1)
    mode, armed, altitude = 0, False, 0
    x, y = 1000000, 2000000
    params = {"FS_GCS_ENABLE": 5, "FENCE_RADIUS": 100, "FENCE_MARGIN": 2,
              "FENCE_ALT_MAX": 30, "FENCE_ENABLE": 0, "WPNAV_SPEED": 400}

    def send(msg):
        host.send(msg.pack(protocol))

    host.settimeout(0.05)
    try:
        while not done.is_set():
            try:
                packet = host.recv(400)
            except TimeoutError:
                send(protocol.heartbeat_encode(2, 3, 1 + 128 * armed, mode, 3))
                send(protocol.sim_state_encode(1, *([0] * 20)))
                send(protocol.home_position_encode(1000000, 2000000, 0, 0, 0, 0, [1, 0, 0, 0], 0, 0, 0))
                mm = int(altitude * 1000)
                send(protocol.global_position_int_encode(1, x, y, mm, mm, 0, 0, 0, 0))
                continue
            data = packet[8:]
            if data == b"A":
                host.send(b"G")
            elif data == b"V":
                host.send(b"V")
            elif data not in (b"K", b"X"):
                frame = protocol.decode(bytearray(data))
                kind = frame.get_type()
                if kind == "HEARTBEAT":
                    continue
                assert frame.target_system == 1 and frame.target_component == 1
                assert frame.get_srcSystem() == 255 and frame.get_srcComponent() == 190
                if kind in ("PARAM_REQUEST_READ", "PARAM_SET"):
                    if kind == "PARAM_SET":
                        assert frame.param_id == "WPNAV_SPEED"
                        params[frame.param_id] = frame.param_value
                    send(protocol.param_value_encode(frame.param_id.encode(), params[frame.param_id], 9, 6, 0))
                elif kind == "COMMAND_LONG":
                    cmd = frame.command
                    if cmd == mavlink.MAV_CMD_DO_SET_MODE:
                        mode = int(frame.param2)
                        if mode in (6, 9):
                            armed, altitude = False, 0
                    elif cmd == mavlink.MAV_CMD_COMPONENT_ARM_DISARM:
                        armed = bool(frame.param1)
                    elif cmd == mavlink.MAV_CMD_NAV_TAKEOFF:
                        altitude = frame.param7
                    elif cmd in (mavlink.MAV_CMD_GET_HOME_POSITION, mavlink.MAV_CMD_REQUEST_MESSAGE):
                        continue
                    elif cmd == mavlink.MAV_CMD_DO_MOUNT_CONTROL:
                        send(protocol.command_ack_encode(cmd, mavlink.MAV_RESULT_UNSUPPORTED))
                        continue
                    else:
                        raise AssertionError("unexpected command")
                    send(protocol.command_ack_encode(cmd, mavlink.MAV_RESULT_ACCEPTED))
                elif kind == "SET_POSITION_TARGET_GLOBAL_INT":
                    x, y, altitude = frame.lat_int, frame.lon_int, frame.alt
                else:
                    raise AssertionError("unexpected outbound message")
    except Exception as error:
        errors.append(error)


async def exercise(client, host, http, url):
    attempted = set()

    async def call(name, /, **args):
        attempted.add(name)
        result = await client.call_tool(name, args)
        assert not result.isError and result.content, name
        return result.content[0].text

    async def begin(number):
        http.headers["X-Txing-Turn"] = str(number)
        host.send(b"P" + number.to_bytes(8, "little"))
        await asyncio.sleep(0.35)

    assert {t.name for t in (await client.list_tools()).tools} == TOOLS
    await begin(1)
    assert "armed=False" in await call("get_status")
    assert "not ready" in await call("check_armable")
    assert "FENCE_ENABLE = 0" in await call("get_param", name="FENCE_ENABLE")
    await call("set_param", name="WPNAV_SPEED", value=500)
    await call("set_mode", mode="GUIDED")
    await call("arm")
    await call("disarm")
    await call("takeoff", altitude_m=2)
    await call("wait", seconds=0.2)
    await call("move", direction="north", distance_m=3)
    await call("set_altitude", altitude_m=3)
    await call("goto", latitude=0.1, longitude=0.2, altitude_m=2)
    await call("orbit", radius_m=2)
    await call("land")
    host.send(b"X")
    for number, action in enumerate(("rtl", "emergency_stop"), 2):
        await begin(number)
        await call("takeoff", altitude_m=2)
        await call(action)
        host.send(b"X")
    await begin(4)
    assert "SIMULATOR" in await call("describe_vehicle")
    assert "no camera configured" in await call("capture_camera")
    try:
        await call("point_camera", pitch_deg=0)
    except McpError:
        pass
    else:
        raise AssertionError("unsupported mount acknowledged as successful")
    assert attempted == TOOLS
    # Cancellation must invalidate the turn without waiting for the tool.
    await begin(5)
    pending = asyncio.create_task(call("wait", seconds=10))
    await asyncio.sleep(0.5)
    start = time.monotonic()
    host.send(b"X")
    try:
        await asyncio.wait_for(pending, 2)
    except McpError:
        assert time.monotonic() - start < 2
    else:
        raise AssertionError("late tool response accepted")
    # A new status-only turn must not inherit control.
    await begin(6)
    for method, params in (("tools/call", {"name": "arm", "arguments": {}}),
                           ("notifications/cancelled", {"requestId": 1})):
        stale = await http.post(url, headers={"X-Txing-Turn": "5"},
                                json={"jsonrpc": "2.0", "id": 1, "method": method, "params": params})
        assert stale.status_code == 409
    await call("get_status")
    host.send(b"X")


async def check(host):
    url = "http://127.0.0.1:8082/mcp/simulator"
    async with httpx.AsyncClient(headers=BASE, timeout=12, trust_env=False) as http:
        for _ in range(150):
            try:
                if (await http.get(url)).status_code == 405:
                    break
            except httpx.ConnectError:
                await asyncio.sleep(0.1)
        async with streamable_http_client(url, http_client=http) as (read, write, _):
            async with ClientSession(read, write) as client:
                await client.initialize()
                done, errors = threading.Event(), []
                peer = threading.Thread(target=respond, args=(host, done, errors))
                peer.start()
                try:
                    await exercise(client, host, http, url)
                finally:
                    done.set()
                    peer.join()
                    if errors:
                        raise errors[0]


if __name__ == "__main__":
    host, fd = socket.socketpair(type=socket.SOCK_DGRAM)
    env = {k: os.environ[k] for k in ("PYTHONHOME", "PYTHONPATH", "LD_LIBRARY_PATH")}
    env.update(TXING_MCP_RUN=BASE["X-Txing-Run"], TXING_MCP_FD=str(fd.fileno()))
    server = os.environ.get("TXING_TEST_SERVER", "/opt/txing/live-mcp/https_mcp.py")
    with host, fd, subprocess.Popen(
            [sys.executable, "-B", server], pass_fds=(fd.fileno(),),
            env=env) as child:
        try:
            asyncio.run(asyncio.wait_for(check(host), 75))
        finally:
            child.terminate()
            try:
                child.wait(3)
            except subprocess.TimeoutExpired:
                child.kill()
                raise
    print("19 pinned tools exercised with synthetic evidence, camera limitations and cancellation checked")
