# SPDX-License-Identifier: MPL-2.0
"""Verify the documented CAD agent package and local MCP response snapshots."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import stat


# The reviewed manifest pins the instruction bytes and the tool contract.
MANIFEST_SHA256 = "789af3595d9a868ee0fafdc21ce6b1c874b32607f5d9b178ac11fb9f864fc879"
PACKAGE_ENTRIES = {"manifest.json", "SKILL.md"}
SNAPSHOT_LIMIT = 2 * 1024 * 1024


def read_regular_file(path, limit):
    if not stat.S_ISREG(path.lstat().st_mode):
        raise ValueError("expected a regular file")
    flags = os.O_RDONLY | getattr(os, "O_NOFOLLOW", 0) | getattr(os, "O_NONBLOCK", 0)
    flags |= getattr(os, "O_BINARY", 0)
    with os.fdopen(os.open(path, flags), "rb") as stream:
        if not stat.S_ISREG(os.fstat(stream.fileno()).st_mode):
            raise ValueError("expected a regular file")
        data = stream.read(limit + 1)
    if len(data) > limit:
        raise ValueError("file is too large")
    return data


def unique_object(pairs):
    obj = dict(pairs)
    if len(obj) != len(pairs):
        raise ValueError("duplicate JSON key")
    return obj


def reject_constant(_value):
    raise ValueError("non-JSON constant")


def read_mcp_result(path):
    data = read_regular_file(path, SNAPSHOT_LIMIT)
    response = json.loads(data.decode("utf-8"), object_pairs_hook=unique_object, parse_constant=reject_constant)
    if (not isinstance(response, dict) or response.get("jsonrpc") != "2.0"
            or type(response.get("id")) not in (str, int) or "error" in response
            or not isinstance(response.get("result"), dict)):
        raise ValueError("expected an MCP JSON-RPC result")
    return response["result"]


def same_input_schema(schema, expected):
    if not isinstance(schema, dict) or not isinstance(schema.get("properties"), dict):
        return False
    properties = schema["properties"]
    if not all(isinstance(value, dict) for value in properties.values()):
        return False

    # Ignore descriptions and normalize the omitted empty "required" in commands.list.
    shape = {key: value for key, value in schema.items() if key != "description"}
    shape.setdefault("required", [])
    shape["properties"] = {
        name: {key: value for key, value in prop.items() if key != "description"}
        for name, prop in properties.items()
    }
    return shape == expected


def matches_tool(tool, expected):
    annotations = tool.get("annotations")
    return (isinstance(annotations, dict)
            and all(annotations.get(key) is value for key, value in expected["annotations"].items())
            and same_input_schema(tool.get("inputSchema"), expected["inputSchema"]))


def result(status, code=2, **details):
    return code, dict(status=status, **details)


def check_mcp(manifest, initialize_path, tools_path):
    try:
        initialize = read_mcp_result(initialize_path)
        catalog = read_mcp_result(tools_path)
    except (OSError, ValueError, RecursionError):
        return result("invalid_handshake")

    compatibility = manifest["compatibility"]
    server = initialize.get("serverInfo")
    if (not isinstance(server, dict) or server.get("name") != compatibility["serverName"]
            or server.get("version") not in compatibility["breezeCAD"]):
        return result("incompatible_breezecad")
    if initialize.get("protocolVersion") not in compatibility["mcpProtocol"]:
        return result("incompatible_mcp")
    capabilities = initialize.get("capabilities")
    if not isinstance(capabilities, dict) or not isinstance(capabilities.get("tools"), dict):
        return result("invalid_handshake")

    tools = catalog.get("tools")
    if (not isinstance(tools, list) or "nextCursor" in catalog
            or any(not isinstance(tool, dict) or not isinstance(tool.get("name"), str) for tool in tools)):
        return result("invalid_handshake")

    missing = []
    incompatible = []
    for expected in manifest["tools"]:
        name = expected["name"]
        matching = [tool for tool in tools if tool["name"] == name]
        if not matching:
            missing.append(name)
        elif len(matching) != 1 or not matches_tool(matching[0], expected):
            incompatible.append(name)

    if missing:
        return result("missing_tools", tools=missing)
    if incompatible:
        return result("incompatible_tools", tools=incompatible)
    return result("compatible", code=0, tools=[tool["name"] for tool in manifest["tools"]])


def verify(args):
    try:
        if not stat.S_ISDIR(args.package.lstat().st_mode):
            return result("unsafe_package_file")
        if {entry.name for entry in args.package.iterdir()} != PACKAGE_ENTRIES:
            return result("unexpected_package_entries")
        manifest_bytes = read_regular_file(args.package / "manifest.json", 16 * 1024)
        if hashlib.sha256(manifest_bytes).hexdigest() != MANIFEST_SHA256:
            return result("unknown_package")
        manifest = json.loads(manifest_bytes)
        skill = read_regular_file(args.package / "SKILL.md", 64 * 1024)
    except (OSError, ValueError):
        return result("unsafe_package_file")

    if hashlib.sha256(skill).hexdigest() != manifest["files"]["SKILL.md"]:
        return result("content_mismatch")

    approval = f"{manifest['id']}@{manifest['version']}:sha256:{MANIFEST_SHA256}"
    if args.approve is None:
        return result("review_required", code=3, approval=approval)
    if args.approve != approval:
        return result("consent_mismatch")
    if args.initialize is None or args.tools_list is None:
        return result("handshake_required")
    return check_mcp(manifest, args.initialize, args.tools_list)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("package", type=Path, help="directory with the candidate manifest.json and SKILL.md")
    parser.add_argument("--initialize", type=Path, help="local MCP initialize response as JSON")
    parser.add_argument("--tools-list", type=Path, help="local MCP tools/list response as JSON")
    parser.add_argument("--approve", help="approval value confirmed by the operator after review")
    code, response = verify(parser.parse_args())
    print(json.dumps(response))
    return code


if __name__ == "__main__":
    raise SystemExit(main())
