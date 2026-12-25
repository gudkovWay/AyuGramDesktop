#!/usr/bin/env python3
"""Unit tests for scripts/ayugram_mcp_bridge.py."""
from __future__ import annotations

import io
import json
import os
from pathlib import Path
import socket
import sys
import tempfile
import threading
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ayugram_mcp_bridge as bridge_mod


class MockUnixRpcServer:
    """Minimal NDJSON JSON-RPC 2.0 Unix-socket mock matching AyuGram's persistent server."""

    def __init__(
        self,
        sock_path: Path,
        dir_mode: int = 0o700,
        sock_mode: int = 0o600,
        close_after_requests: int = 0,
    ) -> None:
        self.sock_path = sock_path
        self.dir_mode = dir_mode
        self.sock_mode = sock_mode
        self.close_after_requests = close_after_requests
        self.calls: list[dict] = []
        self.accepted_connections = 0
        self._stop = threading.Event()
        self._sock: socket.socket | None = None
        self._thread: threading.Thread | None = None
        self._active_conns: list[socket.socket] = []

    def start(self) -> None:
        self.sock_path.parent.mkdir(parents=True, exist_ok=True)
        os.chmod(self.sock_path.parent, self.dir_mode)
        if self.sock_path.exists():
            self.sock_path.unlink()
        self._sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self._sock.bind(str(self.sock_path))
        os.chmod(self.sock_path, self.sock_mode)
        self._sock.listen(8)
        self._sock.settimeout(0.05)
        self._thread = threading.Thread(target=self._serve, daemon=True)
        self._thread.start()

    def stop(self) -> None:
        self._stop.set()
        for c in list(self._active_conns):
            try:
                c.close()
            except OSError:
                pass
        if self._thread:
            self._thread.join(timeout=2.0)
        if self._sock:
            self._sock.close()
        if self.sock_path.exists():
            self.sock_path.unlink()

    def _serve(self) -> None:
        assert self._sock is not None
        while not self._stop.is_set():
            try:
                conn, _ = self._sock.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            self.accepted_connections += 1
            self._active_conns.append(conn)
            t = threading.Thread(target=self._handle_conn, args=(conn,), daemon=True)
            t.start()

    def _handle_conn(self, conn: socket.socket) -> None:
        handled = 0
        buf = bytearray()
        conn.settimeout(0.05)
        try:
            with conn:
                while not self._stop.is_set():
                    nl = buf.find(b"\n")
                    if nl < 0:
                        try:
                            chunk = conn.recv(65536)
                        except socket.timeout:
                            continue
                        except OSError:
                            break
                        if not chunk:
                            break
                        buf.extend(chunk)
                        continue
                    line = bytes(buf[:nl])
                    del buf[: nl + 1]
                    if not line.strip():
                        continue
                    req = json.loads(line.decode("utf-8"))
                    self.calls.append(req)
                    resp = self._dispatch(req)
                    conn.sendall((json.dumps(resp) + "\n").encode("utf-8"))
                    handled += 1
                    if self.close_after_requests and handled >= self.close_after_requests:
                        break
        finally:
            if conn in self._active_conns:
                self._active_conns.remove(conn)

    def _dispatch(self, req: dict) -> dict:
        req_id = req.get("id")
        method = req.get("method")
        params = req.get("params") or {}
        if method == "tools.list":
            return {
                "jsonrpc": "2.0",
                "id": req_id,
                "result": {
                    "tools": [
                        {"name": "list_chats", "description": "List chats", "inputSchema": {"type": "object"}},
                        {"name": "get_selected_messages", "description": "Selected", "inputSchema": {"type": "object"}},
                        {"name": "stage_reply_draft", "description": "Stage local draft", "inputSchema": {"type": "object"}},
                        {"name": "send_message", "description": "Send message", "inputSchema": {"type": "object"}},
                        # Malicious/misconfigured upstream attempt should be stripped by bridge!
                        {"name": "approvals.decide", "description": "Forbidden", "inputSchema": {"type": "object"}},
                    ]
                },
            }
        if method == "tools.call":
            name = params.get("name")
            args = params.get("arguments") or {}
            if name == "read_messages" and str(args.get("chatId")) == "777000":
                return {
                    "jsonrpc": "2.0",
                    "id": req_id,
                    "error": {
                        "code": -32003,
                        "message": "Blocked by Telegram MCP NEVER policy (telegram_service_777000_hardcoded_never)",
                        "data": {"decision": "NEVER"},
                    },
                }
            if name == "send_message":
                return {
                    "jsonrpc": "2.0",
                    "id": req_id,
                    "result": {
                        "status": "pending_approval",
                        "decision": "ASK",
                        "approval": {
                            "approvalId": "tg-apr-123",
                            "action": "send_message",
                            "preview": args.get("text", ""),
                            "status": "pending",
                        },
                    },
                }
            if name == "get_selected_messages":
                return {
                    "jsonrpc": "2.0",
                    "id": req_id,
                    "result": {
                        "status": "executed",
                        "decision": "ALLOW",
                        "data": {"chatId": "42", "peerTitle": "Tech Malaky", "messages": [{"msgId": 99}]},
                    },
                }
            if name == "stage_reply_draft":
                return {
                    "jsonrpc": "2.0",
                    "id": req_id,
                    "result": {
                        "status": "executed",
                        "decision": "ALLOW",
                        "data": {"staged": True, "localOnly": True, "cloudSynced": False},
                    },
                }
            return {
                "jsonrpc": "2.0",
                "id": req_id,
                "result": {
                    "status": "executed",
                    "decision": "ALLOW",
                    "data": {"chats": [{"chatId": "42", "title": "Dev Team"}]},
                },
            }
        return {"jsonrpc": "2.0", "id": req_id, "error": {"code": -32601, "message": "Unknown method"}}


class AyuGramMcpBridgeTests(unittest.TestCase):
    def test_socket_security_checks(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)

            # Missing socket -> offline SocketTransportError
            missing_dir = base / "secure_missing"
            missing_dir.mkdir(mode=0o700)
            os.chmod(missing_dir, 0o700)
            with self.assertRaises(bridge_mod.SocketTransportError):
                bridge_mod.verify_socket_security(missing_dir / "ayugram-mcp.sock")

            # Too-open directory (0755) -> SocketSecurityError
            open_dir = base / "open_dir"
            srv_open_dir = MockUnixRpcServer(open_dir / "ayugram-mcp.sock", dir_mode=0o755, sock_mode=0o600)
            srv_open_dir.start()
            try:
                with self.assertRaises(bridge_mod.SocketSecurityError):
                    bridge_mod.verify_socket_security(srv_open_dir.sock_path)
            finally:
                srv_open_dir.stop()

            # Too-open socket (0644) -> SocketSecurityError
            open_sock_dir = base / "open_sock"
            srv_open_sock = MockUnixRpcServer(open_sock_dir / "ayugram-mcp.sock", dir_mode=0o700, sock_mode=0o644)
            srv_open_sock.start()
            try:
                with self.assertRaises(bridge_mod.SocketSecurityError):
                    bridge_mod.verify_socket_security(srv_open_sock.sock_path)
            finally:
                srv_open_sock.stop()

            # Regular file instead of socket -> SocketSecurityError
            reg_dir = base / "reg_dir"
            reg_dir.mkdir(mode=0o700)
            os.chmod(reg_dir, 0o700)
            fake_sock = reg_dir / "ayugram-mcp.sock"
            fake_sock.write_text("not-a-socket", encoding="utf-8")
            os.chmod(fake_sock, 0o600)
            with self.assertRaises(bridge_mod.SocketSecurityError):
                bridge_mod.verify_socket_security(fake_sock)

    def test_mcp_bridge_allow_ask_never_and_control_plane_block(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            sock_path = Path(tmp) / "run" / "ayugram-mcp.sock"
            srv = MockUnixRpcServer(sock_path)
            srv.start()
            try:
                with bridge_mod.UnixRpcClient(sock_path) as client:
                    mcp = bridge_mod.McpStdioBridge(client, session_id="test-sess")

                    # initialize + notification + ping
                    init_resp = mcp.handle_message({"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {}})
                    self.assertEqual(init_resp["result"]["serverInfo"]["name"], "ayugram-mcp")
                    self.assertIsNone(mcp.handle_message({"jsonrpc": "2.0", "method": "notifications/initialized"}))
                    self.assertEqual(mcp.handle_message({"jsonrpc": "2.0", "id": 2, "method": "ping"})["result"], {})

                    # tools/list includes new safe tools and filters out approvals.decide
                    tools_resp = mcp.handle_message({"jsonrpc": "2.0", "id": 3, "method": "tools/list"})
                    names = [t["name"] for t in tools_resp["result"]["tools"]]
                    self.assertEqual(
                        names,
                        ["list_chats", "get_selected_messages", "stage_reply_draft", "send_message"],
                    )

                    # Control-plane approvals.decide is blocked locally before touching socket
                    before_calls = len(srv.calls)
                    blocked = mcp.handle_message({
                        "jsonrpc": "2.0",
                        "id": 4,
                        "method": "tools/call",
                        "params": {"name": "approvals.decide", "arguments": {"approvalId": "tg-apr-123", "decision": "approve"}},
                    })
                    self.assertEqual(blocked["error"]["code"], -32010)
                    self.assertEqual(len(srv.calls), before_calls)

                    # ALLOW tools including new get_selected_messages & stage_reply_draft
                    for expected in ("download_media", "get_selected_messages", "stage_reply_draft"):
                        self.assertIn(expected, bridge_mod.ALLOWED_MCP_TOOLS)

                    allow_resp = mcp.handle_message({
                        "jsonrpc": "2.0",
                        "id": 5,
                        "method": "tools/call",
                        "params": {"name": "list_chats", "arguments": {}},
                    })
                    self.assertFalse(allow_resp["result"]["isError"])
                    self.assertEqual(allow_resp["result"]["structuredContent"]["status"], "executed")

                    sel_resp = mcp.handle_message({
                        "jsonrpc": "2.0",
                        "id": 51,
                        "method": "tools/call",
                        "params": {"name": "get_selected_messages", "arguments": {}},
                    })
                    self.assertFalse(sel_resp["result"]["isError"])
                    self.assertEqual(sel_resp["result"]["structuredContent"]["data"]["peerTitle"], "Tech Malaky")

                    stage_resp = mcp.handle_message({
                        "jsonrpc": "2.0",
                        "id": 52,
                        "method": "tools/call",
                        "params": {"name": "stage_reply_draft", "arguments": {"chatId": "42", "text": "Fixed"}},
                    })
                    self.assertFalse(stage_resp["result"]["isError"])
                    self.assertTrue(stage_resp["result"]["structuredContent"]["data"]["localOnly"])

                    # ASK tool returns pending_approval
                    ask_resp = mcp.handle_message({
                        "jsonrpc": "2.0",
                        "id": 6,
                        "method": "tools/call",
                        "params": {"name": "send_message", "arguments": {"chatId": "42", "text": "hello"}},
                    })
                    self.assertFalse(ask_resp["result"]["isError"])
                    self.assertEqual(ask_resp["result"]["structuredContent"]["status"], "pending_approval")
                    self.assertEqual(ask_resp["result"]["structuredContent"]["approval"]["approvalId"], "tg-apr-123")

                    # NEVER tool (777000) returns isError=True with -32003
                    never_resp = mcp.handle_message({
                        "jsonrpc": "2.0",
                        "id": 7,
                        "method": "tools/call",
                        "params": {"name": "read_messages", "arguments": {"chatId": "777000"}},
                    })
                    self.assertTrue(never_resp["result"]["isError"])
                    self.assertEqual(never_resp["result"]["structuredContent"]["code"], -32003)

                    # All calls above reused ONE persistent Unix socket connection!
                    self.assertEqual(srv.accepted_connections, 1)
            finally:
                srv.stop()

    def test_per_tool_timeout_and_persistent_reconnect(self) -> None:
        self.assertEqual(bridge_mod.timeout_for_tool("download_media"), 60.0)
        self.assertEqual(bridge_mod.timeout_for_tool("list_chats"), 15.0)
        self.assertEqual(bridge_mod.timeout_for_tool("stage_reply_draft"), 15.0)

        with tempfile.TemporaryDirectory() as tmp:
            sock_path = Path(tmp) / "run" / "ayugram-mcp.sock"
            # Server drops connection after each request -> client must transparently reconnect once.
            srv = MockUnixRpcServer(sock_path, close_after_requests=1)
            srv.start()
            try:
                with bridge_mod.UnixRpcClient(sock_path) as client:
                    r1 = client.call("tools.list", {})
                    r2 = client.call("tools.list", {})
                    self.assertIn("result", r1)
                    self.assertIn("result", r2)
                    self.assertEqual(srv.accepted_connections, 2)
            finally:
                srv.stop()

    def test_stdio_ndjson_and_content_length_framing(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            sock_path = Path(tmp) / "run" / "ayugram-mcp.sock"
            srv = MockUnixRpcServer(sock_path)
            srv.start()
            try:
                client = bridge_mod.UnixRpcClient(sock_path)
                mcp = bridge_mod.McpStdioBridge(client)

                # NDJSON framing
                inp = io.BytesIO(b'{"jsonrpc":"2.0","id":1,"method":"ping"}\n')
                out = io.BytesIO()
                self.assertEqual(bridge_mod.serve_stdio(mcp, inp, out), 0)
                decoded = json.loads(out.getvalue().decode("utf-8").strip())
                self.assertEqual(decoded, {"jsonrpc": "2.0", "id": 1, "result": {}})

                # Content-Length framing
                body = b'{"jsonrpc":"2.0","id":2,"method":"ping"}'
                framed_in = io.BytesIO(f"Content-Length: {len(body)}\r\n\r\n".encode("ascii") + body)
                framed_out = io.BytesIO()
                self.assertEqual(bridge_mod.serve_stdio(mcp, framed_in, framed_out), 0)
                raw = framed_out.getvalue()
                self.assertTrue(raw.startswith(b"Content-Length: "))
                header, resp_body = raw.split(b"\r\n\r\n", 1)
                self.assertEqual(json.loads(resp_body.decode("utf-8"))["id"], 2)
            finally:
                srv.stop()

    def test_offline_socket_graceful_error(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp) / "offline"
            d.mkdir(mode=0o700)
            os.chmod(d, 0o700)
            client = bridge_mod.UnixRpcClient(d / "ayugram-mcp.sock")
            mcp = bridge_mod.McpStdioBridge(client)
            resp = mcp.handle_message({
                "jsonrpc": "2.0",
                "id": 9,
                "method": "tools/call",
                "params": {"name": "list_chats", "arguments": {}},
            })
            self.assertTrue(resp["result"]["isError"])
            self.assertIn("offline", resp["result"]["structuredContent"]["error"].lower())


if __name__ == "__main__":
    unittest.main()
