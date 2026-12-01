"""Loopback-only fault relay for one owned Redis INCR."""
from contextlib import closing
import select
import socket
import socketserver
from threading import Event, Lock, Thread


KEY = b"xredis-owned-sentinel-lost-reply"
REQUEST = b"*2\r\n$4\r\nINCR\r\n$" + str(len(KEY)).encode("ascii") + b"\r\n" + KEY + b"\r\n"
REPLY = b":1\r\n"


class ReplyLoss(socketserver.ThreadingTCPServer):
    allow_reuse_address = True

    def __init__(self, endpoint, upstream):
        self.upstream = ("127.0.0.1", upstream)
        self.stopping = Event()
        self.arrived = Event()
        self.gate = Lock()
        self.requests = 0
        self.reply = b""
        self.error = None
        super().__init__(endpoint, ReplyHandler)
        self.thread = Thread(target=self.serve_forever, kwargs={"poll_interval": 0.05})
        self.thread.start()

    def relay(self, peer):
        try:
            upstream = socket.create_connection(self.upstream, timeout=1)
        except (ConnectionResetError, ConnectionRefusedError):
            return  # Discovery may reconnect after the primary exits.

        with closing(upstream):
            peer.settimeout(1)
            partial = b""
            held = bytearray()
            suppress = False
            while not self.stopping.is_set():
                sockets, _, _ = select.select([peer, upstream], [], [], 0.05)
                for source in sockets:
                    data = source.recv(65536)
                    if not data:
                        return
                    if source is peer:
                        candidate = partial + data
                        mutations = candidate.count(REQUEST)
                        if mutations:
                            suppress = True
                            with self.gate:
                                self.requests += mutations
                                if self.requests != 1:
                                    raise AssertionError("duplicate old mutation on relay")
                        partial = candidate[-(len(REQUEST) - 1):]
                        upstream.sendall(data)
                    elif suppress:
                        held.extend(data)
                        if not REPLY.startswith(held):
                            raise AssertionError(f"unexpected held reply {held!r}")
                        if held == REPLY:
                            with self.gate:
                                self.reply = bytes(held)
                            self.arrived.set()
                    else:
                        peer.sendall(data)

    def wait(self):
        assert self.arrived.wait(15), "the owned Redis peer never completed the held reply"
        return self.evidence()

    def evidence(self):
        with self.gate:
            assert self.error is None, self.error
            assert self.requests == 1 and self.reply == REPLY
            return {"forwarded_mutations": self.requests, "withheld_reply_hex": self.reply.hex()}

    def close(self):
        self.stopping.set()
        self.shutdown()
        self.thread.join()
        self.server_close()


class ReplyHandler(socketserver.BaseRequestHandler):
    def handle(self):
        try:
            self.server.relay(self.request)
        except (BrokenPipeError, ConnectionResetError):
            pass  # Either owned connection may retire before the other.
        except (AssertionError, OSError) as error:
            with self.server.gate:
                self.server.error = str(error)
            self.server.arrived.set()
