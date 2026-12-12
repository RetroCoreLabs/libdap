"""MCP tool implementations for DAP debugging."""

from __future__ import annotations

import asyncio
import base64
import json
import logging
from typing import Any

from . import types as fmt
from .dap_connection import DAPConnection

logger = logging.getLogger(__name__)


class DAPDebugger:
    """Stateful DAP debugger that persists across MCP tool calls."""

    def __init__(self) -> None:
        self.conn = DAPConnection()
        self.host: str = ""
        self.port: int = 0
        self.program: str = ""
        self.capabilities: dict[str, Any] = {}
        self.debugger_state: str = "disconnected"
        # True after launch, False after attach. Decides what disconnect does when the caller
        # does not say: a launched program is ended, an attached (already running) machine is
        # left running, as the DAP specification says for terminateDebuggee.
        self._launched: bool = False
        # Breakpoint state: source_path -> list of {line, condition?, hit_condition?, log_message?}
        self._source_breakpoints: dict[str, list[dict[str, Any]]] = {}
        # Instruction breakpoints: list of {address, condition?, hit_condition?}
        self._instruction_breakpoints: list[dict[str, Any]] = []
        # Symbol cache: fetched once from DAP, filtered locally
        self._symbol_cache: list[dict[str, Any]] | None = None
        # Watch expressions — client-side convenience evaluated via the DAP evaluate command
        self._watches: list[str] = []

    def _check_connected(self) -> None:
        if not self.conn.connected:
            raise RuntimeError("Not connected to DAP server. Use debug_connect first.")

    def _check_response(self, response: dict[str, Any]) -> dict[str, Any]:
        if not response.get("success", False):
            return fmt.format_error(response)
        return response

    # ── Session Management ──────────────────────────────────────────────

    async def connect(self, host: str = "127.0.0.1", port: int = 4711) -> dict[str, Any]:
        """Connect to DAP server and initialize."""
        if self.conn.connected:
            await self.disconnect()

        # Clear any stale breakpoint/symbol caches from a prior session
        self._source_breakpoints.clear()
        self._instruction_breakpoints.clear()
        self._symbol_cache = None
        self._watches.clear()

        self.host = host
        self.port = port

        await self.conn.connect(host, port)

        # Send initialize
        response = await self.conn.send_request("initialize", {
            "clientID": "mcp-dap-debugger",
            "clientName": "MCP DAP Debugger",
            "adapterID": "nd100x",
            "pathFormat": "path",
            "linesStartAt1": True,
            "columnsStartAt1": True,
            "supportsVariableType": True,
            "supportsVariablePaging": True,
            "supportsRunInTerminalRequest": False,
            "supportsMemoryReferences": True,
            "supportsInvalidatedEvent": True,
        })

        err = self._check_response(response)
        if "error" in err:
            return err

        self.capabilities = response.get("body", {})
        self.debugger_state = "initialized"

        # Wait for initialized event
        event = await self.conn.wait_for_event({"initialized"}, timeout=5.0)
        logger.debug("Initialized event: %s", event.get("event"))

        return fmt.format_capabilities(response)

    async def launch(
        self, program: str, stop_on_entry: bool = True,
        source_file: str | None = None, map_file: str | None = None,
        text_start: int | None = None,
    ) -> dict[str, Any]:
        """Launch a program for debugging."""
        self._check_connected()

        args: dict[str, Any] = {
            "program": program,
            "stopOnEntry": stop_on_entry,
            "noDebug": False,
        }
        if source_file:
            args["sourceFile"] = source_file
        if map_file:
            args["mapFile"] = map_file
        if text_start is not None:
            args["textStart"] = text_start

        response = await self.conn.send_request("launch", args)
        err = self._check_response(response)
        if "error" in err:
            return err

        self.program = program

        # Send configurationDone
        cfg_resp = await self.conn.send_request("configurationDone")
        self._check_response(cfg_resp)

        self._launched = True
        self.debugger_state = "running"

        # If stop_on_entry, wait for stopped event
        stopped_event = None
        if stop_on_entry:
            stopped_event = await self.conn.wait_for_event(
                {"stopped", "terminated", "exited"}, timeout=10.0
            )
            if stopped_event.get("event") == "stopped":
                self.debugger_state = "stopped"

        return fmt.format_launch_status(response, stopped_event)

    async def attach(
        self, source_file: str | None = None, map_file: str | None = None,
        stop: bool = False,
    ) -> dict[str, Any]:
        """Attach to an already-running debuggee (e.g. a live emulator).

        Unlike launch, attach does not load a program — it connects the debugger to
        a target that is already executing. After attaching it sends
        configurationDone, and (when stop=True) pauses so the target can be inspected.
        Requires debug_connect first.
        """
        self._check_connected()

        args: dict[str, Any] = {}
        if source_file:
            args["sourceFile"] = source_file
        if map_file:
            args["mapFile"] = map_file
        # Tell the target itself whether to stop. Without this the emulator uses its own default,
        # which is to pause on attach, so stop=False still froze a running machine (seen on
        # RetroCore D102, 2026-12-07). RetroCore reads "stop" (or "stopOnEntry") here.
        args["stop"] = stop

        response = await self.conn.send_request("attach", args)
        err = self._check_response(response)
        if "error" in err:
            return err

        # Send configurationDone (same handshake as launch).
        cfg_resp = await self.conn.send_request("configurationDone")
        self._check_response(cfg_resp)

        self._launched = False
        self.debugger_state = "running"

        stopped = False
        if stop:
            # Pause the running target so registers/memory can be inspected.
            try:
                await self.conn.send_request("pause", {"threadId": 1})
                ev = await self.conn.wait_for_event(
                    {"stopped", "terminated", "exited"}, timeout=10.0
                )
                if ev and ev.get("event") == "stopped":
                    self.debugger_state = "stopped"
                    stopped = True
            except Exception as exc:
                logger.debug("attach pause failed: %s", exc)

        return {"status": "attached", "stopped": stopped, "state": self.debugger_state}

    async def disconnect(self, terminate: bool | None = None) -> dict[str, Any]:
        """Disconnect from the DAP server.

        terminate None = end the program only if this session launched it. It used to default to
        True, which told an emulator we had ATTACHED to (a live RetroCore machine) to stay stopped
        after the debugger left; the user then had to type cont at its console (D102, 2026-12-07).
        """
        if terminate is None:
            terminate = self._launched
        if not self.conn.connected:
            return {"status": "already disconnected"}

        try:
            response = await self.conn.send_request("disconnect", {
                "restart": False,
                "terminateDebuggee": terminate,
            }, timeout=5.0)
        except Exception:
            pass

        await self.conn.disconnect()
        self.debugger_state = "disconnected"
        self._source_breakpoints.clear()
        self._instruction_breakpoints.clear()
        self._symbol_cache = None
        self._watches.clear()
        return {"status": "disconnected"}

    async def status(self) -> dict[str, Any]:
        """Get current debugger status."""
        result: dict[str, Any] = {
            "connected": self.conn.connected,
            "state": self.debugger_state,
            "host": self.host,
            "port": self.port,
            "program": self.program,
        }
        if self._source_breakpoints:
            result["source_breakpoints"] = {
                src: [{"line": bp["line"]} for bp in bps]
                for src, bps in self._source_breakpoints.items()
            }
        if self._instruction_breakpoints:
            result["instruction_breakpoints"] = [
                {"address": bp["address"]} for bp in self._instruction_breakpoints
            ]
        # Drain any buffered events
        events = await self.conn.drain_events() if self.conn.connected else []
        if events:
            result["pending_events"] = [
                {"event": e.get("event"), "body": e.get("body")}
                for e in events
            ]
        return result

    # ── Execution Control ───────────────────────────────────────────────

    async def _execute_and_wait(
        self, command: str, arguments: dict[str, Any] | None = None, timeout: float = 30.0
    ) -> dict[str, Any]:
        """Send an execution command and wait for stopped/terminated/exited event.

        Some DAP servers (like the mock) don't send a stopped event after
        step commands -- they just set internal state. We use a short initial
        wait, then try to query the server state if no event arrives.
        """
        self._check_connected()

        # Drain any stale events from prior commands
        await self.conn.drain_events()

        response = await self.conn.send_request(command, arguments)
        err = self._check_response(response)
        if "error" in err:
            return err

        self.debugger_state = "running"

        # Wait for stopped event. Use a shorter initial timeout for step
        # commands since some servers don't send stopped events for steps.
        is_step = command in ("next", "stepIn", "stepOut")
        initial_timeout = 2.0 if is_step else timeout

        event = await self.conn.wait_for_event(
            {"stopped", "terminated", "exited"}, timeout=initial_timeout
        )

        event_name = event.get("event", "timeout")
        if event_name == "stopped":
            self.debugger_state = "stopped"
            return fmt.format_stopped_event(event)
        elif event_name == "terminated":
            self.debugger_state = "terminated"
            return {"status": "terminated"}
        elif event_name == "exited":
            self.debugger_state = "exited"
            code = event.get("body", {}).get("exitCode")
            return {"status": "exited", "exit_code": code}
        elif is_step:
            # Server didn't send a stopped event but the step response was
            # successful -- assume we've stopped. Try to get current location
            # from a stack trace.
            self.debugger_state = "stopped"
            location = await self._get_current_location()
            return {
                "reason": "step",
                "thread_id": (arguments or {}).get("threadId", 1),
                **location,
            }
        else:
            # True timeout for continue/other commands
            return event.get("body", {"reason": "timeout"})

    async def _get_current_location(self) -> dict[str, Any]:
        """Try to get current stop location from stack trace."""
        try:
            response = await self.conn.send_request("stackTrace", {"threadId": 1}, timeout=3.0)
            if response.get("success"):
                frames = response.get("body", {}).get("stackFrames", [])
                if frames:
                    f = frames[0]
                    result: dict[str, Any] = {
                        "name": f.get("name", ""),
                        "line": f.get("line"),
                    }
                    if f.get("instructionPointerReference"):
                        result["instruction_pointer"] = f["instructionPointerReference"]
                    source = f.get("source")
                    if source:
                        result["source"] = source.get("path") or source.get("name", "")
                    return result
        except Exception:
            pass
        return {}

    async def continue_execution(self, thread_id: int = 1) -> dict[str, Any]:
        """Continue execution."""
        return await self._execute_and_wait("continue", {"threadId": thread_id})

    async def step_in(self, thread_id: int = 1, granularity: str | None = None) -> dict[str, Any]:
        """Step into."""
        args: dict[str, Any] = {"threadId": thread_id}
        if granularity:
            args["granularity"] = granularity
        return await self._execute_and_wait("stepIn", args)

    async def step_over(self, thread_id: int = 1, granularity: str | None = None) -> dict[str, Any]:
        """Step over (next)."""
        args: dict[str, Any] = {"threadId": thread_id}
        if granularity:
            args["granularity"] = granularity
        return await self._execute_and_wait("next", args)

    async def step_out(self, thread_id: int = 1) -> dict[str, Any]:
        """Step out."""
        return await self._execute_and_wait("stepOut", {"threadId": thread_id})

    async def pause(self, thread_id: int = 1) -> dict[str, Any]:
        """Pause execution."""
        self._check_connected()
        response = await self.conn.send_request("pause", {"threadId": thread_id})
        err = self._check_response(response)
        if "error" in err:
            return err
        return {"status": "pause requested"}

    # ── CPU execution tracing (RetroCore-custom) ────────────────────────

    async def set_cpu_tracing(
        self,
        enabled: bool | None = None,
        ring_capacity: int | None = None,
        pc_filter: int | None = None,
    ) -> dict[str, Any]:
        """Enable/disable CPU tracing and size the ring buffer (RetroCore-custom).

        Maps to the DAP 'setCpuTracing' command. Only the provided fields are sent,
        except pc_filter which always rides along (omitting it clears the filter,
        matching the server's documented 'trace on <pc>' / 'trace on' semantics).
        """
        self._check_connected()

        args: dict[str, Any] = {}
        if enabled is not None:
            args["enabled"] = enabled
        if ring_capacity is not None:
            args["ringCapacity"] = ring_capacity
        if pc_filter is not None:
            args["pcFilter"] = pc_filter

        response = await self.conn.send_request("setCpuTracing", args)
        err = self._check_response(response)
        if "error" in err:
            return err
        return response.get("body", {})

    async def get_cpu_trace_ring(self, max_entries: int = 0) -> dict[str, Any]:
        """Read back the CPU trace ring buffer, oldest-first (RetroCore-custom).

        Maps to the DAP 'getCpuTraceRing' command. Returns the response body:
        header, ringCapacity, totalInstructionsExecuted, and entries[] where each
        entry carries pc, opCode, opCodeName, and text.
        """
        self._check_connected()

        args: dict[str, Any] = {}
        if max_entries > 0:
            args["maxEntries"] = max_entries

        response = await self.conn.send_request("getCpuTraceRing", args)
        err = self._check_response(response)
        if "error" in err:
            return err
        return response.get("body", {})

    async def set_radix(self, radix: str) -> dict[str, Any]:
        """Set the radix whole numbers are shown in (ND emulators nd100x and nd500x).

        Maps to the DAP custom request 'setRadix' {"radix": "octal" | "decimal" | "hex"}; the
        emulator answers success (an empty body) and sends an 'invalidated' event, or fails the
        request for another word.
        """
        self._check_connected()
        response = await self.conn.send_request("setRadix", {"radix": radix})
        err = self._check_response(response)
        if "error" in err:
            return err
        return {"radix": radix}

    # ── Breakpoints ─────────────────────────────────────────────────────

    async def set_breakpoints(
        self,
        source: str,
        lines: list[int],
        conditions: list[str] | None = None,
    ) -> dict[str, Any]:
        """Set the breakpoints of one source file: the list REPLACES that file's breakpoints.

        DAP spec, SetBreakpointsRequest: "Sets multiple breakpoints for a single source and
        clears all previous breakpoints in that source. To clear all breakpoint for a source,
        specify an empty array." Changed 2026-12-12: this used to MERGE the new lines into the
        old list, so a breakpoint could never be removed. To remove one, send the list without it.
        """
        self._check_connected()

        bp_list: list[dict[str, Any]] = []
        for i, line in enumerate(lines):
            bp: dict[str, Any] = {"line": line}
            if conditions and i < len(conditions) and conditions[i]:
                bp["condition"] = conditions[i]
            bp_list.append(bp)
        self._source_breakpoints[source] = bp_list

        # DAP setBreakpoints replaces all for this source
        dap_bps = []
        for bp in bp_list:
            entry: dict[str, Any] = {"line": bp["line"]}
            if bp.get("condition"):
                entry["condition"] = bp["condition"]
            if bp.get("hit_condition"):
                entry["hitCondition"] = bp["hit_condition"]
            if bp.get("log_message"):
                entry["logMessage"] = bp["log_message"]
            dap_bps.append(entry)

        response = await self.conn.send_request("setBreakpoints", {
            "source": {"path": source},
            "breakpoints": dap_bps,
        })
        err = self._check_response(response)
        if "error" in err:
            return err

        return {"source": source, "breakpoints": fmt.format_breakpoints(response)}

    async def set_instruction_breakpoints(
        self,
        addresses: list[str],
        conditions: list[str] | None = None,
    ) -> dict[str, Any]:
        """Set the instruction breakpoints: the list REPLACES all of them.

        DAP spec, SetInstructionBreakpointsRequest: "Replaces all existing instruction
        breakpoints ... To clear all instruction breakpoints, specify an empty array."
        Changed 2026-12-12: this used to MERGE by address, so a breakpoint could never be
        removed (measured on nd100x: one address sent, two came back armed). To remove one,
        send the list without it; an empty list clears all.
        """
        self._check_connected()

        new_list: list[dict[str, Any]] = []
        for i, addr in enumerate(addresses):
            bp: dict[str, Any] = {"address": addr}
            if conditions and i < len(conditions) and conditions[i]:
                bp["condition"] = conditions[i]
            new_list.append(bp)
        self._instruction_breakpoints = new_list

        dap_bps = []
        for bp in self._instruction_breakpoints:
            entry: dict[str, Any] = {"instructionReference": bp["address"]}
            if bp.get("condition"):
                entry["condition"] = bp["condition"]
            if bp.get("hit_condition"):
                entry["hitCondition"] = bp["hit_condition"]
            dap_bps.append(entry)

        response = await self.conn.send_request("setInstructionBreakpoints", {
            "breakpoints": dap_bps,
        })
        err = self._check_response(response)
        if "error" in err:
            return err

        return {"breakpoints": fmt.format_breakpoints(response)}

    async def set_data_breakpoints(
        self,
        variables: list[str],
        access_type: str = "write",
        address_space: str = "virtual",
        conditions: list[str] | None = None,
    ) -> dict[str, Any]:
        """Set data breakpoints (watchpoints).

        A register name (e.g. "USP") resolves via dataBreakpointInfo to a "reg:NAME"
        dataId and becomes a CPU register watch; the matching entry in ``conditions``
        (by index) is then sent verbatim and parsed server-side. Condition forms:
        "" (any change), "== 0x50000204", "!= N"/"< N"/">= N", "bit 27 -> 1",
        "bit 27 -> 0", "bit 27 changed".
        """
        self._check_connected()

        # Prefix variables with address space hint for physical mode
        prefix = "phys:" if address_space == "physical" else ""

        # First get data breakpoint info for each variable
        dap_bps = []
        for i, var_name in enumerate(variables):
            info_resp = await self.conn.send_request("dataBreakpointInfo", {
                "name": f"{prefix}{var_name}",
            })
            if not info_resp.get("success"):
                continue
            data_id = info_resp.get("body", {}).get("dataId")
            if data_id:
                bp: dict[str, Any] = {
                    "dataId": data_id,
                    "accessType": access_type,
                }
                # Forward the per-variable condition (register watches use it).
                if conditions and i < len(conditions) and conditions[i]:
                    bp["condition"] = conditions[i]
                dap_bps.append(bp)

        # DAP spec, SetDataBreakpointsRequest: "Replaces all existing data breakpoints ... To
        # clear all data breakpoints, specify an empty array." An empty `variables` list is
        # therefore a CLEAR and is sent (changed 2026-12-12; it used to be refused, so data
        # breakpoints could never be cleared). Names that resolve to nothing are still an error.
        if not dap_bps and variables:
            return {"error": True, "message": "No valid data breakpoints could be set"}

        response = await self.conn.send_request("setDataBreakpoints", {
            "breakpoints": dap_bps,
        })
        err = self._check_response(response)
        if "error" in err:
            return err

        return {"breakpoints": fmt.format_breakpoints(response)}

    async def watch_register(
        self,
        register: str,
        condition: str = "",
    ) -> dict[str, Any]:
        """Watch a single CPU register — break when it changes, matches a value, or a bit flips.

        Thin, self-documenting wrapper over set_data_breakpoints (no logic of its own): the
        register name resolves to a "reg:NAME" dataId and the condition is parsed server-side.
        Condition forms: "" (any change), "== 0x50000204", "!= N"/"< N"/"> N"/"<= N"/">= N",
        masked "& 0xFF == 0x42", and bit forms "bit 27 -> 1", "bit 27 -> 0", "bit 27 changed".

        NOTE: like all setDataBreakpoints calls this REPLACES the data-breakpoint set; to keep
        several register/memory watches, use set_data_breakpoints with the full list instead.
        """
        return await self.set_data_breakpoints(
            variables=[register],
            access_type="write",
            conditions=[condition] if condition else None,
        )

    async def set_function_breakpoints(
        self,
        names: list[str],
        conditions: list[str] | None = None,
    ) -> dict[str, Any]:
        """Set breakpoints on functions by name."""
        self._check_connected()

        dap_bps = []
        for i, name in enumerate(names):
            bp: dict[str, Any] = {"name": name}
            if conditions and i < len(conditions) and conditions[i]:
                bp["condition"] = conditions[i]
            dap_bps.append(bp)

        response = await self.conn.send_request("setFunctionBreakpoints", {
            "breakpoints": dap_bps,
        })
        err = self._check_response(response)
        if "error" in err:
            return err
        return {"breakpoints": fmt.format_breakpoints(response)}

    # ── Inspection ──────────────────────────────────────────────────────

    async def stack_trace(self, thread_id: int = 1) -> dict[str, Any]:
        """Get the call stack."""
        self._check_connected()
        response = await self.conn.send_request("stackTrace", {
            "threadId": thread_id,
        })
        err = self._check_response(response)
        if "error" in err:
            return err
        return {"frames": fmt.format_stack_trace(response)}

    async def threads(self) -> dict[str, Any]:
        """Get thread list."""
        self._check_connected()
        response = await self.conn.send_request("threads")
        err = self._check_response(response)
        if "error" in err:
            return err
        return {"threads": fmt.format_threads(response)}

    async def variables(
        self, scope: str | int | None = None, frame_id: int = 0, depth: int = 1
    ) -> dict[str, Any]:
        """Get variables. If scope is a string, look up the scope by name. If int, use as variables_reference directly."""
        self._check_connected()

        # Get scopes for the frame
        scopes_resp = await self.conn.send_request("scopes", {"frameId": frame_id})
        err = self._check_response(scopes_resp)
        if "error" in err:
            return err

        scopes_list = scopes_resp.get("body", {}).get("scopes", [])
        formatted_scopes = fmt.format_scopes(scopes_resp)

        # Determine which scope(s) to query
        var_refs: list[tuple[str, int]] = []
        if scope is None:
            # Return all scopes (skip empty ones with no name or ref=0)
            for i, s in enumerate(scopes_list):
                ref = s.get("variablesReference", 0)
                name = s.get("name")
                if ref > 0 and name:
                    var_refs.append((name, ref))
        elif isinstance(scope, int):
            var_refs.append(("scope", scope))
        else:
            # Find scope by name (case-insensitive)
            scope_lower = scope.lower()
            for i, s in enumerate(scopes_list):
                name = s.get("name", f"scope_{i}")
                if scope_lower in name.lower():
                    var_refs.append((name, s.get("variablesReference", 0)))
            if not var_refs:
                return {
                    "error": True,
                    "message": f"Scope '{scope}' not found",
                    "available_scopes": formatted_scopes,
                }

        # Fetch variables for each scope
        result: dict[str, Any] = {"scopes": {}}
        for scope_name, ref in var_refs:
            vars_list = await self._fetch_variables_recursive(ref, depth)
            result["scopes"][scope_name] = vars_list

        return result

    async def _fetch_variables_recursive(
        self, variables_reference: int, depth: int
    ) -> list[dict[str, Any]]:
        """Fetch variables, expanding children up to depth levels."""
        response = await self.conn.send_request("variables", {
            "variablesReference": variables_reference,
        })
        if not response.get("success"):
            return []

        raw_vars = response.get("body", {}).get("variables", [])
        formatted = fmt.format_variables(raw_vars)

        if depth > 1:
            for i, var in enumerate(raw_vars):
                child_ref = var.get("variablesReference", 0)
                if child_ref > 0:
                    children = await self._fetch_variables_recursive(child_ref, depth - 1)
                    formatted[i]["children"] = children

        return formatted

    async def evaluate(
        self, expression: str, frame_id: int = 0, context: str = "repl"
    ) -> dict[str, Any]:
        """Evaluate an expression."""
        self._check_connected()
        args: dict[str, Any] = {
            "expression": expression,
            "context": context,
        }
        if frame_id is not None and frame_id >= 0:
            args["frameId"] = frame_id

        response = await self.conn.send_request("evaluate", args)
        err = self._check_response(response)
        if "error" in err:
            return err
        return fmt.format_evaluate(response)

    # ── Watch expressions (client-side convenience over evaluate) ───────
    #
    # The MCP keeps a small list of expressions and re-evaluates them on demand
    # via the DAP evaluate command — mirroring the GUI debugger's Watch panel.
    # An LLM can equally call debug_evaluate directly; these tools just persist a
    # set of expressions so they can be re-checked after each stop in one call.

    async def add_watch(self, expression: str) -> dict[str, Any]:
        """Add an expression to the watch list (no-op if already present)."""
        expr = (expression or "").strip()
        if not expr:
            return {"error": True, "message": "empty watch expression"}
        if expr not in self._watches:
            self._watches.append(expr)
        return {"watches": list(self._watches)}

    async def remove_watch(self, index: int) -> dict[str, Any]:
        """Remove the watch expression at the given index."""
        if 0 <= index < len(self._watches):
            self._watches.pop(index)
        else:
            return {"error": True, "message": f"index {index} out of range (0..{len(self._watches) - 1})"}
        return {"watches": list(self._watches)}

    async def clear_watches(self) -> dict[str, Any]:
        """Remove all watch expressions."""
        self._watches.clear()
        return {"watches": []}

    async def evaluate_watches(self, frame_id: int = 0) -> dict[str, Any]:
        """Evaluate every watch expression in the given frame and return the values."""
        self._check_connected()
        results: list[dict[str, Any]] = []
        for expr in self._watches:
            args: dict[str, Any] = {"expression": expr, "context": "watch"}
            if frame_id is not None and frame_id >= 0:
                args["frameId"] = frame_id
            try:
                response = await self.conn.send_request("evaluate", args)
                if response.get("success", False):
                    body = response.get("body", {})
                    results.append({
                        "expression": expr,
                        "value": body.get("result"),
                        "type": body.get("type"),
                    })
                else:
                    results.append({
                        "expression": expr,
                        "error": fmt.format_error(response).get("message", "evaluation failed"),
                    })
            except Exception as exc:
                results.append({"expression": expr, "error": str(exc)})
        return {"watches": results}

    # ── Memory & Disassembly ────────────────────────────────────────────

    async def read_memory(
        self, address: str, count: int = 256
    ) -> dict[str, Any]:
        """Read memory from the debuggee."""
        self._check_connected()
        response = await self.conn.send_request("readMemory", {
            "memoryReference": address,
            "count": count,
        })
        err = self._check_response(response)
        if "error" in err:
            return err
        return fmt.format_memory_read(response)

    async def write_memory(
        self, address: str, data: str
    ) -> dict[str, Any]:
        """Write memory to the debuggee. Data is hex string like '48454C4C4F'."""
        self._check_connected()
        # Convert hex string to base64
        try:
            raw = bytes.fromhex(data)
        except ValueError:
            return {"error": True, "message": "Invalid hex string for data"}

        b64 = base64.b64encode(raw).decode("ascii")
        response = await self.conn.send_request("writeMemory", {
            "memoryReference": address,
            "data": b64,
        })
        err = self._check_response(response)
        if "error" in err:
            return err
        return fmt.format_memory_write(response)

    async def disassemble(
        self, address: str, count: int = 20
    ) -> dict[str, Any]:
        """Disassemble instructions at address."""
        self._check_connected()
        response = await self.conn.send_request("disassemble", {
            "memoryReference": address,
            "instructionCount": count,
        })
        err = self._check_response(response)
        if "error" in err:
            return err
        return {"instructions": fmt.format_disassembly(response)}

    # -- Console I/O -------------------------------------------------------

    async def console_enable(
        self, terminal: int = 192, enable: bool = True
    ) -> dict[str, Any]:
        """Enable or disable console capture on a terminal."""
        self._check_connected()
        response = await self.conn.send_request("consoleEnable", {
            "terminal": terminal,
            "enable": enable,
        })
        err = self._check_response(response)
        if "error" in err:
            return err
        body = response.get("body", {})
        action = "enabled" if enable else "disabled"
        return {
            "status": f"console capture {action}",
            "terminal": body.get("terminal", terminal),
        }

    async def console_write(
        self, input: str, terminal: int = 192
    ) -> dict[str, Any]:
        """Send input to a terminal.

        Text mode (default): input is sent as-is. Use standard escape
        sequences like \\r for Enter, \\t for Tab.

        Hex mode: prefix with "hex:" to send raw bytes, e.g. "hex:1B5B41"
        sends ESC [ A (arrow up).
        """
        self._check_connected()
        hex_mode = False
        data = input
        if input.startswith("hex:"):
            hex_mode = True
            data = input[4:]

        response = await self.conn.send_request("consoleWrite", {
            "terminal": terminal,
            "input": data,
            "hex": hex_mode,
        })
        err = self._check_response(response)
        if "error" in err:
            return err
        return {"status": "input sent", "terminal": terminal}

    async def console_read(
        self, timeout: float = 2.0
    ) -> dict[str, Any]:
        """Read buffered console output.

        Collects output events that have been sent since the last read
        (or since console capture was enabled). Waits up to *timeout*
        seconds for additional output before returning.
        """
        self._check_connected()

        collected_text: list[str] = []
        collected_hex: list[str] = []
        terminal_addr: int | None = None

        # First drain any already-queued output events
        events = await self.conn.drain_events()
        for ev in events:
            if ev.get("event") == "output":
                body = ev.get("body", {})
                if body.get("category") in ("stdout", "console"):
                    collected_text.append(body.get("output", ""))
                    data = body.get("data")
                    if data:
                        try:
                            d = json.loads(data)
                            if d.get("hex"):
                                collected_hex.append(d["hex"])
                            if terminal_addr is None and "terminal" in d:
                                terminal_addr = d["terminal"]
                        except (json.JSONDecodeError, TypeError):
                            pass
            else:
                # Put non-output events back
                await self.conn._event_queue.put(ev)

        # Wait a bit for more output
        deadline = asyncio.get_event_loop().time() + timeout
        while True:
            remaining = deadline - asyncio.get_event_loop().time()
            if remaining <= 0:
                break
            try:
                ev = await asyncio.wait_for(
                    self.conn._event_queue.get(), timeout=remaining
                )
            except asyncio.TimeoutError:
                break

            if ev.get("event") == "output":
                body = ev.get("body", {})
                if body.get("category") in ("stdout", "console"):
                    collected_text.append(body.get("output", ""))
                    data = body.get("data")
                    if data:
                        try:
                            d = json.loads(data)
                            if d.get("hex"):
                                collected_hex.append(d["hex"])
                            if terminal_addr is None and "terminal" in d:
                                terminal_addr = d["terminal"]
                        except (json.JSONDecodeError, TypeError):
                            pass
                else:
                    # Non-stdout output event, put back
                    await self.conn._event_queue.put(ev)
            else:
                await self.conn._event_queue.put(ev)

        result: dict[str, Any] = {
            "output": "".join(collected_text),
            "raw_hex": "".join(collected_hex),
        }
        if terminal_addr is not None:
            result["terminal"] = terminal_addr
        if not collected_text:
            result["note"] = "No console output received. Is console capture enabled?"
        return result

    async def _fetch_symbols(self) -> list[dict[str, Any]]:
        """Fetch all symbols from DAP server (internal, populates cache)."""
        response = await self.conn.send_request("symbolList", {})
        err = self._check_response(response)
        if "error" in err:
            return []
        body = response.get("body", {})
        return body.get("symbols", [])

    async def symbol_list(
        self,
        filter: str = "",
        symbol_type: int = 0,
        offset: int = 0,
        count: int = 0,
    ) -> dict[str, Any]:
        """List symbols from the debug target. Fetches once and caches locally.

        Filtering, type selection, and paging are all done client-side on the
        cached symbol table.
        """
        self._check_connected()

        # Fetch and cache on first call (or after reconnect)
        if self._symbol_cache is None:
            self._symbol_cache = await self._fetch_symbols()

        symbols = self._symbol_cache

        # Local filtering by name (case-insensitive substring)
        if filter:
            needle = filter.lower()
            symbols = [s for s in symbols if needle in s.get("name", "").lower()]

        # Local type filtering: 1=functions, 2=labels, 3=variables
        type_map = {1: "function", 2: "label", 3: "variable"}
        if symbol_type in type_map:
            symbols = [s for s in symbols if s.get("type") == type_map[symbol_type]]

        total = len(symbols)

        # Local paging
        if offset > 0:
            symbols = symbols[offset:]
        if count > 0:
            symbols = symbols[:count]

        return {
            "symbols": symbols,
            "count": len(symbols),
            "totalSymbols": total,
        }
