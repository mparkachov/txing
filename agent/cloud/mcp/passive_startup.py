"""Keep the pinned simulator backend's read-only startup receive-only."""

from importlib.metadata import distribution
import sys


package = distribution("mavlink-mcp")
if package.version != "0.1.4":
    raise SystemExit("Passive patch requires mavlink-mcp 0.1.4")

backend = package.locate_file("mavlink_mcp/backends/ardupilot.py")
source = backend.read_text()
edits = (
    (
        "        try:\n            self._submit(self._do_request_streams).result(timeout=5)\n",
        '        if not self._configure:\n'
        '            return CommandResult.success("connected", uri=uri)\n'
        "        try:\n            self._submit(self._do_request_streams).result(timeout=5)\n",
    ),
    (
        "        self._vehicle_type = heartbeat.type\n        self._connected.set()\n",
        "        self._vehicle_type = heartbeat.type\n"
        "        if not self._configure:\n            self._update_telemetry(heartbeat)\n"
        "        self._connected.set()\n",
    ),
    (
        "                if not self._link_down:\n",
        "                if self._configure and not self._link_down:\n",
    ),
)
for original, replacement in edits:
    if source.count(original) != 1:
        raise SystemExit("The pinned MAVLink backend does not match the passive startup patch")
    source = source.replace(original, replacement, 1)
backend.write_text(source)

if sys.argv[1:] == ["--status-only"]:
    server = package.locate_file("mavlink_mcp/server.py")
    source = server.read_text()
    first_other_tool = "    @mcp.tool(annotations=_READ_ONLY)\n    @guarded\n    async def check_armable()"
    if source.count(first_other_tool) != 1:
        raise SystemExit("The pinned MAVLink server does not match the status-only patch")
    build = "def build_server(settings: Settings, backend: Optional[RobotBackend] = None) -> FastMCP:\n"
    if source.count(build) != 1:
        raise SystemExit("The pinned MAVLink server has an unexpected factory")
    # Keep upstream definitions intact. The CLI and the provider-facing factory
    # still stop after get_status. Only the isolated adapter supplies a backend.
    source = source.replace(first_other_tool, "    if not isolated_tools:\n        return mcp\n\n" + first_other_tool)
    factory = build.replace(") -> FastMCP", ", *, isolated_tools: bool = False) -> FastMCP")
    server.write_text(source.replace(build, factory +
        '    if isolated_tools:\n'
        '        if getattr(backend, "_configure", True) or settings.allow_real_vehicle or settings.allow_unsafe_params:\n'
        '            raise ValueError("Simulator backend and safety checks required")\n'
        '    elif settings.enable_actuation:\n'
        '        raise ValueError("The hosted MCP server is receive-only")\n', 1))
