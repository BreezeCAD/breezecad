"""Install the official local MCP module through Settings on the CI display."""
import base64
import json
import math
import os
from pathlib import Path
import shutil
import subprocess
import time
from urllib.error import HTTPError
from urllib.parse import urlsplit
from urllib.request import build_opener, HTTPRedirectHandler, ProxyHandler, Request

from bench import BenchError, check


def chooser(b):
    return b._x("search", "--onlyvisible", "--name", "^Установить модуль$").stdout.split()


def wait_for(predicate, message, seconds=15):
    until = time.monotonic() + seconds
    while time.monotonic() < until:
        value = predicate()
        if value:
            return value
        time.sleep(0.15)
    check(False, message)


def select_package(b, path):
    b.click("module:install", window="##settings")
    window, = wait_for(lambda: chooser(b), "native module picker did not open")
    b._x("windowfocus", "--sync", window, check=True)
    time.sleep(0.5)
    b._x("key", "--clearmodifiers", "ctrl+l", check=True)
    time.sleep(0.5)
    b._x("key", "--clearmodifiers", "ctrl+a", check=True)
    b._x("type", "--clearmodifiers", "--delay", "35", "--", str(path), check=True)
    time.sleep(0.5)
    b._x("key", "--clearmodifiers", "Return", check=True)
    time.sleep(1.5)
    if window in chooser(b):
        b._x("key", "--clearmodifiers", "Return", check=True)
    try:
        wait_for(lambda: not chooser(b), f"native picker did not accept {path.name}")
    except BenchError:
        snap = subprocess.run(["import", "-window", window, "-resize", "650x", "-colors", "64", "png:-"],
                              env=dict(os.environ, DISPLAY=b.display), capture_output=True, timeout=5)
        if snap.returncode == 0:
            encoded = base64.b64encode(snap.stdout).decode("ascii")
            for offset in range(0, len(encoded), 4000):
                print("MCP picker PNG: " + encoded[offset:offset + 4000], flush=True)
        raise
    b.settle()


class NoRedirects(HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        return None


def open_mcp(path):
    endpoint = json.loads(path.read_text(encoding="utf-8"))
    url = endpoint["url"]
    address = urlsplit(url)
    check(address.scheme == "http" and address.hostname == "127.0.0.1"
          and address.port == endpoint["port"] and address.path == "/mcp"
          and not (address.username or address.password or address.query or address.fragment),
          "module did not advertise the expected loopback endpoint")
    token = endpoint["token"]
    check(len(token) >= 16, "module did not issue an authorization token")
    client = build_opener(ProxyHandler({}), NoRedirects())
    request_id = 0

    def rpc(method, params, auth=True, origin=False, notification=False):
        nonlocal request_id
        request_id += 1
        headers = {"Content-Type": "application/json"}
        if auth:
            headers["Authorization"] = "Bearer " + token
        if origin:
            headers["Origin"] = "https://example.invalid"
        message = {"jsonrpc": "2.0", "method": method, "params": params}
        if not notification:
            message["id"] = request_id
        payload = json.dumps(message).encode()
        try:
            with client.open(Request(url, data=payload, headers=headers), timeout=30) as response:
                if notification:
                    return response.status, None
                value = json.load(response)
                check(value.get("id") == request_id and "result" in value, f"unexpected MCP reply for {method}")
                return response.status, value["result"]
        except HTTPError as error:
            return error.code, None

    return rpc


def call(rpc, name, **args):
    status, result = rpc("tools/call", {"name": name, "arguments": args})
    check(status == 200 and not result.get("isError"), f"MCP tool {name} failed, HTTP {status}")
    return json.loads(result["content"][0]["text"])


def run(new):
    b = new(settings={"language": "ru", "uiScale": 1.0}, env={"XDG_CURRENT_DESKTOP": "GNOME"})
    source = Path(os.environ["BZ_MCP_TEST_PACKAGE"])
    documents = b.home / "Documents"
    documents.mkdir(exist_ok=True)
    module = documents / source.name
    shutil.copyfile(source, module)
    endpoint = b.home / ".config" / "breezecad" / "mcp" / "connection.json"
    check(not endpoint.exists(), "MCP ran before any explicit installation")
    b.click("shell:main-menu")
    b.click("shell:settings")
    b.click("seg:settings-tab|Модули", window="##settings")
    bad = documents / "invalid.bzmod"
    bad.write_text("not a module archive", encoding="utf-8")
    select_package(b, bad)
    notes = b.state()["notes"]
    check(any(note["kind"] == "error" and "не ZIP" in note["text"] for note in notes),
          "the invalid archive did not produce the expected UI refusal")
    check(not endpoint.exists(), "a rejected archive activated MCP")
    print("MCP UI: native picker selected the invalid archive and the application refused it", flush=True)
    select_package(b, module)
    notes = b.state()["notes"]
    check(any(note["kind"] == "success" and "установлен и работает" in note["text"] for note in notes),
          "Settings did not confirm the successful module installation")
    check(endpoint.is_file(), "installed module did not write its loopback endpoint")
    app_window = b._x("search", "--onlyvisible", "--name", "BreezeCAD", check=True).stdout.split()[0]
    b._x("windowfocus", "--sync", app_window, check=True)
    b.key("Escape")
    b.gone("module:install", window="##settings")
    print("MCP UI: invalid archive refused, Settings confirmed the official package started", flush=True)

    rpc = open_mcp(endpoint)
    status, init = rpc("initialize", {"protocolVersion": "2024-11-05", "capabilities": {},
                                     "clientInfo": {"name": "BreezeCAD CI", "version": "1"}})
    check(status == 200 and init["serverInfo"]["name"] == "breezecad", "wrong MCP server")
    check(rpc("notifications/initialized", {}, notification=True)[0] == 202, "MCP notification not acknowledged")
    status, listed = rpc("tools/list", {})
    names = {tool["name"] for tool in listed["tools"]}
    check(status == 200 and {"feature_extrude", "part_properties"} <= names, "required MCP tools are missing")

    b.run("app.new_part")
    sketch = b.run("sketch.create", plane="XY")["id"]
    b.run("sketch.add", sketch=sketch, items=[{"type": "rectangle", "center": [0, 0], "width": 20, "height": 30}])
    before = b.run("part.tree")
    args = {"sketch": sketch, "distance": 7}
    request = {"name": "feature_extrude", "arguments": args}
    check(rpc("tools/call", request, auth=False)[0] == 401, "missing authorization did not produce HTTP 401")
    check(rpc("tools/call", request, origin=True)[0] == 403, "browser origin did not produce HTTP 403")
    check(b.run("part.tree") == before, "a rejected request changed the model")
    call(rpc, "feature_extrude", **args)
    properties = call(rpc, "part_properties")
    check(properties["bodies"] == 1, "expected one solid")
    check(math.isclose(properties["volume_mm3"], 20 * 30 * 7, rel_tol=0, abs_tol=1e-6),
          f"unexpected volume {properties['volume_mm3']}")
    check(math.dist(properties["size_mm"], (20, 30, 7)) < 1e-6, f"unexpected extent {properties['size_mm']}")
    print(f"MCP local: {len(names)} listed; 401 / 403 refused; feature_extrude and part_properties passed: "
          f"{properties['volume_mm3']:.6f} mm^3, 20 × 30 × 7 mm", flush=True)
