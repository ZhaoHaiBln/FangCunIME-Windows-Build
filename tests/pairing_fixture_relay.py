"""One-room, loopback-only HTTPS pairing and ntfy fixture for the installed Windows UI.

Clients implement and check signatures and encrypt/decrypt on either side. This fixture
models authorization, invitation state, and transport. It does not run the deployed relay.
"""
from base64 import urlsafe_b64decode, urlsafe_b64encode
from contextlib import contextmanager
from hashlib import sha256
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import secrets
import ssl
import threading
import time
from urllib.parse import parse_qs, urlsplit


def digest(token):
    return urlsafe_b64encode(sha256(token.encode()).digest()).decode().rstrip("=")


def decode_manifest(value):
    part = value.split(".")[1]
    return json.loads(urlsafe_b64decode(part + "=" * (-len(part) % 4)))


class Rejection(Exception):
    def __init__(self, status):
        self.status = status


class Session:
    def __init__(self, bootstrap_token):
        self.bootstrap = digest(bootstrap_token)
        self.owner = None
        self.topic = None
        self.credentials = set()
        self.history = []
        self.invitations = {}
        self.events = []
        self.lock = threading.Lock()
        self.stopped = threading.Event()

    def control(self, method, route, query, bearer, data):
        if method == "POST" and route == "bootstrap":
            if bearer != self.bootstrap:
                raise Rejection(403)
            if self.history and data["manifest"] != self.history[0]:
                raise Rejection(409)
            if not self.history:
                self.history.append(data["manifest"])
                self.topic = decode_manifest(data["manifest"])["topic"]
                self.owner = data["credentialHash"]
                self.credentials.add(self.owner)
            return {"ok": True}
        if method == "POST" and route == "claim":
            invitation = self.invitation(data["id"])
            if not secrets.compare_digest(invitation["auth"], data["auth"]):
                raise Rejection(403)
            if invitation["state"] == "claimed" and invitation["claim"] == data:
                return {"ok": True}
            if invitation["state"] != "open":
                raise Rejection(409)
            invitation.update(state="claimed", claim=data)
            return {"ok": True}
        pieces = route.split("/")
        if pieces[0] == "join" and len(pieces) > 1:
            invitation = self.invitation(pieces[1])
            if not invitation["claim"] or invitation["claim"]["credentialHash"] != bearer:
                raise Rejection(403)
            if method == "GET" and len(pieces) == 2:
                return {"manifest": invitation.get("manifest"), "state": invitation["state"]}
            if method == "POST" and pieces[2:] == ["ack"] and invitation["state"] == "committed":
                invitation["acknowledged"] = True
                return {"ok": True}
            raise Rejection(409)
        if bearer not in self.credentials:
            raise Rejection(401)
        if method == "GET" and route == "state":
            after = int(query.get("after", ["0"])[0])
            return {"changes": self.history[after:], "epoch": len(self.history)}
        if bearer != self.owner:
            raise Rejection(403)
        if method == "POST" and route == "invitations":
            self.invitations[data["id"]] = dict(data, state="open", claim=None,
                                                 acknowledged=False)
            return {"ok": True}
        if pieces[0] == "invitations" and len(pieces) >= 2:
            invitation = self.invitation(pieces[1])
            if method == "POST" and pieces[2:] == ["cancel"]:
                invitation["state"] = "cancelled"
                return {"ok": True}
            if method == "GET" and len(pieces) == 2:
                return {key: invitation[key] for key in ("claim", "state", "acknowledged")}
        if method == "POST" and route == "commit":
            invitation = self.invitation(data["id"])
            if invitation["state"] != "claimed":
                raise Rejection(409)
            self.history.append(data["manifest"])
            self.topic = decode_manifest(data["manifest"])["topic"]
            self.credentials.add(invitation["claim"]["credentialHash"])
            invitation.update(state="committed", manifest=data["manifest"])
            return {"ok": True}
        raise Rejection(404)

    def invitation(self, identifier):
        invite = self.invitations.get(identifier)
        if not invite or invite["state"] == "cancelled" or (
                invite["state"] != "committed" and invite["expires"] < time.time()):
            raise Rejection(410)
        return invite

    def events_since(self, since):
        for i, event in enumerate(self.events):
            if event["id"] == since:
                return self.events[i + 1:]
        if since.isdigit():
            return [event for event in self.events if event["time"] >= int(since)]
        return self.events[:]


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def respond(self, status, data=b"", content_type="application/json"):
        if not isinstance(data, bytes):
            data = json.dumps(data, separators=(",", ":")).encode()
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        self.dispatch()

    def do_POST(self):
        self.dispatch()

    def dispatch(self):
        s = self.server.session
        try:
            url = urlsplit(self.path)
            query = parse_qs(url.query)
            if self.command == "GET" and url.path in ("/health", "/pair/v2/health"):
                return self.respond(200, {"v": 2})
            length = int(self.headers.get("Content-Length", "0"))
            if not 0 <= length <= 131072:
                raise Rejection(413)
            raw = self.rfile.read(length)
            data = json.loads(raw) if raw else {}
            header = self.headers.get("Authorization", "")
            bearer = digest(header[7:]) if header.startswith("Bearer ") else None
            if url.path.startswith("/pair/v2/"):
                with s.lock:
                    reply = s.control(self.command, url.path[len("/pair/v2/"):], query, bearer, data)
                return self.respond(200, reply)
            path = url.path.strip("/").split("/")
            since = query.get("since", [""])[0]
            with s.lock:
                if bearer not in s.credentials or path[0] != s.topic:
                    raise Rejection(403)
                if self.command == "POST" and len(path) == 1:
                    if length > 4096 or data["v"] != 2:
                        raise Rejection(400)
                    event = {"event": "message", "id": secrets.token_hex(6),
                             "topic": s.topic, "time": int(time.time()), "message": raw.decode()}
                    s.events.append(event)
                    return self.respond(200, event)
                if self.command == "GET" and path[1:] == ["json"]:
                    rows = b"".join(json.dumps(e).encode() + b"\n" for e in s.events_since(since))
                    return self.respond(200, rows, "application/x-ndjson")
            if self.command != "GET" or path[1:] != ["sse"]:
                raise Rejection(404)
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.end_headers()
            while not s.stopped.is_set():
                with s.lock:
                    events = s.events_since(since)
                self.wfile.write(b": heartbeat\n\n")
                for event in events:
                    self.wfile.write(b"data: " + json.dumps(event).encode() + b"\n\n")
                    since = event["id"]
                self.wfile.flush()
                s.stopped.wait(.2)
        except Rejection as error:
            self.respond(error.status)
        except (ValueError, KeyError, IndexError, TypeError):
            self.respond(400)
        except (OSError, ssl.SSLError):
            pass


@contextmanager
def running_relay(cert_path, key_path, bootstrap_token):
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(cert_path, key_path)
    with ThreadingHTTPServer(("127.0.0.1", 443), Handler) as server:
        server.session = Session(bootstrap_token)
        server.socket = context.wrap_socket(server.socket, server_side=True)
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            yield server.session
        finally:
            server.session.stopped.set()
            server.shutdown()
            thread.join()
