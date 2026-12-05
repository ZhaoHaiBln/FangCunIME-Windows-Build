"""Disposable protocol peer for installed-client acceptance. No Android or live credentials."""
import base64
import hashlib
import hmac
import json
import secrets
import ssl
import time
import urllib.request

from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec, utils
from cryptography.hazmat.primitives.ciphers.aead import AESGCM

HOST = "clip.kivohub.site"
ORIGIN = "https://" + HOST


def compact(value):
    return json.dumps(value, separators=(",", ":"), ensure_ascii=False)


def b64(data):
    return base64.urlsafe_b64encode(data).decode("ascii").rstrip("=")


def unb64(value):
    return base64.urlsafe_b64decode(value + "=" * (-len(value) % 4))


def digest(value):
    return b64(hashlib.sha256(value.encode()).digest())


def public(key):
    return b64(key.public_key().public_bytes(serialization.Encoding.DER, serialization.PublicFormat.SubjectPublicKeyInfo))


def verify(key, message, signature):
    raw = unb64(signature)
    assert len(raw) == 64
    encoded = utils.encode_dss_signature(int.from_bytes(raw[:32], "big"), int.from_bytes(raw[32:], "big"))
    serialization.load_der_public_key(unb64(key)).verify(encoded, message.encode(), ec.ECDSA(hashes.SHA256()))


class ProtocolPeer:
    def __init__(self, ca):
        self.sign = ec.generate_private_key(ec.SECP256R1())
        self.wrap = ec.generate_private_key(ec.SECP256R1())
        self.device = dict(id=secrets.token_hex(16), name="CI simulated phone", sign=public(self.sign), wrap=public(self.wrap))
        self.token = b64(secrets.token_bytes(32))
        context = ssl.create_default_context(cafile=str(ca))
        self.http = urllib.request.build_opener(urllib.request.ProxyHandler({}), urllib.request.HTTPSHandler(context=context))

    def request(self, route, body=None, auth=True, lines=False):
        headers = {"Content-Type": "application/json"}
        if auth:
            headers["Authorization"] = "Bearer " + self.token
        request = urllib.request.Request(ORIGIN + "/" + route, data=None if body is None else compact(body).encode(), headers=headers)
        with self.http.open(request, timeout=10) as response:
            raw = response.read()
        return [json.loads(line) for line in raw.splitlines() if line] if lines else json.loads(raw)

    def join(self, qr, wait, before_ack=None):
        assert qr["v"] == 2 and qr["server"] == ORIGIN and time.time() < qr["expires"]
        cid = qr["id"]
        thash = digest(self.token)
        transcript = "\n".join(["FC2/claim", cid, self.device["id"], self.device["name"], self.device["sign"], self.device["wrap"], thash])
        self.request("pair/v2/claim", dict(id=cid, auth=digest(qr["secret"]), device=self.device, credentialHash=thash,
                    proof=b64(hmac.digest(unb64(qr["secret"]), transcript.encode(), "sha256"))), auth=False)
        signed = wait(lambda: self.request("pair/v2/join/" + cid).get("manifest"), "Windows commit and signed key exchange")
        header, body, signature = signed.split(".")
        assert json.loads(unb64(header)) == {"alg": "ES256", "typ": "FC2"}
        self.manifest = json.loads(unb64(body))
        self.owner = next(d for d in self.manifest["members"] if d["id"] == self.manifest["signer"])
        assert digest(self.owner["sign"]) == qr["signer"] and self.device in self.manifest["members"]
        verify(self.owner["sign"], header + "." + body, signature)
        assert qr["room"] == self.manifest["room"]
        protected, empty, iv, ct, tag = self.manifest["boxes"][self.device["id"]].split(".")
        info = json.loads(unb64(protected))
        assert not empty and info["alg"] == "ECDH-ES" and info["enc"] == "A256GCM"
        epk = info["epk"]
        ephemeral = ec.EllipticCurvePublicNumbers(int.from_bytes(unb64(epk["x"]), "big"), int.from_bytes(unb64(epk["y"]), "big"), ec.SECP256R1()).public_key()
        secret = self.wrap.exchange(ec.ECDH(), ephemeral)
        # RFC 7518 Concat KDF: counter, shared secret, algorithm ID, party U/V, key length.
        kek = hashlib.sha256(b"\x00\x00\x00\x01" + secret + b"\x00\x00\x00\x07A256GCM" + bytes(8) + (256).to_bytes(4, "big")).digest()
        box = json.loads(AESGCM(kek).decrypt(unb64(iv), unb64(ct) + unb64(tag), protected.encode()))
        for field in ["room", "epoch", "topic"]:
            assert box[field] == self.manifest[field]
        self.key = unb64(box["key"])
        if before_ack:
            before_ack()
        self.request("pair/v2/join/" + cid + "/ack", {})

    def transcript(self, sender, frame):
        return f"FC2/frame\n{self.manifest['room']}\n{self.manifest['epoch']}\n{sender}\n{frame}"

    def send(self, text):
        ms = int(time.time() * 1000)
        message = dict(v=1, senderId=self.device["id"], senderName=self.device["name"], createdAt=ms, expiresAt=ms+86400000, text=text)
        mid, kid, iv = secrets.token_hex(16), hashlib.sha256(self.key).hexdigest()[:32], secrets.token_bytes(12)
        aad = f"FangCunClipboard/v1\n{mid}\n{kid}\n1".encode()
        cipher = AESGCM(self.key).encrypt(iv, compact(message).encode(), aad)
        frame = compact(dict(v=1, mid=mid, kid=kid, i=0, n=1, iv=b64(iv), data=b64(cipher)))
        sig = self.sign.sign(self.transcript(self.device["id"], frame).encode(), ec.ECDSA(hashes.SHA256()))
        r,s = utils.decode_dss_signature(sig)
        envelope = dict(v=2, d=self.device["id"], e=self.manifest["epoch"], f=frame, s=b64(r.to_bytes(32, "big")+s.to_bytes(32, "big")))
        self.request(self.manifest["topic"], envelope)

    def received_marker(self, expected):
        for item in self.request(self.manifest["topic"] + "/json?poll=1", lines=True):
            data = json.loads(item["message"])
            if data["d"] != self.owner["id"]:
                continue
            assert data["v"] == 2 and data["e"] == self.manifest["epoch"]
            verify(self.owner["sign"], self.transcript(data["d"], data["f"]), data["s"])
            f = json.loads(data["f"])
            assert f["n"] == 1 and f["i"] == 0 and f["kid"] == hashlib.sha256(self.key).hexdigest()[:32]
            aad = f"FangCunClipboard/v1\n{f['mid']}\n{f['kid']}\n1".encode()
            plain = json.loads(AESGCM(self.key).decrypt(unb64(f["iv"]), unb64(f["data"]), aad))
            if plain["text"] == expected:
                return True
        return False
