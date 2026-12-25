"""Exercise a native xwork consumer across forced exit, journal recovery and compaction."""
import argparse
import json
import os
import subprocess
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

PROTOCOLS = ("responses", "chat", "messages")
COMMAND = (["cmd", "/d", "/c", "echo x>>once.txt & type trace.txt & echo diagnostic 1>&2 & exit /b 7"]
           if os.name == "nt" else ["sh", "-c", "echo x >> once.txt; cat trace.txt; echo diagnostic >&2; exit 7"])
SEALED = "sealed-fixture-opaque"
MARK = "RANGE-MARK-HELLO"
TRACE = b"a"*65536 + MARK.encode() + b"b"*(65536-len(MARK))


def init_workspace(ws):
    ws.mkdir(exist_ok=True)
    (ws/"seed.txt").write_bytes(b"original-seed\n")
    (ws/"trace.txt").write_bytes(TRACE)
    for i in range(14):
        (ws/f"history-{i}.txt").write_bytes(("".join(
            f"{i:04} line {j:04} stable observed page content\n" for j in range(320))).encode())


def response(protocol, step, calls=(), text="complete", usage=512):
    chat_calls, items, blocks = [], [], []
    if step == 1:
        items = [dict(type="reasoning", id="rs_fixture", summary=[], encrypted_content=SEALED),
                 dict(type="message", role="assistant", phase="commentary",
                      content=[dict(type="output_text", text="Inspecting the build")])]
        blocks = [dict(type="thinking", thinking="check the evidence", signature=SEALED),
                  dict(type="redacted_thinking", data="sealed-fixture-redacted"),
                  dict(type="text", text="Inspecting the build")]
    for cid, name, args in calls:
        raw = json.dumps(args, separators=(",", ":"))
        items.append(dict(type="function_call", call_id=cid, name=name, arguments=raw))
        blocks.append(dict(type="tool_use", id=cid, name=name, input=args))
        chat_calls.append(dict(type="function", id=cid, function=dict(name=name, arguments=raw)))
    if not calls:
        items.append(dict(type="message", role="assistant", phase="final_answer",
                          content=[dict(type="output_text", text=text)]))
        blocks.append(dict(type="text", text=text))
    common = dict(id=f"fixture{step}", model="fixture-local")
    if protocol == "responses":
        return dict(**common, object="response", status="completed", output=items,
                    usage=dict(input_tokens=usage, output_tokens=12, total_tokens=usage+12))
    if protocol == "messages":
        return dict(**common, type="message", role="assistant", content=blocks,
                    stop_reason="tool_use" if calls else "end_turn", usage=dict(input_tokens=usage, output_tokens=12))
    message = dict(role="assistant", content=None if calls else text)
    if calls:
        message["tool_calls"] = chat_calls
    if step == 1:
        message["content"] = "Inspecting the build"
        message["reasoning_content"] = "check the evidence"
        message["reasoning_details"] = [{"type":"reasoning.encrypted","data":SEALED}]
        chat_calls[0]["extra_content"] = {"google":{"thought_signature": "sealed-fixture-google"}}
    return dict(**common, object="chat.completion", choices=[dict(index=0, message=message,
                finish_reason="tool_calls" if calls else "stop")],
                usage=dict(prompt_tokens=usage, completion_tokens=12, total_tokens=usage+12))


def payloads(protocol, request):
    result = {}
    def add(call, value):
        assert call not in result, ("duplicate tool result", call)
        result[call] = value

    for m in request["input" if protocol == "responses" else "messages"]:
        if m.get("type") == "function_call_output":
            add(m["call_id"], m["output"])
        elif m.get("role") == "tool":
            add(m["tool_call_id"], m["content"])
        elif isinstance(m.get("content"), list):
            for part in m["content"]:
                if part.get("type") == "tool_result":
                    add(part["tool_use_id"], part["content"])
    for key, val in list(result.items()):
        if isinstance(val, list):
            result[key] = "".join(x["text"] for x in val if x["type"]=="text")
    return result


def first_pair():
    return [("read-first","read",dict(path="seed.txt")), ("exec-first","exec",dict(argv=COMMAND))]


def page(path, call):
    return [(call,"read",dict(path=path,offset=65536,max_bytes=128))]


def check_native(protocol, request):
    raw = json.dumps(request, ensure_ascii=False)
    assert raw.count(SEALED)==1, (protocol,"missing native replay",raw[-500:])
    if protocol == "responses":
        items = request["input"]
        index = next(i for i,item in enumerate(items) if item.get("type")=="reasoning")
        assert [m["type"] for m in items[index:index+4]] == ["reasoning","message","function_call","function_call"]
        assert items[index+1]["phase"]=="commentary"
    elif protocol == "messages":
        parts = next(m["content"] for m in request["messages"] if m["role"]=="assistant")
        assert [p["type"] for p in parts] == ["thinking","redacted_thinking","text","tool_use","tool_use"],parts
        assert parts[0]["signature"]==SEALED and parts[1]["data"]=="sealed-fixture-redacted"
    else:
        assert raw.count("sealed-fixture-google")==1


class Peer(BaseHTTPRequestHandler):
    def log_message(self,*_):
        pass

    def do_POST(self):
        fixture = self.server.fixture
        try:
            request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            fixture.requests.append(request)
            body = json.dumps(fixture.answer(request)).encode()
            self.send_response(200)
            self.send_header("Content-Type","application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        except Exception as exc:
            fixture.failure = exc
            self.send_error(400)


class Scenario:
    def __init__(self, protocol, root):
        self.protocol, self.root = protocol, root
        self.requests, self.failure = [], None
        self.locator, self.history = None, 0
        self.phase = "start"

    def answer(self, req):
        n = len(self.requests)
        visible = payloads(self.protocol,req)
        calls = []
        usage = 512
        if self.phase == "start":
            assert n==1, "model request escaped before forced exit"
            calls = first_pair()
        elif self.phase == "resume":
            check_native(self.protocol, req)
            assert list(visible)[:2]==["read-first","exec-first"]
            for name in ("read","exec"):
                assert visible[name+"-first"].encode()==(self.root/(name+".before")).read_bytes(),name
            output = visible["exec-first"]
            assert len(output.encode())<=6144 and "diagnostic" in output and MARK not in output
            assert "original-seed" in visible["read-first"] and "modified-seed" not in visible["read-first"]
            meta = json.loads(output[output.index("{"):])
            assert meta["exit_code"]==7,meta.keys()
            self.locator = meta["stdout"]["path"]
            assert self.locator.startswith("@results/process/")
            if n==2:
                calls = page(self.locator,"range-a")
            else:
                assert n==3 and MARK in visible["range-a"], str(visible.get("range-a"))[:250]
        elif self.phase=="extend":
            check_native(self.protocol, req)
            assert MARK in visible["range-a"]
            if self.history < 14:
                i = self.history
                calls = [(f"h{i}","read",dict(path=f"history-{i}.txt",max_bytes=16384))]
                self.history += 1
            if self.history>=12: usage=51000
        elif self.phase=="again":
            if not visible.get("range-b"):
                calls=page(self.locator,"range-b")
            else:
                assert MARK in visible["range-b"]
        else:
            assert '"name": "exec"' not in json.dumps(req["tools"])
            if "revoked" not in visible:
                calls=[("revoked","exec",dict(argv=COMMAND))]
            else:
                assert "status: error" in visible["revoked"],visible["revoked"][:180]
        return response(self.protocol,n,calls,usage=usage)


def assert_prefix(protocol, requests):
    key="input" if protocol=="responses" else "messages"
    for i,(a,b) in enumerate(zip(requests,requests[1:])):
        for name in (a.keys() | b.keys()) - {key}:
            assert a.get(name)==b.get(name),(protocol,i,name)
        old,new=a[key],b[key]
        assert new[:len(old)]==old, (protocol,i,"prefix",next((j for j,(x,y) in enumerate(zip(old,new)) if x!=y),-1))


def exercise(exe, protocol):
    with tempfile.TemporaryDirectory(prefix="xwork-continuity-") as tmp:
        root=Path(tmp)
        (root/"store").mkdir()
        (root/"continuity.fixture").touch()
        init_workspace(root/"ws")
        scenario = Scenario(protocol,root)
        with ThreadingHTTPServer(("127.0.0.1",0),Peer) as server:
            server.fixture = scenario
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            def run(phase,code=0):
                scenario.phase=phase
                proc=subprocess.run([str(exe),"--continuity",str(server.server_port),protocol,phase],
                    cwd=tmp,capture_output=True,timeout=45)
                if scenario.failure:raise scenario.failure
                assert proc.returncode==code,(protocol,phase,proc.returncode,proc.stderr[-500:],proc.stdout[-300:])
            try:
                run("start",77)
                assert len(scenario.requests)==1
                (root/"ws/seed.txt").write_bytes(b"modified-seed\n")
                (root/"ws/trace.txt").write_bytes(b"changed\n")
                run("resume")
                run("extend")
                before=len(scenario.requests)
                assert before==18, before
                assert_prefix(protocol,scenario.requests[:before])
                results=payloads(protocol,scenario.requests[-1])
                size=sum(len(v.encode()) for k,v in results.items() if k.startswith("h"))
                assert list(results) == ["read-first", "exec-first", "range-a",
                                         *(f"h{i}" for i in range(14))]
                assert size>98304,size
                run("fault")
                run("compact")
                run("again")
                run("revoke")
                assert len(scenario.requests)==before+4
                assert (root/"ws/once.txt").read_text().strip()=="x"
                assert (root/"store"/scenario.locator[9:]).read_bytes()==TRACE
                assert SEALED not in json.dumps(scenario.requests[before])
                assert all(json.dumps(r).count("Inspect the seed and run the isolated test.") == 1
                           for r in scenario.requests[:before])
                assert_prefix(protocol, scenario.requests[before:before+2])
                print("PASS",protocol,len(scenario.requests),"requests,",size,"stable history bytes",flush=True)
            finally:
                server.shutdown()
                thread.join(3)
        return scenario.requests


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe",type=Path,required=True)
    parser.add_argument("--protocol",choices=PROTOCOLS)
    args=parser.parse_args()
    for p in ([args.protocol] if args.protocol else PROTOCOLS):
        exercise(args.exe.resolve(),p)
