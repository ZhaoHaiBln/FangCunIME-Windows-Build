"""Exercise the installed Windows client with an optically decoded QR and a simulated peer.

Only runs on a disposable GitHub-hosted Windows runner after an upgrade test. The desktop app
uses its shipped WebView, Rust networking, DPAPI and Win32 clipboard. The TLS name is mapped
to this runner for the duration; only the client process trusts the short-lived test CA.
"""
import argparse
import contextlib
import datetime as dt
import hashlib
import json
import os
import re
from pathlib import Path
import secrets
import shutil
import socket
import subprocess
import sys
import tempfile
import time

import psutil
import zxingcpp
from PIL import ImageGrab
from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import rsa
from cryptography.x509.oid import ExtendedKeyUsageOID, NameOID

from installed_uia import InstalledUI
from pairing_legacy_seed import seed_bootstrap
from pairing_fixture_relay import running_relay
from pairing_test_peer import HOST, ProtocolPeer, b64, unb64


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


def stop_installed_companions(exe):
    # A foreground process which loaded the registered TSF may relaunch the tray between steps.
    matching = []
    for process in psutil.process_iter(["name"]):
        if (process.info["name"] or "").lower() != exe.name.lower():
            continue
        with contextlib.suppress(psutil.NoSuchProcess):
            if os.path.normcase(process.exe()) == os.path.normcase(str(exe)):
                process.kill()
                matching.append(process)
    _, alive = psutil.wait_procs(matching, timeout=8)
    if alive:
        raise RuntimeError("An instance of the installed client did not stop")
    print(f"Stopped {len(matching)} previous instance(s) of the installed client", flush=True)


def rendered_qr():
    # Decode the physical desktop image. No DOM/IPC/temporary pairing text is read.
    image = ImageGrab.grab(all_screens=True)
    for barcode in zxingcpp.read_barcodes(image):
        if barcode.text.startswith("fangcun-pair-v2:"):
            return json.loads(unb64(barcode.text.partition(":")[2]))
    return None


def exchange(ui, peer, passed):
    ui.click(name_re=r"^剪贴板\s*\d*$", control_type="Button")
    # The upgrade fixture deliberately paused capture. Resume through the user-facing control.
    ui.click(name="已暂停", control_type="Button", timeout=15)
    ui.find(name="监听中", control_type="Button", timeout=12)
    ui.click(name="跨设备共享", control_type="TabItem")
    ui.click(name="添加设备", control_type="Button")
    qr = wait(rendered_qr, "visible QR in the installed settings window", 45)
    passed("QR decoded optically from actual Windows desktop screenshot")
    peer.join(qr, wait, before_ack=lambda: ui.find(name="电脑已授权，等待手机确认保存", timeout=35))
    passed("Windows showed phone confirmation pending before the simulated phone acknowledged")
    ui.find(name_re="配对成功.*手机已安全保存连接", timeout=35)
    ui.click(name="关闭", control_type="Button")
    ui.find(name="CI simulated phone", timeout=20)
    passed("scanned claim, signed membership, shared group key and listed peer")
    win = "FC-WIN-" + secrets.token_hex(8)
    phone = "FC-PEER-" + secrets.token_hex(8)
    # The product's checked-by-default option automatically sends new clipboard text.
    subprocess.run(["powershell", "-NoProfile", "-Command", f"Set-Clipboard -Value '{win}'"], check=True)
    wait(lambda: peer.received_marker(win), "automatic Windows system clipboard to peer", 60)
    passed("Windows system clipboard automatically delivered exact signed/decrypted marker to peer")
    peer.send(phone)
    ui.click(name="复制共享内容：" + phone, control_type="Button", timeout=60)
    def pasted():
        read = subprocess.run(["powershell", "-NoProfile", "-Command",
                               "[Console]::Write((Get-Clipboard -Raw))"], capture_output=True, check=True)
        return read.stdout.decode() == phone
    wait(pasted, "peer to Windows system clipboard, exact marker", 20)
    passed("peer to Windows shared inbox and system clipboard after copy, exact marker")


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
            env = {k:v for k,v in os.environ.items() if k.lower() not in ("https_proxy","http_proxy","all_proxy","ssl_cert_dir")}
            env.update(NO_PROXY="*", SSL_CERT_FILE=str(ca), WEBVIEW2_USER_DATA_FOLDER=str(temp/"webview"),
                       WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS="--force-renderer-accessibility --disable-gpu")
            stop_installed_companions(exe)
            seed_bootstrap(Path(os.environ["LOCALAPPDATA"]) / "FangCunIME", bootstrap)
            stack.callback(stop_installed_companions, exe)
            for attempt in range(3):
                proc = subprocess.Popen([str(exe)], cwd=exe.parent, env=env)
                time.sleep(.7)
                if proc.poll() is None:
                    break
                if proc.returncode != 0 or attempt == 2:
                    raise RuntimeError(f"Installed settings did not stay open, exit {proc.returncode}")
                stop_installed_companions(exe)
            ui = InstalledUI(proc.pid, timeout=25)
            passed("installed settings window opened on the Windows interactive desktop")
            with subprocess.Popen([str(exe), "--tray"], cwd=exe.parent, env=env) as duplicate:
                try:
                    code = duplicate.wait(timeout=15)
                except subprocess.TimeoutExpired:
                    duplicate.kill()
                    raise AssertionError("Second installed --tray process did not exit")
            assert code == 0 and proc.poll() is None, "Primary/duplicate ownership lost"
            passed("duplicate tray launch exited and original process remained running")
            try:
                exchange(ui, peer, passed)
            except Exception:
                # Only fixed status/error labels from this disposable UI may be reported.
                for label in ("pairing-status", "pairing-remaining", "share-status", "share-error"):
                    with contextlib.suppress(Exception):
                        status = ui.find(auto_id=label, timeout=.6).window_text()
                        if 0 < len(status) <= 120 and not re.search(r"[A-Za-z0-9_-]{24,}", status):
                            print(f"{label}: {status}", flush=True)
                raise
    finally:
        shutil.rmtree(temp,ignore_errors=True)


if __name__ == "__main__":
    main()
