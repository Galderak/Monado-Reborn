"""Linux release bootstrap, over local HTTPS and again with no server."""

import http.server
import json
import os
import ssl
import sys
import subprocess
import tempfile
import threading
from check_ultra_release import pins, root, verify
from pathlib import Path

worker = (
    (root / "tools/launcher/texture_bootstrap.h")
    .read_text()
    .split('R"XCDE(')[1]
    .split(')XCDE"')[0]
)
url, digest, size = list(pins())[1]
asset = root / "build/release" / url.rsplit("/", 1)[1]
verify(asset, digest, size)
calls = []


class Handler(http.server.SimpleHTTPRequestHandler):
    def __init__(self, *args, **kwargs):
        super().__init__(*args, directory=str(asset.parent), **kwargs)

    def do_GET(self):
        calls.append(self.path)
        super().do_GET()


with tempfile.TemporaryDirectory(dir=root / "build", prefix="Ultra worker ") as tmp:
    base = Path(tmp)
    cert = base / "cert.pem"
    key = base / "key.pem"
    subprocess.run(
        [
            "openssl",
            "req",
            "-x509",
            "-newkey",
            "rsa:2048",
            "-nodes",
            "-days",
            "1",
            "-subj",
            "/CN=localhost",
            "-addext",
            "subjectAltName=IP:127.0.0.1",
            "-keyout",
            key,
            "-out",
            cert,
        ],
        check=True,
        stderr=subprocess.DEVNULL,
    )
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(cert, key)
    server.socket = ctx.wrap_socket(server.socket, server_side=True)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    fixture = f"https://127.0.0.1:{server.server_port}/{asset.name}"
    mods = base / "local mods"
    cache = base / "worker cache"
    work = mods / ".ultra-work"
    work.mkdir(parents=True)
    env = dict(os.environ, CURL_CA_BUNDLE=str(cert), NO_PROXY="127.0.0.1")

    def run(action="ultra-32", pin=digest, success=True):
        cmd = [
            "/bin/bash",
            "-c",
            worker,
            "xcde-upscaler",
            action,
            root / "targets",
            mods,
            cache,
            fixture,
            pin,
            str(size),
        ]
        proc = subprocess.run(cmd, env=env, check=False)
        assert (proc.returncode == 0) == success, proc.returncode

    run("ultra-257", success=False)
    assert not calls
    run("ultra-256", pin="0" * 64, success=False)
    assert not list(cache.glob("*.tar.gz"))
    if "--smoke" in sys.argv:
        # Exercise the v2 mask range and the actual bundled interpreter without a dump.
        run("ultra-256")
        server.shutdown()
        server.server_close()
        assert len(calls) == 2
        run("ultra-256")
        assert (work / "status").read_text().startswith("Ultra uninstalled.")
        print("Passed bad selection, bad digest, HTTPS download and offline uninstall")
        sys.exit(0)
    catalog = root / "build/area/catalog.json"
    (work / "catalog.json").write_bytes(catalog.read_bytes())
    folder = work / "weapons"
    textures = folder / "textures"
    textures.mkdir(parents=True)
    (folder / ".ultra-v1").touch()
    weapons = [
        (k, v[1], v[3])
        for k, v in json.loads(catalog.read_text())[0].items()
        if v[0] == "weapons"
    ]
    for k, pack, _ in weapons[1:]:
        name = k + ".dds.zst"
        os.link(root / "build/world/mods" / pack / "textures" / name, textures / name)
    run()
    server.shutdown()
    server.server_close()
    final = mods / "zzzzzzz-ultra-weapons/textures"
    assert (final / (weapons[0][0] + ".dds.zst")).is_file()
    assert len(calls) == 2 and not list(cache.glob("job.*[!k]"))
    run()
    assert f"{len(weapons)} reused" in (work / "status").read_text()
    assert not (mods / "upscaled-textures").exists()
    print(
        "Passed bad selection, bad digest, HTTPS download, weapons-only generation and offline reuse"
    )
