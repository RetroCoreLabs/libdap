"""The breakpoint calls must follow the DAP rule: each request REPLACES the list.

DAP spec (libdap/spec/debugAdapterProtocol.json): SetInstructionBreakpointsRequest "Replaces all
existing instruction breakpoints ... To clear all instruction breakpoints, specify an empty
array."; SetDataBreakpointsRequest the same; SetBreakpointsRequest replaces the breakpoints of
one source. Until 2026-12-12 the tool merged new addresses into its old list, so a breakpoint
could never be removed (measured on nd100x: one address sent, two armed).
"""
import asyncio

from mcp_dap_server.tools import DAPDebugger


class FakeConnection:
    """Records every request; answers success with one verified breakpoint per entry."""

    def __init__(self):
        self.connected = True
        self.sent = []

    async def send_request(self, command, arguments=None):
        self.sent.append((command, arguments))
        if command == "dataBreakpointInfo":
            name = arguments["name"]
            return {"success": True, "body": {"dataId": "V:" + name}}
        count = len(arguments.get("breakpoints", []))
        bps = []
        for i in range(count):
            bps.append({"id": i + 1, "verified": True})
        return {"success": True, "body": {"breakpoints": bps}}


def make():
    d = DAPDebugger()
    d.conn = FakeConnection()
    return d


def last(d, command):
    for cmd, args in reversed(d.conn.sent):
        if cmd == command:
            return args
    raise AssertionError("no " + command + " request was sent")


def test_instruction_list_replaces_and_removes():
    d = make()
    asyncio.run(d.set_instruction_breakpoints(["0x74B0", "0x35BB"], ["PIL == 14", ""]))
    asyncio.run(d.set_instruction_breakpoints(["0x35BB"]))
    sent = last(d, "setInstructionBreakpoints")["breakpoints"]
    assert len(sent) == 1
    assert sent[0]["instructionReference"] == "0x35BB"
    # the condition of the old 0x74B0 entry must not survive anywhere
    assert "condition" not in sent[0]


def test_instruction_empty_list_clears():
    d = make()
    asyncio.run(d.set_instruction_breakpoints(["0x74B0"]))
    asyncio.run(d.set_instruction_breakpoints([]))
    assert last(d, "setInstructionBreakpoints")["breakpoints"] == []


def test_source_list_replaces_for_that_file_only():
    d = make()
    asyncio.run(d.set_breakpoints("a.s", [10, 20]))
    asyncio.run(d.set_breakpoints("b.s", [5]))
    asyncio.run(d.set_breakpoints("a.s", [20]))
    sent = last(d, "setBreakpoints")
    assert sent["source"]["path"] == "a.s"
    assert len(sent["breakpoints"]) == 1
    assert sent["breakpoints"][0]["line"] == 20
    assert len(d._source_breakpoints["b.s"]) == 1


def test_data_empty_list_clears():
    d = make()
    asyncio.run(d.set_data_breakpoints(["0x1000"]))
    result = asyncio.run(d.set_data_breakpoints([]))
    assert "error" not in result
    assert last(d, "setDataBreakpoints")["breakpoints"] == []
