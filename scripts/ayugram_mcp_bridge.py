#!/usr/bin/env python3
"""Standalone stdio MCP JSON-RPC 2.0 bridge for AyuGram's local Unix-socket RPC server.

Connects to the owner-only Unix domain socket ($XDG_RUNTIME_DIR/ayugram-mcp.sock,
0700 parent dir, 0600 socket) and exposes safe Telegram MCP tools to OMP / AGY.

Security boundary:
- Verifies socket & parent directory ownership and 0700/0600 permissions before connecting.
- Keeps a persistent Unix socket connection per bridge process so server-side
  SO_PEERCRED / connection taint scoping works reliably.
- Only forwards allowlisted MCP tools via `tools.call` (NEVER exposes `approvals.decide`
  or `policy.set_rule` to LLM callers).
- Bounded frame reads (8 MiB max) and fail-closed error reporting.
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import socket
import stat
import sys
import threading
from typing import Any, BinaryIO, Optional

MCP_PROTOCOL_VERSION = "2024-11-05"
SERVER_NAME = "ayugram-mcp"
SERVER_VERSION = "1.1.0"
MAX_FRAME_BYTES = 8 * 1024 * 1024
DEFAULT_TIMEOUT_SECS = 15.0
TOOL_TIMEOUT_SECS: dict[str, float] = {
    "download_media": 60.0,
}

# Strictly allowlisted MCP tools exposed to LLM clients.
# Control-plane actions (approvals.decide, policy.set_rule) are NEVER permitted here.
ALLOWED_MCP_TOOLS: frozenset[str] = frozenset({
    "list_chats",
    "list_unread",
    "search_chats",
    "read_messages",
    "get_selected_messages",
    "get_chat_info",
    "download_media",
    "stage_reply_draft",
    "create_draft",
    "send_message",
    "edit_message",
    "delete_message",
    "pin_message",
    "mute_chat",
    "change_design",
    "undo_design",
    "get_policy",
    "get_approval_status",
})


class SocketSecurityError(RuntimeError):
    """Raised when the Unix socket or its directory violates owner-only permissions."""


class SocketTransportError(RuntimeError):
    """Raised when the AyuGram MCP Unix socket is offline or returns invalid data."""


def default_socket_path() -> Path:
    override = os.environ.get("AYUGRAM_MCP_SOCKET", "").strip()
    if override:
        return Path(override)
    runtime_dir = os.environ.get("XDG_RUNTIME_DIR", "").strip()
    if runtime_dir:
        return Path(runtime_dir) / "ayugram-mcp.sock"
    return Path(f"/tmp/ayugram-mcp-{os.geteuid()}") / "ayugram-mcp.sock"


def timeout_for_tool(tool_name: str, default_timeout: float = DEFAULT_TIMEOUT_SECS) -> float:
    return TOOL_TIMEOUT_SECS.get(tool_name, default_timeout)


def verify_socket_security(sock_path: Path) -> None:
    """Fail-closed ownership and 0700/0600 permission check before connecting."""
    euid = os.geteuid()
    parent = sock_path.parent
    try:
        dir_st = os.lstat(parent)
    except FileNotFoundError as exc:
        raise SocketTransportError(
            f"AyuGram local MCP runtime directory not found: {parent}"
        ) from exc

    if stat.S_ISLNK(dir_st.st_mode) or not stat.S_ISDIR(dir_st.st_mode):
        raise SocketSecurityError(f"Runtime directory is not a real directory: {parent}")
    if dir_st.st_uid != euid:
        raise SocketSecurityError(f"Runtime directory is not owned by uid {euid}: {parent}")
    if (dir_st.st_mode & 0o077) != 0:
        raise SocketSecurityError(
            f"Runtime directory permissions too open ({oct(stat.S_IMODE(dir_st.st_mode))}); expected 0700"
        )

    try:
        sock_st = os.lstat(sock_path)
    except FileNotFoundError as exc:
        raise SocketTransportError(
            f"AyuGram local MCP socket is offline at {sock_path}"
        ) from exc

    if not stat.S_ISSOCK(sock_st.st_mode):
        raise SocketSecurityError(f"Path is not a Unix domain socket: {sock_path}")
    if sock_st.st_uid != euid:
        raise SocketSecurityError(f"Socket is not owned by uid {euid}: {sock_path}")
    if (sock_st.st_mode & 0o077) != 0:
        raise SocketSecurityError(
            f"Socket permissions too open ({oct(stat.S_IMODE(sock_st.st_mode))}); expected 0600"
        )


class UnixRpcClient:
    """Persistent NDJSON JSON-RPC 2.0 client over the local AyuGram Unix socket."""

    def __init__(self, sock_path: Path, timeout: float = DEFAULT_TIMEOUT_SECS) -> None:
        self.sock_path = sock_path
        self.timeout = timeout
        self._next_id = 1
        self._sock: Optional[socket.socket] = None
        self._read_buf = bytearray()
        self._lock = threading.Lock()

    def close(self) -> None:
        if self._sock is not None:
            try:
                self._sock.close()
            except OSError:
                pass
            self._sock = None
        self._read_buf.clear()

    def __enter__(self) -> "UnixRpcClient":
        return self

    def __exit__(self, *_: Any) -> None:
        self.close()

    def _connect(self, effective_timeout: float) -> socket.socket:
        verify_socket_security(self.sock_path)
        sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        try:
            sock.settimeout(effective_timeout)
            sock.connect(str(self.sock_path))
        except OSError as exc:
            sock.close()
            raise SocketTransportError(
                f"Failed to communicate with AyuGram MCP socket {self.sock_path}: {exc}"
            ) from exc
        self._sock = sock
        self._read_buf.clear()
        return sock

    def call(
        self,
        method: str,
        params: Optional[dict[str, Any]] = None,
        timeout: Optional[float] = None,
    ) -> dict[str, Any]:
        effective_timeout = self.timeout if timeout is None else float(timeout)
        with self._lock:
            req_id = self._next_id
            self._next_id += 1
            frame = {
                "jsonrpc": "2.0",
                "id": req_id,
                "method": method,
                "params": params or {},
            }
            payload = (json.dumps(frame, separators=(",", ":"), ensure_ascii=False) + "\n").encode("utf-8")
            if len(payload) > MAX_FRAME_BYTES:
                raise SocketTransportError("Outgoing JSON-RPC frame exceeds 8 MiB limit")

            reused = self._sock is not None
            response_bytes: Optional[bytes] = None
            for attempt in range(2):
                sock = self._sock if self._sock is not None else self._connect(effective_timeout)
                try:
                    sock.settimeout(effective_timeout)
                    sock.sendall(payload)
                    response_bytes = self._read_line(sock)
                    break
                except (BrokenPipeError, ConnectionResetError, EOFError) as exc:
                    self.close()
                    if reused and attempt == 0:
                        # Persistent socket was closed while idle; reconnect once cleanly.
                        reused = False
                        continue
                    raise SocketTransportError(
                        f"Failed to communicate with AyuGram MCP socket {self.sock_path}: {exc}"
                    ) from exc
                except OSError as exc:
                    self.close()
                    raise SocketTransportError(
                        f"Failed to communicate with AyuGram MCP socket {self.sock_path}: {exc}"
                    ) from exc

            assert response_bytes is not None
            try:
                response = json.loads(response_bytes.decode("utf-8"))
            except (UnicodeDecodeError, json.JSONDecodeError) as exc:
                self.close()
                raise SocketTransportError(f"Invalid JSON-RPC response from AyuGram: {exc}") from exc

            if not isinstance(response, dict):
                self.close()
                raise SocketTransportError("JSON-RPC response must be an object")
            return response

    def _read_line(self, sock: socket.socket) -> bytes:
        while True:
            nl = self._read_buf.find(b"\n")
            if nl >= 0:
                line = bytes(self._read_buf[:nl])
                del self._read_buf[: nl + 1]
                return line
            chunk = sock.recv(65536)
            if not chunk:
                if not self._read_buf:
                    raise EOFError("AyuGram MCP socket closed without response")
                line = bytes(self._read_buf)
                self._read_buf.clear()
                return line
            self._read_buf.extend(chunk)
            if len(self._read_buf) > MAX_FRAME_BYTES:
                self._read_buf.clear()
                raise SocketTransportError("Incoming JSON-RPC frame exceeds 8 MiB limit")


def _rpc_result(req_id: Any, result: dict[str, Any]) -> dict[str, Any]:
    return {"jsonrpc": "2.0", "id": req_id, "result": result}


def _rpc_error(req_id: Any, code: int, message: str, data: Optional[dict[str, Any]] = None) -> dict[str, Any]:
    err: dict[str, Any] = {"code": code, "message": message}
    if data:
        err["data"] = data
    return {"jsonrpc": "2.0", "id": req_id, "error": err}


class McpStdioBridge:
    """Translates MCP stdio JSON-RPC 2.0 requests into AyuGram Unix-socket RPC calls."""

    def __init__(self, client: UnixRpcClient, session_id: str = "default") -> None:
        self.client = client
        self.session_id = session_id

    def handle_message(self, message: dict[str, Any]) -> Optional[dict[str, Any]]:
        if not isinstance(message, dict) or message.get("jsonrpc") != "2.0":
            return _rpc_error(message.get("id") if isinstance(message, dict) else None, -32600, "Invalid JSON-RPC 2.0 request")

        method = message.get("method")
        has_id = "id" in message
        req_id = message.get("id")
        params = message.get("params") if isinstance(message.get("params"), dict) else {}

        if not isinstance(method, str) or not method:
            return _rpc_error(req_id, -32600, "method must be a non-empty string") if has_id else None

        # Notifications produce no response.
        if method.startswith("notifications/"):
            return None

        if method == "initialize":
            return _rpc_result(req_id, {
                "protocolVersion": MCP_PROTOCOL_VERSION,
                "capabilities": {"tools": {"listChanged": False}},
                "serverInfo": {"name": SERVER_NAME, "version": SERVER_VERSION},
            })

        if method == "ping":
            return _rpc_result(req_id, {})

        if method == "tools/list":
            return self._handle_tools_list(req_id)

        if method == "tools/call":
            return self._handle_tools_call(req_id, params)

        if not has_id:
            return None
        return _rpc_error(req_id, -32601, f"Unsupported MCP method: {method}")

    def _handle_tools_list(self, req_id: Any) -> dict[str, Any]:
        try:
            resp = self.client.call("tools.list", {})
        except (SocketSecurityError, SocketTransportError) as exc:
            return _rpc_error(req_id, -32001, str(exc))

        if "error" in resp:
            err = resp["error"]
            return _rpc_error(req_id, err.get("code", -32000), err.get("message", "Upstream error"), err.get("data"))

        raw_tools = (resp.get("result") or {}).get("tools") or []
        safe_tools = [
            tool for tool in raw_tools
            if isinstance(tool, dict) and tool.get("name") in ALLOWED_MCP_TOOLS
        ]
        return _rpc_result(req_id, {"tools": safe_tools})

    def _handle_tools_call(self, req_id: Any, params: dict[str, Any]) -> dict[str, Any]:
        tool_name = str(params.get("name") or "").strip()
        if not tool_name:
            return _rpc_error(req_id, -32602, "tools/call requires a non-empty tool name")

        if tool_name not in ALLOWED_MCP_TOOLS:
            return _rpc_error(
                req_id,
                -32010,
                f"Tool '{tool_name}' is forbidden or unknown in MCP stdio bridge",
            )

        arguments = params.get("arguments")
        if arguments is None:
            arguments = {}
        if not isinstance(arguments, dict):
            return _rpc_error(req_id, -32602, "tools/call arguments must be an object")

        call_timeout = timeout_for_tool(tool_name, self.client.timeout)
        try:
            resp = self.client.call(
                "tools.call",
                {
                    "name": tool_name,
                    "arguments": arguments,
                    "sessionId": self.session_id,
                },
                timeout=call_timeout,
            )
        except (SocketSecurityError, SocketTransportError) as exc:
            payload = {"status": "error", "error": str(exc)}
            return _rpc_result(req_id, {
                "content": [{"type": "text", "text": json.dumps(payload, ensure_ascii=False)}],
                "isError": True,
                "structuredContent": payload,
            })

        if "error" in resp:
            err = resp["error"]
            payload = {
                "status": "denied",
                "code": err.get("code", -32000),
                "error": err.get("message", "Blocked by AyuGram MCP server"),
                "data": err.get("data") or {},
            }
            return _rpc_result(req_id, {
                "content": [{"type": "text", "text": json.dumps(payload, ensure_ascii=False)}],
                "isError": True,
                "structuredContent": payload,
            })

        result = resp.get("result") or {}
        return _rpc_result(req_id, {
            "content": [{"type": "text", "text": json.dumps(result, ensure_ascii=False)}],
            "isError": False,
            "structuredContent": result,
        })


def read_mcp_frame(stream: BinaryIO) -> tuple[Optional[dict[str, Any]], str]:
    """Reads either an LSP-style Content-Length framed JSON message or an NDJSON line.

    Returns (decoded_object_or_None_on_EOF, framing_mode) where framing_mode is
    'content-length' or 'ndjson'.
    """
    while True:
        line = stream.readline(MAX_FRAME_BYTES + 1)
        if not line:
            return None, "ndjson"
        if len(line) > MAX_FRAME_BYTES:
            raise ValueError("Incoming stdio frame exceeds 8 MiB limit")
        stripped = line.strip()
        if not stripped:
            continue
        lower = stripped.lower()
        if lower.startswith(b"content-length:"):
            length = int(stripped.split(b":", 1)[1].strip())
            if length < 0 or length > MAX_FRAME_BYTES:
                raise ValueError("Invalid Content-Length")
            # Consume remaining headers until empty line.
            while True:
                hdr = stream.readline(65536)
                if not hdr or hdr in (b"\r\n", b"\n"):
                    break
            body = stream.read(length)
            if len(body) != length:
                raise ValueError("Truncated Content-Length body")
            return json.loads(body.decode("utf-8")), "content-length"
        return json.loads(stripped.decode("utf-8")), "ndjson"


def write_mcp_frame(stream: BinaryIO, payload: dict[str, Any], framing: str) -> None:
    encoded = json.dumps(payload, separators=(",", ":"), ensure_ascii=False).encode("utf-8")
    if framing == "content-length":
        header = f"Content-Length: {len(encoded)}\r\n\r\n".encode("ascii")
        stream.write(header)
        stream.write(encoded)
    else:
        stream.write(encoded + b"\n")
    stream.flush()


def serve_stdio(bridge: McpStdioBridge, inp: BinaryIO, out: BinaryIO) -> int:
    try:
        while True:
            try:
                msg, framing = read_mcp_frame(inp)
            except Exception as exc:  # noqa: BLE001
                write_mcp_frame(out, _rpc_error(None, -32700, f"Parse error: {exc}"), "ndjson")
                return 1
            if msg is None:
                return 0
            response = bridge.handle_message(msg)
            if response is not None:
                write_mcp_frame(out, response, framing)
    finally:
        bridge.client.close()


def main(argv: Optional[list[str]] = None) -> int:
    parser = argparse.ArgumentParser(description="AyuGram Local Telegram MCP stdio bridge")
    parser.add_argument(
        "--socket",
        type=Path,
        default=default_socket_path(),
        help="Path to AyuGram local MCP Unix socket (default: $XDG_RUNTIME_DIR/ayugram-mcp.sock)",
    )
    parser.add_argument(
        "--session-id",
        default=os.environ.get("AYUGRAM_MCP_SESSION_ID", "default"),
        help="Informational session identifier (server scopes taint via SO_PEERCRED)",
    )
    parser.add_argument("--health", action="store_true", help="Query server.info and exit")
    parser.add_argument("--policy", action="store_true", help="Query policy.get and exit")
    parser.add_argument("--approvals", action="store_true", help="Query pending approvals.list and exit")
    args = parser.parse_args(argv)

    with UnixRpcClient(args.socket) as client:
        if args.health:
            print(json.dumps(client.call("server.info"), indent=2, ensure_ascii=False))
            return 0
        if args.policy:
            print(json.dumps(client.call("policy.get"), indent=2, ensure_ascii=False))
            return 0
        if args.approvals:
            print(json.dumps(client.call("approvals.list", {"status": "pending"}), indent=2, ensure_ascii=False))
            return 0

        bridge = McpStdioBridge(client, session_id=args.session_id)
        return serve_stdio(bridge, sys.stdin.buffer, sys.stdout.buffer)


if __name__ == "__main__":
    raise SystemExit(main())
