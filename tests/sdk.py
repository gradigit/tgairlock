"""Independent MCP client interoperability on a disposable socket."""
import asyncio
import json
import tempfile
import sys
from pathlib import Path
from mcp import ClientSession, StdioServerParameters
from mcp.client.stdio import stdio_client
from e2e import child

async def run():
    binaries=Path(sys.argv[1]).resolve()
    with tempfile.TemporaryDirectory(dir="/tmp") as root:
        path=root+"/qa.sock"
        with child(binaries/"tgairlockd","--synthetic",path) as daemon:
            assert daemon.stdout.readline()=="ready\n"
            params=StdioServerParameters(command=str(binaries/"tgairlock"),args=[path])
            async with stdio_client(params) as streams, ClientSession(*streams) as session:
                init=await session.initialize()
                print(init.serverInfo.name, init.protocolVersion)
                tools=await session.list_tools()
                assert len(tools.tools)==7
                result=await session.call_tool("list_chats",{})
                assert result.structuredContent==json.loads(result.content[0].text)
                assert len(result.structuredContent["chats"])==1
                messages=await session.call_tool("get_messages",{"chat":"c1"})
                assert messages.structuredContent==json.loads(messages.content[0].text)
                assert "테스트" in messages.content[0].text
                denied=await session.call_tool("get_messages",{"chat":"c2"})
                assert denied.isError and denied.content[0].text=="Unavailable"
                print("Discovery, text, structured output and hidden-chat denial passed")

if not __debug__:
    raise RuntimeError("assertions required")
asyncio.run(asyncio.wait_for(run(),15))
