"""Клієнт LSP для наскрізних перевірок (e2e.py, e2e_docs.py): перший аргумент — <каталог збирання>/lscode."""
import json, os, subprocess, sys, threading, time

LSCODE = os.path.realpath(sys.argv[1])
fails = 0


def check(cond, what):
    global fails
    print(("ok   " if cond else "FAIL ") + what)
    if not cond:
        fails += 1


class Lsp:
    def __init__(self, cwd):
        self.p = subprocess.Popen([LSCODE], stdin=subprocess.PIPE, stdout=subprocess.PIPE, cwd=cwd)
        self.nid = 0
        self.notes = []

    def _send(self, msg):
        body = json.dumps(msg).encode()
        self.p.stdin.write(b"Content-Length: %d\r\n\r\n" % len(body) + body)
        self.p.stdin.flush()

    def _read(self):
        hdr = b""
        while not hdr.endswith(b"\r\n\r\n"):
            c = self.p.stdout.read(1)
            if not c:
                raise EOFError
            hdr += c
        n = int(hdr.split(b"Content-Length:")[1].split(b"\r\n")[0])
        return json.loads(self.p.stdout.read(n))

    def notify(self, method, params):
        self._send({"jsonrpc": "2.0", "method": method, "params": params})

    def req(self, method, params):
        self.nid += 1
        self._send({"jsonrpc": "2.0", "id": self.nid, "method": method, "params": params})
        while True:
            m = self._read()
            if "method" in m:
                if "id" in m:   # запит сервера (workDoneProgress/create)
                    self._send({"jsonrpc": "2.0", "id": m["id"], "result": None})
                self.notes.append(m)
                continue
            if m.get("id") == self.nid:
                return m

    def wait_progress_end(self, timeout=300):
        t0 = time.time()
        while time.time() - t0 < timeout:
            for m in self.notes:
                if m["method"] == "$/progress" and m["params"]["value"]["kind"] == "end":
                    self.notes.remove(m)
                    return m["params"]["value"]
            m = self._read()
            if "method" in m:
                if "id" in m:
                    self._send({"jsonrpc": "2.0", "id": m["id"], "result": None})
                self.notes.append(m)
        return None

    def wait_state(self, timeout=300):
        """Наступна $/lscode/state; усе, що прийшло до неї, лишається в notes. Нема за timeout — сервер зупинено, EOFError."""
        t = threading.Timer(timeout, self.p.kill)
        t.start()
        try:
            return self._wait_state(timeout)
        finally:
            t.cancel()

    def _wait_state(self, timeout):
        t0 = time.time()
        while time.time() - t0 < timeout:
            for m in self.notes:
                if m["method"] == "$/lscode/state":
                    self.notes.remove(m)
                    return m["params"]
            m = self._read()
            if "method" in m:
                if "id" in m:
                    self._send({"jsonrpc": "2.0", "id": m["id"], "result": None})
                self.notes.append(m)
        return None

    def close(self):
        self.req("shutdown", None)
        self.notify("exit", None)
        return self.p.wait(5)


def uri(p):
    return "file://" + p


def init(cwd, params=None):
    l = Lsp(cwd)
    base = {"processId": None, "capabilities": {"window": {"workDoneProgress": True},
                                                "general": {"positionEncodings": ["utf-8"]}}}
    base.update(params or {})
    return l, l.req("initialize", base)


def err_of(r):
    return r.get("error", {}).get("message", "") if "error" in r else ""
