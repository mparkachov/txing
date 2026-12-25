"""Keep the pinned simulator backend's read-only startup receive-only."""

from importlib.metadata import distribution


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
