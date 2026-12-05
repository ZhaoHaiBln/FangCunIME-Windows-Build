"""Exercise the installed Windows client with an optically decoded QR and a simulated peer.

Only runs on a disposable GitHub-hosted Windows runner after an upgrade test. The desktop app
uses its shipped WebView, Rust networking, DPAPI and Win32 clipboard. The TLS name is mapped
to this runner for the duration; only the client process trusts the short-lived test CA.
"""
import argparse
import base64
import contextlib
import datetime as dt
import hashlib
import io
import itertools
import json
import os
from pathlib import Path
import secrets
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import urllib.request
from urllib.parse import parse_qs, urlsplit

import websocket
import zxingcpp
from PIL import Image
from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import rsa
from cryptography.x509.oid import ExtendedKeyUsageOID, NameOID

from pairing_fixture_relay import running_relay
from pairing_test_peer import HOST, ORIGIN, ProtocolPeer, b64, unb64


def wait(check, description, timeout=45):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        result = check()
        if result:
            return result
        time.sleep(.35)
    raise TimeoutError(description)


def tls_files(directory):
    now = dt.datetime.now(dt.timezone.utc)
    root_key = rsa.generate_private_key(public_exponent=65537, key_size=2048)
    leaf_key = rsa.generate_private_key(public_exponent=65537, key_size=2048)
    issuer = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, "Disposable runner CA")])
    def builder(name, pk):
        return (x509.CertificateBuilder().issuer_name(issuer).subject_name(name).public_key(pk)
                .serial_number(x509.random_serial_number()).not_valid_before(now-dt.timedelta(minutes=10))
                .not_valid_after(now+dt.timedelta(hours=2)))
    root = (builder(issuer, root_key.public_key()).add_extension(x509.BasicConstraints(ca=True, path_length=0), critical=True)
            .add_extension(x509.KeyUsage(False,False,False,False,False,True,True,False,False),critical=True)
            .sign(root_key, hashes.SHA256()))
    leaf = (builder(x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, HOST)]), leaf_key.public_key())
            .add_extension(x509.BasicConstraints(ca=False, path_length=None), critical=True)
            .add_extension(x509.SubjectAlternativeName([x509.DNSName(HOST)]), critical=False)
            .add_extension(x509.ExtendedKeyUsage([ExtendedKeyUsageOID.SERVER_AUTH]),critical=False)
            .sign(root_key, hashes.SHA256()))
    ca, cert, key = [directory / n for n in ("ca.pem","cert.pem","test-key.pem")]
    for path, obj in ((ca, root), (cert, leaf)):
        path.write_bytes(obj.public_bytes(serialization.Encoding.PEM))
    key.write_bytes(leaf_key.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8, serialization.NoEncryption()))
    return ca, cert, key


@contextlib.contextmanager
def local_origin():
    hosts = Path(os.environ["SystemRoot"]) / "System32/drivers/etc/hosts"
    previous = hosts.read_bytes()
    assert HOST.encode() not in previous, "Unexpected prior fixture mapping"
    try:
        hosts.write_bytes(previous + f"\r\n127.0.0.1 {HOST}\r\n".encode())
        subprocess.run(["ipconfig", "/flushdns"], check=True, stdout=subprocess.DEVNULL)
        addresses = {v[4][0] for v in socket.getaddrinfo(HOST, 443, type=socket.SOCK_STREAM)}
        assert addresses == {"127.0.0.1"}, "Test service does not resolve exclusively to loopback"
        yield
    finally:
        hosts.write_bytes(previous)
        subprocess.run(["ipconfig", "/flushdns"], stdout=subprocess.DEVNULL)


class WebView:
    def __init__(self, url):
        self.ws = websocket.create_connection(url, suppress_origin=True, timeout=12)
        self.ids = itertools.count(1)

    def cdp(self, method, **params):
        seq = next(self.ids)
        self.ws.send(json.dumps(dict(id=seq,method=method,params=params)))
        while True:
            result = json.loads(self.ws.recv())
            if result.get("id") == seq:
                if "error" in result:
                    raise RuntimeError(method + " failed")
                return result["result"]

    def js(self, expression):
        reply = self.cdp("Runtime.evaluate", expression=expression, awaitPromise=True, returnByValue=True)
        if "exceptionDetails" in reply:
            detail = reply["exceptionDetails"]
            raise RuntimeError("WebView action failed: " + str(detail.get("exception", {}).get("description", detail["text"])))
        return reply["result"].get("value")

    def click(self, selector):
        sel = json.dumps(selector)
        self.js(f"(() => {{ const b = document.querySelector({sel}); if (!b || b.disabled) throw Error('control unavailable'); b.click() }})()")

    def qr(self):
        expression = """(() => {
            const img=document.querySelector('#pairing-qr');
            if (!img || !img.closest('dialog')?.open || !img.complete || !img.naturalWidth) return null;
            const canvas=document.createElement('canvas');
            canvas.width=canvas.height=img.naturalWidth*2;
            const ctx=canvas.getContext('2d'); ctx.fillStyle='white'; ctx.fillRect(0,0,canvas.width,canvas.height);
            ctx.drawImage(img,0,0,canvas.width,canvas.height); return canvas.toDataURL('image/png').split(',')[1]
        })()"""
        pixels = self.js(expression)
        if not pixels:
            return None
        result = zxingcpp.read_barcode(Image.open(io.BytesIO(base64.b64decode(pixels))))
        if result and result.text.startswith("fangcun-pair-v2:"):
            return json.loads(unb64(result.text.partition(":")[2]))
        return None


def wait_for_main(proc, port, profile):
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    observed = set()
    def probe():
        code = proc.poll()
        if code is not None:
            raise RuntimeError(f"Installed settings exited before exposing its WebView (PID {proc.pid}, exit {code}).")
        try:
            with opener.open(f"http://127.0.0.1:{port}/json/list", timeout=2) as res:
                pages = json.load(res)
        except (OSError, ValueError):
            return None
        for page in pages:
            u = urlsplit(page.get("url", ""))
            # Print origins and paths only. The auxiliary clipboard/status windows use a mode query.
            mode = parse_qs(u.query).get("mode", ["main"])[0]
            observed.add(f"{page.get('type')}: {u.scheme}://{u.hostname or ''}{u.path} ({mode})")
            if (page.get("type") != "page" or mode != "main" or "webSocketDebuggerUrl" not in page
                    or u.hostname not in ("tauri.localhost", "localhost")):
                continue
            view = WebView(page["webSocketDebuggerUrl"])
            if view.js("!!window.__TAURI_INTERNALS__?.invoke && !!document.getElementById('pairing-card')"):
                return view
            view.ws.close()
        return None
    try:
        return wait(probe, "installed main WebView", 65)
    except (TimeoutError, RuntimeError):
        print(f"Settings PID={proc.pid}, exit={proc.poll()}, CDP port={port}, "
              f"profile created={profile.is_dir()}, targets={sorted(observed)}", flush=True)
        script = Path(__file__).with_name("Get-AcceptanceWebView.ps1")
        subprocess.run(["pwsh", "-NoProfile", "-File", str(script), "-SettingsPid", str(proc.pid),
                        "-Port", str(port), "-Profile", str(profile)], timeout=30, check=False)
        raise


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", type=Path, required=True)
    ap.add_argument("--report", type=Path)
    args = ap.parse_args()
    if (os.name != "nt" or os.getenv("GITHUB_ACTIONS") != "true"
            or os.getenv("RUNNER_ENVIRONMENT") != "github-hosted"):
        raise RuntimeError("Restricted to disposable Windows GitHub-hosted runners")
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    exe = args.exe.resolve(strict=True)
    assert exe.name.lower() == "fangcunsettings.exe"
    results = {"installedExeSha256": hashlib.sha256(exe.read_bytes()).hexdigest(),
               "peer":"simulated","gateway":"loopback test double","checks":[]}
    def passed(check):
        results["checks"].append(check)
        print("PASS " + check, flush=True)
        if args.report:
            args.report.write_text(json.dumps(results,indent=2),encoding="utf-8")
    temp = Path(tempfile.mkdtemp(prefix="fangcun-pair-ci-", dir=os.environ["RUNNER_TEMP"]))
    try:
        ca, cert, key = tls_files(temp)
        bootstrap = b64(secrets.token_bytes(32))
        peer = ProtocolPeer(ca)
        with contextlib.ExitStack() as stack:
            stack.enter_context(local_origin())
            stack.enter_context(running_relay(cert, key, bootstrap))
            assert peer.request("pair/v2/health", auth=False) == {"v": 2}
            passed("disposable loopback pairing gateway reached over verified TLS")
            with socket.socket() as s:
                s.bind(("127.0.0.1",0))
                port = s.getsockname()[1]
            env = {k:v for k,v in os.environ.items() if k.lower() not in ("https_proxy","http_proxy","all_proxy","ssl_cert_dir")}
            env.update(NO_PROXY="*", SSL_CERT_FILE=str(ca), WEBVIEW2_USER_DATA_FOLDER=str(temp/"webview"),
                       WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS=f"--remote-debugging-address=127.0.0.1 --remote-debugging-port={port} --disable-gpu --disable-background-timer-throttling --disable-renderer-backgrounding --disable-backgrounding-occluded-windows")
            # Start the installed EXE, retaining the disposable upgraded profile.
            proc = subprocess.Popen([str(exe)],cwd=exe.parent,env=env)
            def stop():
                if proc.poll() is None:
                    subprocess.run(["taskkill","/PID",str(proc.pid),"/T","/F"],stdout=subprocess.DEVNULL,check=False)
                    proc.wait(timeout=10)
            stack.callback(stop)
            view = wait_for_main(proc, port, temp/"webview")
            stack.callback(view.ws.close)
            wait(lambda: view.js("typeof document.querySelector('#pairing-add')?.onclick === 'function'"), "initialized pairing UI")
            passed("installed settings WebView and pairing UI ready")
            # TSF asks for a tray companion even when settings already owns the shared store.
            # The duplicate must terminate and leave QR issuance working in this same WebView.
            duplicate = subprocess.Popen([str(exe), "--tray"], cwd=exe.parent, env=env)
            try:
                duplicate_exit = duplicate.wait(timeout=15)
            except subprocess.TimeoutExpired:
                duplicate.kill()
                duplicate.wait(timeout=10)
                raise AssertionError("Second installed --tray process did not exit")
            assert duplicate_exit == 0 and proc.poll() is None, "Primary/duplicate ownership lost"
            passed("duplicate tray launch exited and original process remained running")
            view.click('[data-tab="clipboard"]')
            view.click("#clip-shared-tab")
            # Set only test connection data via exactly the same native settings IPC used by Save.
            draft = dict(server=ORIGIN,topic="ci-legacy",senderName="CI Windows",token=bootstrap,key=b64(secrets.token_bytes(32)))
            assert view.js("window.__TAURI_INTERNALS__.invoke('clipboard_share_save',{draft:"+json.dumps(draft)+"}).then(x=>x.tokenSaved && x.keySaved)")
            wait(lambda: view.js("!!document.querySelector('#pairing-add')?.offsetWidth"),"visible Add Device control")
            view.js("document.querySelector('#pairing-auto-send').checked=false")
            view.click("#pairing-add")
            try:
                qr = wait(view.qr,"QR image rendered from installed settings",35)
            except TimeoutError:
                print("Pairing status:", view.js("document.querySelector('#pairing-status').textContent"), flush=True)
                raise
            passed("QR decoded from rendered WebView image")
            peer.join(qr, wait)
            wait(lambda: view.js("document.querySelector('#pairing-devices').innerText.includes('CI simulated phone') && document.querySelector('#pairing-qr').hidden && !document.querySelector('#pairing-code').value"), "acknowledged pairing and two-device list")
            passed("scanned claim, signed membership, exchanged group key and listed peer")
            view.click("#pairing-close")
            win = "FC-WIN-"+secrets.token_hex(8)
            phone = "FC-PEER-"+secrets.token_hex(8)
            subprocess.run(["powershell","-NoProfile","-Command",f"Set-Clipboard -Value '{win}'"],check=True)
            wait(lambda: view.js("!document.getElementById('share-send-current').disabled"),"active send button")
            view.click("#share-send-current")
            wait(lambda: peer.received_marker(win),"Windows clipboard to peer, exact decrypted marker")
            passed("Windows system clipboard to peer, exact signed/decrypted marker")
            peer.send(phone)
            selector = "#share-list button[title='"+phone+"']"
            wait(lambda: view.js("!!document.querySelector("+json.dumps(selector)+")"),"inbound marker in shared list")
            view.click(selector)
            def received_clipboard():
                read = subprocess.run(["powershell","-NoProfile","-Command","[Console]::Write((Get-Clipboard -Raw))"],capture_output=True,check=True)
                return read.stdout.decode() == phone
            wait(received_clipboard,"peer to Windows system clipboard, exact marker")
            passed("peer to Windows shared inbox and system clipboard, exact marker")
    finally:
        shutil.rmtree(temp,ignore_errors=True)


if __name__ == "__main__":
    main()
