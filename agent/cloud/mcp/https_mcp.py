"""Assignment-scoped Streamable HTTP behind AWS MicroVM authenticated ingress."""

import asyncio
import os
import re

import uvicorn
from mavlink_mcp.config import Settings
from mavlink_mcp.server import build_server


def application(binding):
    if not re.fullmatch(r"[a-zA-Z0-9._:-]{1,128}\.[a-f0-9]{32}", binding):
        raise ValueError("invalid MCP assignment")
    expected = binding.encode("ascii")
    # AWS authenticates the VM and port and terminates TLS. The default
    # endpoint exposes the passive catalog independently of the turn bridge.
    server = build_server(Settings(backend="ardupilot", conn="udpin:127.0.0.1:14550",
                                   link_timeout_s=2.5, connect_timeout_s=3))
    server.settings.stateless_http = True
    server.settings.json_response = True
    mcp = server.streamable_http_app()
    simulator = None
    if "TXING_MCP_FD" in os.environ:
        from simulator import SimulatorTurns
        simulator = SimulatorTurns(int(os.environ["TXING_MCP_FD"]))

    async def ingress(scope, receive, send):
        if scope["type"] == "lifespan":
            if simulator is None:
                return await mcp(scope, receive, send)
            listener = asyncio.create_task(simulator.listen())
            try:
                return await mcp(scope, receive, send)
            finally:
                simulator.stop()
                listener.cancel()
                await asyncio.gather(listener, return_exceptions=True)
        headers = scope["headers"]
        full = simulator is not None and scope["path"] == "/mcp/simulator"
        if (scope["path"] != "/mcp" and not full) or scope["query_string"]:
            code = 404
        elif scope["method"] != "POST":
            code = 405
        elif [v for k, v in headers if k == b"x-txing-run"] != [expected] or any(k == b"origin" for k, _ in headers):
            code = 403
        else:
            # Expose only MCP protocol headers to FastMCP. Its loopback host
            # check stays enabled behind this ingress adapter.
            forwarded = [(k, v) for k, v in headers if k in (
                b"accept", b"content-type", b"content-length", b"mcp-protocol-version", b"mcp-session-id")]
            forwarded.append((b"host", b"127.0.0.1:8082"))
            if full:
                turns = [v for k, v in headers if k == b"x-txing-turn"]
                return await simulator.request(dict(scope, headers=forwarded), receive, send, mcp, turns)
            return await mcp(dict(scope, headers=forwarded), receive, send)
        await send({"type": "http.response.start", "status": code, "headers": []})
        await send({"type": "http.response.body", "body": b""})

    return ingress


if __name__ == "__main__":
    uvicorn.run(application(os.environ["TXING_MCP_RUN"]), host="0.0.0.0", port=8082,
                ws="none", proxy_headers=False, access_log=False, log_level="critical",
                timeout_graceful_shutdown=0)
