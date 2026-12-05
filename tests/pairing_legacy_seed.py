"""Write a synthetic prior-version share identity for the installed Windows CI test."""
import base64
import json
import os
from pathlib import Path
import secrets
import subprocess
import tempfile


def seed_bootstrap(directory, token):
    if (os.name != "nt" or os.environ.get("GITHUB_ACTIONS") != "true"
            or os.environ.get("RUNNER_ENVIRONMENT") != "github-hosted"):
        raise RuntimeError("Seed only the disposable hosted Windows acceptance profile")
    directory = Path(directory).resolve(strict=True)
    if (directory != (Path(os.environ["LOCALAPPDATA"]) / "FangCunIME").resolve()
            or not (directory / "settings.ini").is_file()):
        raise RuntimeError("Expected installed-upgrade fixture directory")
    if len(token) != 43 or len(base64.urlsafe_b64decode(token + "=")) != 32:
        raise ValueError("Expected disposable bootstrap token")
    # Raw DPAPI (CurrentUser) ciphertext is the exact 0.6.14 clipboard-share-v1.bin format.
    # The runner may already have initialized the old store. In that case only the test
    # token is changed; the old receive cursor, history, sender ID and all other fields stay.
    script = r"""
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Security
$utf8 = [Text.UTF8Encoding]::new($false)
$entropy = $utf8.GetBytes('FangCunClipboardShare/DPAPI/v1')
$scope = [Security.Cryptography.DataProtectionScope]::CurrentUser
$request = [Console]::In.ReadToEnd() | ConvertFrom-Json
$file = Join-Path $env:LOCALAPPDATA 'FangCunIME\clipboard-share-v1.bin'
if (Test-Path -LiteralPath $file) {
    $plain = [Security.Cryptography.ProtectedData]::Unprotect([IO.File]::ReadAllBytes($file), $entropy, $scope)
    $store = $utf8.GetString($plain) | ConvertFrom-Json
    if ($store.v -ne 1 -or $store.server -ne 'https://clip.kivohub.site' -or $store.topic -like 'fc2_*') {
        throw 'Expected legacy fixture with default pairing origin'
    }
    $store.token = $request.store.token
} else {
    $store = $request.store
}
$serialized = $utf8.GetBytes((ConvertTo-Json -InputObject $store -Depth 100 -Compress))
$cipher = [Security.Cryptography.ProtectedData]::Protect($serialized, $entropy, $scope)
[IO.File]::WriteAllBytes($request.temp, $cipher)
"""
    store = dict(v=1, server="https://clip.kivohub.site", topic="fangcun-clipboard",
                 senderId=secrets.token_hex(16), senderName="CI Windows",
                 enabled=False, autoSend=False,
                 key=base64.urlsafe_b64encode(secrets.token_bytes(32)).decode().rstrip("="),
                 token=token, receive={}, shared=[], gap=False)
    encoded_script = base64.b64encode(script.encode("utf-16le")).decode("ascii")
    # Replace atomically in the same directory, after protection under the runner user.
    fd, tmp = tempfile.mkstemp(dir=directory, prefix="ci-pairing-", suffix=".bin")
    os.close(fd)
    try:
        request = dict(store=store, temp=tmp)
        subprocess.run(["powershell", "-NoProfile", "-NonInteractive", "-EncodedCommand", encoded_script],
                       input=json.dumps(request).encode("ascii"), check=True, timeout=20, stdout=subprocess.DEVNULL)
        os.replace(tmp, directory / "clipboard-share-v1.bin")
    finally:
        Path(tmp).unlink(missing_ok=True)
