"""Exercise the passive simulator container with only synthetic MAVLink."""

import asyncio
import io
import socket

from mcp import ClientSession, StdioServerParameters
from mcp.client.stdio import stdio_client
from pymavlink.dialects.v20 import ardupilotmega as mavlink


async def check_status():
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as reserve:
        reserve.bind(("127.0.0.1", 0))
        port = reserve.getsockname()[1]
    endpoint = ("127.0.0.1", port)
    protocol = mavlink.MAVLink(io.BytesIO(), srcSystem=1, srcComponent=1)
    packet = protocol.heartbeat_encode(
        mavlink.MAV_TYPE_QUADROTOR,
        mavlink.MAV_AUTOPILOT_ARDUPILOTMEGA,
        mavlink.MAV_MODE_FLAG_CUSTOM_MODE_ENABLED,
        0,
        mavlink.MAV_STATE_STANDBY,
    ).pack(protocol)

    async def feed(sock):
        while True:
            sock.sendto(packet, endpoint)
            await asyncio.sleep(0.1)

    server = StdioServerParameters(
        command="mavlink-mcp",
        args=["--transport", "stdio", "--backend", "ardupilot", "--conn", f"udpin:127.0.0.1:{port}"],
    )
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sender:
        sender.bind(("127.0.0.1", 0))
        sender.setblocking(False)
        async with stdio_client(server) as (receive, send):
            async with ClientSession(receive, send) as session:
                await session.initialize()
                heartbeat = asyncio.create_task(feed(sender))
                try:
                    result = await asyncio.wait_for(session.call_tool("get_status", {}), timeout=5)
                    assert not result.isError
                    assert len(result.content) == 1 and result.content[0].type == "text"
                    text = result.content[0].text
                    assert "mode=STABILIZE" in text and "armed=False" in text
                    await asyncio.sleep(1)
                    try:
                        sender.recvfrom(1024)
                    except BlockingIOError:
                        pass
                    else:
                        raise AssertionError("the passive backend sent a MAVLink datagram")
                finally:
                    heartbeat.cancel()
                    await asyncio.gather(heartbeat, return_exceptions=True)
    print("get_status used the synthetic heartbeat without sending MAVLink")


if __name__ == "__main__":
    asyncio.run(asyncio.wait_for(check_status(), timeout=12))
