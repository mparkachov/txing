"""Full pinned MCP catalog for the virtual quad during Office turns."""

import asyncio
import json
import math
import socket
import time

from jsonschema import validate
from mavlink_mcp.backends.ardupilot import MavlinkBackend, mavutil
from mavlink_mcp.config import Settings
from mavlink_mcp.safety import param_block, param_name_error
from mavlink_mcp.server import build_server
from starlette.requests import Request
from starlette.responses import JSONResponse, Response

# Only calls that never need an uplink can execute without a control lease.
PASSIVE = {"get_status", "check_armable", "capture_camera", "mavlink://telemetry"}
READS = PASSIVE | {"describe_vehicle", "get_param", "mavlink://vehicle"}


def unique(pairs):
    result = dict(pairs)
    if len(result) != len(pairs):
        raise ValueError("duplicate key")
    return result


def canonical(value):
    return json.dumps(value, sort_keys=True, allow_nan=False, separators=(",", ":"))


class Channel(mavutil.mavfile):
    """The owner thread reads telemetry on a private queue and writes to the lease gate."""

    def __init__(self, bridge):
        self.bridge = bridge
        super().__init__(bridge.reader.fileno(), "isolated", source_system=255, source_component=190)
        self.target_system = self.target_component = 1

    def recv(self, n=None):
        try:
            return self.bridge.reader.recv(300)
        except BlockingIOError:
            return b""

    def write(self, data):
        if not self.bridge.active() or not self.bridge.granted.is_set() or not self.bridge.writing:
            raise ConnectionError("MCP authority unavailable")
        return self.bridge.send(data)

    def close(self):
        self.bridge.reader.close()


class Backend(MavlinkBackend):
    def __init__(self, bridge):
        super().__init__(link_timeout_s=2.5, configure_vehicle=False)
        self.bridge = bridge
        self.checked = False

    def _open(self, uri, timeout_s):
        return Channel(self.bridge), None

    def _do_get_param(self, *args, **kwargs):
        value = super()._do_get_param(*args, **kwargs)
        if value is None or not math.isfinite(value):
            raise ValueError("parameter unavailable")
        return value

    def prepare(self, name):
        if self.link_error() or not self.wait_simulator() or self._vehicle_type != 2 or self._autopilot != 3:
            raise ConnectionError("SITL unavailable")
        if name in READS or self.checked:
            return
        # The pinned backend normally changes the fence and GCS failsafe on
        # connect. Read the actual settings under authority and preserve both.
        if self.get_param("FS_GCS_ENABLE") != 5:
            raise ValueError("unexpected failsafe")
        self._call(self._do_load_fence, timeout=25)
        end = time.monotonic() + 3
        while self._home_lat is None and time.monotonic() < end:
            time.sleep(0.05)
        fence = self._fence
        if (self._home_lat is None or not fence.usable() or fence.margin_m < 0 or
                min(fence.radius_m, fence.alt_max_m) <= max(1, fence.margin_m) or self.configured_params):
            raise ValueError("fence unavailable")
        self.checked = True

    def verify(self, name, args):
        if name == "set_param":
            observed = self.get_param(args["name"])
            if not math.isclose(observed, args["value"], rel_tol=1e-6):
                raise ValueError("parameter readback mismatch")
        elif name in ("arm", "disarm"):
            end = time.monotonic() + 3
            while self.bridge.active() and time.monotonic() < end:
                if self.get_telemetry().armed is (name == "arm"):
                    return
                time.sleep(0.05)
            raise ValueError("armed state unverified")


def simulator_server(backend):
    return build_server(Settings(backend="ardupilot", conn="isolated", enable_actuation=True,
                                 link_timeout_s=2.5, connect_timeout_s=3),
                        backend=backend, isolated_tools=True)


class Turn:
    """A fresh parser, backend and duplicate cache for one Office turn."""

    def __init__(self, host, generation, held):
        self.host, self.generation = host, generation
        self.header = str(int.from_bytes(generation, "little")).encode("ascii")
        self.call_count = 0
        self.reader, self.feed = socket.socketpair(type=socket.SOCK_DGRAM)
        self.reader.setblocking(False)
        self.feed.setblocking(False)
        self.backend = Backend(self)
        self.server = simulator_server(self.backend)
        # Drain the live feed immediately, including while Astra is deciding
        # which tool to call. Connecting this backend is receive-only.
        self.link = asyncio.create_task(asyncio.to_thread(self.backend.connect, "isolated", 3))
        self.granted = asyncio.Event()
        if held:
            self.granted.set()
        self.confirmed = asyncio.Event()
        self.ended = asyncio.Event()
        self.deadline = time.monotonic() + 60
        self.writing = self.busy = False
        self.seen = {}
        self.status_generation = 0

    def active(self):
        return not self.ended.is_set() and time.monotonic() < self.deadline

    def send(self, data):
        return self.host.send(self.generation + data)

    def stop(self, release=True):
        if self.ended.is_set():
            return
        self.ended.set()
        self.writing = False
        if release:
            try:
                self.send(b"X")
            except OSError:
                pass
        self.backend._stop.set()
        self.feed.close()
        asyncio.create_task(self.cleanup())

    async def cleanup(self):
        await asyncio.gather(self.link, return_exceptions=True)
        await asyncio.to_thread(self.backend.disconnect)
        self.reader.close()

    async def execute(self, params):
        name = params.get("name") or params["uri"]
        if not (await asyncio.shield(self.link)).ok or not self.active():
            raise ConnectionError("heartbeat unavailable")
        if not await asyncio.to_thread(self.backend.wait_simulator) or not self.active():
            raise ConnectionError("SITL unavailable")
        self.writing = name not in PASSIVE
        if self.writing and not self.granted.is_set():
            self.send(b"A")
            await asyncio.wait_for(self.granted.wait(), 4)
        await asyncio.to_thread(self.backend.prepare, name)
        if not self.active():
            raise ConnectionError()
        if "uri" in params:
            values = await self.server.read_resource(name)
            texts = [v.content for v in values]
            result = {"contents": [{"uri": name, "text": text} for text in texts]}
        else:
            args = params["arguments"]
            values = await self.server.call_tool(name, args)
            structured = None
            if isinstance(values, tuple):
                values, structured = values
            texts = [v.text for v in values]
            result = {"content": [{"type": "text", "text": text} for text in texts], "isError": False}
            if structured is not None:
                result["structuredContent"] = structured
        if not texts or any(t.lower().startswith(("error:", "failed:", "blocked:")) for t in texts):
            raise ValueError("tool unavailable")
        if name in ("set_param", "arm", "disarm"):
            await asyncio.to_thread(self.backend.verify, name, args)
        self.writing = False
        # Drain the private uplink and recheck authority before returning evidence.
        self.confirmed.clear()
        self.send(b"V")
        await asyncio.wait_for(self.confirmed.wait(), 1)
        return result

    async def run_call(self, params, receive):
        work = asyncio.create_task(self.execute(params))
        disconnected = asyncio.create_task(receive())
        revoked = asyncio.create_task(self.ended.wait())
        try:
            while self.active():
                done, _ = await asyncio.wait((work, disconnected, revoked), timeout=0.25,
                                             return_when=asyncio.FIRST_COMPLETED)
                if disconnected in done or revoked in done or not self.active():
                    break
                if work in done:
                    return work.result()
            raise ConnectionError()
        except BaseException:
            self.stop()
            raise
        finally:
            for task in (work, disconnected, revoked):
                task.cancel()
            self.busy = self.writing = False


class SimulatorTurns:
    """One listener per isolated assignment. The host opens and ends Office turns."""

    def __init__(self, fd):
        self.host = socket.socket(fileno=fd)
        self.host.setblocking(False)
        self.turn = None
        self.idle = None
        # Discovery never opens a vehicle link.
        self.catalog = simulator_server(MavlinkBackend(configure_vehicle=False))

    def stop(self):
        if self.turn:
            self.turn.stop(False)
        self.turn = self.idle = None

    async def keepalive(self):
        while True:
            await asyncio.sleep(0.25)
            turn = self.turn
            if turn and turn.active() and turn.granted.is_set():
                turn.send(b"K")
            elif self.idle:
                self.host.send(self.idle + b"K")

    async def listen(self):
        loop = asyncio.get_running_loop()
        heartbeat = asyncio.create_task(self.keepalive())
        try:
            while True:
                data = await loop.sock_recv(self.host, 512)
                if len(data) == 9 and data[:1] in (b"P", b"H"):
                    self.stop()
                    self.turn = Turn(self.host, data[1:], data[:1] == b"H")
                elif data == b"X":
                    self.stop()
                elif self.turn is not None:
                    if data == b"D":
                        generation = self.turn.generation
                        self.stop()
                        self.idle = generation
                    elif data == b"G":
                        self.turn.granted.set()
                    elif data == b"V":
                        self.turn.confirmed.set()
                    elif data.startswith(b"\xfd") and self.turn.active():
                        try:
                            self.turn.feed.send(data)
                        except BlockingIOError:
                            self.turn.stop()
        finally:
            self.stop()
            heartbeat.cancel()
            self.host.close()

    async def request(self, scope, receive, send, passive, turns):
        turn = self.turn
        number = None
        try:
            body = bytearray()
            async with asyncio.timeout(3):
                async for part in Request(scope, receive).stream():
                    body.extend(part)
                    if len(body) > 16384:
                        return await Response(status_code=413)(scope, receive, send)
            rpc = json.loads(body, object_pairs_hook=unique)
            if rpc.get("jsonrpc") != "2.0":
                raise ValueError()
            method, number, params = rpc.get("method"), rpc.get("id"), rpc.get("params", {})
            if method in ("initialize", "notifications/initialized", "ping"):
                # Reuse the same stateless SDK protocol negotiation on both paths.
                async def replay():
                    return {"type": "http.request", "body": bytes(body), "more_body": False}
                return await passive(dict(scope, path="/mcp"), replay, send)
            # A previous delegation can outlive its Office request, even on
            # the same Live session. Never borrow a later turn's authority.
            if method in ("tools/call", "resources/read", "notifications/cancelled"):
                if not turn or turn is not self.turn or not turn.active() or turns != [turn.header]:
                    return await Response(status_code=409)(scope, receive, send)
            if method == "notifications/cancelled":
                if turn.busy and params.get("requestId") == turn.current:
                    turn.stop()
                return await Response(status_code=202)(scope, receive, send)
            if type(number) not in (str, int) or not isinstance(params, dict):
                raise ValueError()
            if method in ("tools/list", "resources/list"):
                items = (await self.catalog.list_tools() if method == "tools/list"
                         else await self.catalog.list_resources())
                result = {method.split("/")[0]: [v.model_dump(mode="json", by_alias=True, exclude_none=True)
                                                  for v in items]}
            elif method in ("tools/call", "resources/read"):
                if turn.busy:
                    return await Response(status_code=409)(scope, receive, send)
                result = await self.dispatch(turn, method, params, number, receive)
            else:
                return await Response(status_code=400)(scope, receive, send)
            response = JSONResponse({"jsonrpc": "2.0", "id": number, "result": result})
        except Exception:
            # Do not log request data, credentials, tool payloads or exceptions.
            response = JSONResponse({"jsonrpc": "2.0", "id": number if type(number) in (str, int) else None,
                                     "error": {"code": -32000, "message": "Simulator tool unavailable"}})
        await response(scope, receive, send)

    async def dispatch(self, turn, method, params, number, receive):
        if method == "tools/call":
            name, args = params["name"], params.get("arguments", {})
            tools = {item.name: item for item in await self.catalog.list_tools()}
            validate(args, {**tools[name].inputSchema, "additionalProperties": False})
            if name in ("get_param", "set_param"):
                key = args["name"].strip().upper()
                if param_name_error(key) or (name == "set_param" and
                        (param_block(key, args["value"]) or key.startswith(("MAV_", "SYSID_", "LAND_", "SIM_")))):
                    raise ValueError()
                args["name"] = key
            params = {"name": name, "arguments": args}
        else:
            name = params["uri"]
            if name not in ("mavlink://telemetry", "mavlink://vehicle"):
                raise ValueError()
            params = {"uri": name}
        if (turn is not self.turn or not turn.active() or turn.busy or
                turn.call_count >= 16):
            raise ValueError()
        # A stateless client can reuse a JSON-RPC ID after a tool changes
        # the observed state. Only get_status may sample again in that case.
        # Identical actions remain blocked for the entire turn, even with new IDs.
        key = canonical([number if name in READS else None, params])
        generation = turn.status_generation if name == "get_status" else 0
        if turn.seen.get(key) == generation:
            raise ValueError()
        turn.seen[key] = generation
        turn.busy = True
        turn.current = number
        turn.call_count += 1
        result = await turn.run_call(params, receive)
        if method == "tools/call" and name != "get_status":
            turn.status_generation += 1
        return result
