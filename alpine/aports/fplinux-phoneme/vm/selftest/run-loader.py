#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Exercise Loader named resources and recursive external references."""

import os
import socketserver
import struct
import subprocess
import sys
import threading
import zipfile
import zlib
from pathlib import Path
from typing import cast
from urllib.parse import unquote

SIGNATURE = b"\xabJSR184\xbb\r\n\x1a\n"
PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"


def u32(value: int) -> bytes:
    """Encode one little-endian M3G UInt32."""
    return struct.pack("<I", value & 0xFFFFFFFF)


def chunk(kind: int, payload: bytes) -> bytes:
    """Encode one M3G object chunk."""
    return bytes([kind]) + u32(len(payload)) + payload


def prefix(uid: int = 0) -> bytes:
    """Encode the Object3D prefix with no tracks or user parameters."""
    return u32(uid) + u32(0) + u32(0)


def transformable() -> bytes:
    """Encode default Transformable flags."""
    return b"\x00\x00"


def node() -> bytes:
    """Encode default Node fields."""
    return bytes([1, 1, 255]) + u32(0xFFFFFFFF) + b"\x00"


def group(uid: int = 0, children: tuple[int, ...] = ()) -> bytes:
    """Encode one Group node."""
    payload = prefix(uid) + transformable() + node() + u32(len(children))
    return chunk(9, payload + b"".join(u32(child) for child in children))


def external(uri: str) -> bytes:
    """Encode one external-reference object."""
    return chunk(255, uri.encode("ascii") + b"\x00")


def sprite(uid: int, image_ref: int) -> bytes:
    """Encode one Sprite3D with a full crop."""
    payload = prefix(uid) + transformable() + node() + u32(image_ref)
    payload += u32(0) + bytes([0]) + u32(0) + u32(0) + u32(1) + u32(1)
    return chunk(18, payload)


def section(objects: bytes, *, compress: bool = False) -> bytes:
    """Encode one M3G section, optionally with a compressed object block."""
    if not compress:
        total = 13 + len(objects)
        body = b"\x00" + u32(total) + u32(len(objects)) + objects
        return body + u32(zlib.adler32(body) & 0xFFFFFFFF)
    compressed = zlib.compress(objects)
    total = 13 + len(compressed)
    body = b"\x01" + u32(total) + u32(len(objects)) + compressed
    return body + u32(zlib.adler32(body) & 0xFFFFFFFF)


def m3g_file(
    sections: tuple[bytes, ...], *, has_external: bool, compressed: tuple[int, ...] = ()
) -> bytes:
    """Encode an M3G file from already encoded sections."""
    flag = b"\x01" if has_external else b"\x00"
    header_data = b"\x01\x00" + flag + b"\x00\x00\x00\x00" * 2 + b"test\x00"
    header_object = b"\x00" + u32(len(header_data)) + header_data
    header_section = section(header_object)
    encoded = b"".join(
        section(objects, compress=index in compressed) for index, objects in enumerate(sections)
    )
    size = len(SIGNATURE) + len(header_section) + len(encoded)
    header_data = b"\x01\x00" + flag + u32(size) + u32(size) + b"test\x00"
    header_object = b"\x00" + u32(len(header_data)) + header_data
    header_section = section(header_object)
    return SIGNATURE + header_section + encoded


def png_chunk(kind: bytes, payload: bytes) -> bytes:
    """Encode one PNG chunk."""
    return (
        struct.pack(">I", len(payload))
        + kind
        + payload
        + struct.pack(">I", zlib.crc32(kind + payload) & 0xFFFFFFFF)
    )


def stored_zlib(data: bytes) -> bytes:
    """Encode a zlib stream with one uncompressed block."""
    block = struct.pack("<BHH", 1, len(data), (~len(data)) & 0xFFFF) + data
    return b"\x78\x01" + block + struct.pack(">I", zlib.adler32(data) & 0xFFFFFFFF)


def rgb_png() -> bytes:
    """Return a 1x1 opaque red PNG."""
    header = struct.pack(">IIBBBBB", 1, 1, 8, 2, 0, 0, 0)
    pixels = b"\x00\xff\x00\x00"
    return (
        PNG_SIGNATURE
        + png_chunk(b"IHDR", header)
        + png_chunk(b"IDAT", stored_zlib(pixels))
        + png_chunk(b"IEND", b"")
    )


def fixtures() -> dict[str, bytes]:
    """Build the M3G and PNG assets shared by the classpath and HTTP cases."""
    child = m3g_file((group(44),), has_external=False)
    image = rgb_png()
    scene_objects = sprite(55, 3) + group(1, (2, 4))
    scene = m3g_file(
        (external("child.m3g") + external("../shared/tex"), scene_objects),
        has_external=True,
    )
    refs_only = m3g_file((external("child.m3g"),), has_external=True)
    absolute = m3g_file((external("/assets/child.m3g"),), has_external=True)
    multi = m3g_file((group(1), group(2)), has_external=False)
    refs_multi = m3g_file((external("multiroots.m3g"),), has_external=True)
    compressed = m3g_file((external("child.m3g"),), has_external=True, compressed=(0,))
    cycle_a = m3g_file((external("b.m3g"),), has_external=True)
    cycle_b = m3g_file((external("a.m3g"),), has_external=True)
    placement = m3g_file((group(1), external("child.m3g")), has_external=True)
    bad_flag = m3g_file((external("child.m3g"),), has_external=False)
    mixed = m3g_file((external("child.m3g") + group(1),), has_external=True)
    query = m3g_file((external("child.m3g?source=https://example.org"),), has_external=True)
    query_parent = m3g_file((external("?"),), has_external=True)
    escaped = m3g_file((external("blue%20car.png#preview"),), has_external=True)
    fragment = m3g_file((external("#preview"),), has_external=True)
    return {
        "assets/scene.m3g": scene,
        "assets/child.m3g": child,
        "assets/refs-only.m3g": refs_only,
        "assets/absolute.m3g": absolute,
        "assets/multiroots.m3g": multi,
        "assets/refs-multi.m3g": refs_multi,
        "assets/compressed.m3g": compressed,
        "cycle/a.m3g": cycle_a,
        "cycle/b.m3g": cycle_b,
        "bad/placement.m3g": placement,
        "bad/flag.m3g": bad_flag,
        "bad/mixed.m3g": mixed,
        "query/scene.m3g": query,
        "query/parent.m3g": query_parent,
        "assets/escaped.m3g": escaped,
        "assets/fragment.m3g": fragment,
        "assets/blue car.png": image,
        "shared/tex": image,
    }


class Peer(socketserver.StreamRequestHandler):
    """Serve the Loader fixtures, including MIME and status controls."""

    def handle(self) -> None:
        """Return one selected response for the request target."""
        request = self.rfile.readline().split()
        while self.rfile.readline() not in (b"\r\n", b""):
            pass
        if len(request) < 2:
            return
        target = request[1].decode("ascii")
        path, _, query = target.partition("?")
        assets: dict[str, bytes] = cast("Server", self.server).assets
        routes: dict[str, tuple[int, str, bytes]] = {
            "/assets/scene.m3g": (200, "application/m3g", assets["assets/scene.m3g"]),
            "/assets/child.m3g": (200, "application/m3g", assets["assets/child.m3g"]),
            "/assets/refs-only.m3g": (
                200,
                "application/m3g",
                assets["assets/refs-only.m3g"],
            ),
            "/assets/absolute.m3g": (
                200,
                "application/m3g",
                assets["assets/absolute.m3g"],
            ),
            "/assets/refs-multi.m3g": (
                200,
                "application/m3g",
                assets["assets/refs-multi.m3g"],
            ),
            "/assets/multiroots.m3g": (
                200,
                "application/m3g",
                assets["assets/multiroots.m3g"],
            ),
            "/assets/compressed.m3g": (
                200,
                "application/m3g",
                assets["assets/compressed.m3g"],
            ),
            "/shared/tex": (200, "image/png", assets["shared/tex"]),
            "/cycle/a.m3g": (200, "application/m3g", assets["cycle/a.m3g"]),
            "/cycle/b.m3g": (200, "application/m3g", assets["cycle/b.m3g"]),
            "/mime/text": (
                200,
                "text/plain; charset=utf-8",
                assets["assets/child.m3g"],
            ),
            "/mime/octet": (200, "application/octet-stream", assets["assets/child.m3g"]),
            "/missing.m3g": (404, "application/m3g", assets["assets/child.m3g"]),
            "/query/scene.m3g": (200, "application/m3g", assets["query/scene.m3g"]),
            "/query/child.m3g": (200, "application/m3g", assets["assets/child.m3g"]),
            "/query/target": (200, "application/m3g", assets["assets/child.m3g"]),
            "/status/203": (203, "application/m3g", assets["assets/child.m3g"]),
        }
        status, content_type, body = routes.get(path, (404, "text/plain", b""))
        if path == "/query/child.m3g" and unquote(query) != "source=https://example.org":
            status, content_type, body = 404, "text/plain", b""
        if path == "/query/target":
            has_query = "?" in target
            if has_query and query == "variant=scene":
                body = assets["query/parent.m3g"]
            elif not has_query or query != "":
                status, content_type, body = 404, "text/plain", b""
        reason = {
            200: "OK",
            203: "Non-Authoritative Information",
            404: "Not Found",
        }.get(status, "Selected")
        self.wfile.write(
            f"HTTP/1.1 {status} {reason}\r\n".encode("ascii")
            + f"Content-Type: {content_type}\r\nContent-Length: {len(body)}\r\n".encode("ascii")
            + b"Connection: close\r\n\r\n"
            + body
        )
        self.wfile.flush()


class Server(socketserver.ThreadingTCPServer):
    """Serve the fixture responses on loopback."""

    daemon_threads = True

    assets: dict[str, bytes]

    def __init__(self, assets: dict[str, bytes]) -> None:
        """Create a server with the fixture bytes attached."""
        self.assets = assets
        super().__init__(("127.0.0.1", 0), Peer)


def add_jar_assets(jar: Path, assets: dict[str, bytes]) -> None:
    """Append the fixture resources to the compiled suite JAR."""
    with zipfile.ZipFile(jar, "a") as archive:
        for name, body in assets.items():
            archive.writestr(name, body)


def main(jar: Path) -> None:
    """Run the Loader MIDlet against classpath and loopback resources."""
    assets = fixtures()
    add_jar_assets(jar, assets)
    with Server(assets) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            descriptor = jar.with_suffix(".jad")
            descriptor.write_text(
                "MIDlet-Name: M3G loader URI and resources\n"
                "MIDlet-Version: 1.0\n"
                "MIDlet-Vendor: FPLinux\n"
                f"MIDlet-Jar-URL: {jar.name}\n"
                f"MIDlet-Jar-Size: {jar.stat().st_size}\n"
                f"Test-Port: {server.server_address[1]}\n",
                encoding="utf-8",
            )
            result = subprocess.run(
                [
                    os.environ["FPLINUX_PM_QEMU_ARM"],
                    "-L",
                    os.environ["FPLINUX_PM_SYSROOT"],
                    os.environ["FPLINUX_PM_HEADLESS"],
                    "--timeout-ms",
                    "30000",
                    descriptor,
                ],
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True,
                timeout=40,
                check=False,
            )
            print(result.stdout, end="")
            if result.returncode or "PM-M3G-LOADER failures=0" not in result.stdout.splitlines():
                message = "phoneME M3G loader fixture failed"
                raise SystemExit(message)
        finally:
            server.shutdown()
            thread.join()


if __name__ == "__main__":
    main(Path(sys.argv[1]).resolve())
