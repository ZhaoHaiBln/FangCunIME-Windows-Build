//! Fixed JOSE profile shared by the Windows pairing client and independent protocol tests.
//! No algorithm negotiation: ES256; ECDH-ES + A256GCM. Private signing/wrapping keys are distinct.
use aes_gcm::{
    aead::{Aead, Payload},
    Aes256Gcm, KeyInit, Nonce,
};
use base64::{engine::general_purpose::URL_SAFE_NO_PAD as B64, Engine};
use hmac::{Hmac, Mac};
use p256::{
    ecdh::diffie_hellman,
    ecdsa::{
        signature::{Signer, Verifier},
        Signature, SigningKey, VerifyingKey,
    },
    elliptic_curve::sec1::ToEncodedPoint,
    pkcs8::{DecodePrivateKey, DecodePublicKey, EncodePrivateKey, EncodePublicKey},
    PublicKey, SecretKey,
};
use rand::{rngs::OsRng, RngCore};
use serde_json::{json, Value};
use sha2::{Digest, Sha256};
use zeroize::Zeroize;

pub type Result<T> = std::result::Result<T, &'static str>;
const ERROR: &str = "设备配对资料校验失败";
pub fn b64(raw: &[u8]) -> String {
    B64.encode(raw)
}
pub fn bytes(text: &str) -> Result<Vec<u8>> {
    if text.len() > 131072 {
        return Err(ERROR);
    }
    let raw = B64.decode(text).map_err(|_| ERROR)?;
    if b64(&raw) != text {
        return Err(ERROR);
    }
    Ok(raw)
}
pub fn hash(text: &str) -> String {
    b64(&Sha256::digest(text.as_bytes()))
}
pub fn secret() -> String {
    let mut b = [0u8; 32];
    OsRng.fill_bytes(&mut b);
    b64(&b)
}
pub fn id() -> String {
    let mut b = [0u8; 16];
    OsRng.fill_bytes(&mut b);
    b.iter().map(|x| format!("{x:02x}")).collect()
}
pub fn field<'a>(v: &'a Value, name: &str) -> Result<&'a str> {
    v.get(name).and_then(Value::as_str).ok_or(ERROR)
}
pub fn public(encoded: &str) -> Result<PublicKey> {
    PublicKey::from_public_key_der(&bytes(encoded)?).map_err(|_| ERROR)
}
fn private(encoded: &str) -> Result<SecretKey> {
    SecretKey::from_pkcs8_der(&bytes(encoded)?).map_err(|_| ERROR)
}
fn key() -> Result<(String, String)> {
    let k = SecretKey::random(&mut OsRng);
    Ok((
        b64(k.to_pkcs8_der().map_err(|_| ERROR)?.as_bytes()),
        b64(k
            .public_key()
            .to_public_key_der()
            .map_err(|_| ERROR)?
            .as_bytes()),
    ))
}
pub fn identity(name: &str) -> Result<Value> {
    let (sign, sign_public) = key()?;
    let (wrap, wrap_public) = key()?;
    Ok(
        json!({"device":{"id":id(),"name":name,"sign":sign_public,"wrap":wrap_public},"signPrivate":sign,"wrapPrivate":wrap,"token":secret()}),
    )
}
pub fn sign(key: &str, text: &str) -> Result<String> {
    let signing = SigningKey::from(private(key)?);
    let signature: Signature = signing.sign(text.as_bytes());
    Ok(b64(&signature.to_bytes()))
}
pub fn verify(key: &str, text: &str, signature: &str) -> Result<()> {
    VerifyingKey::from(public(key)?)
        .verify(
            text.as_bytes(),
            &Signature::from_slice(&bytes(signature)?).map_err(|_| ERROR)?,
        )
        .map_err(|_| ERROR)
}
pub fn jws(identity: &Value, value: &Value) -> Result<String> {
    let input = format!(
        "{}.{}",
        b64(br#"{"alg":"ES256","typ":"FC2"}"#),
        b64(value.to_string().as_bytes())
    );
    Ok(format!(
        "{}.{}",
        input,
        sign(field(identity, "signPrivate")?, &input)?
    ))
}
pub fn payload(jws: &str) -> Result<Value> {
    if jws.len() > 131072 {
        return Err(ERROR);
    }
    let p: Vec<_> = jws.split('.').collect();
    if p.len() != 3 {
        return Err(ERROR);
    }
    let header: Value = serde_json::from_slice(&bytes(p[0])?).map_err(|_| ERROR)?;
    if header != json!({"alg":"ES256","typ":"FC2"}) {
        return Err(ERROR);
    }
    serde_json::from_slice(&bytes(p[1])?).map_err(|_| ERROR)
}
pub fn verify_jws(jws: &str, key: &str) -> Result<Value> {
    let value = payload(jws)?;
    let (input, signature) = jws.rsplit_once('.').ok_or(ERROR)?;
    verify(key, input, signature)?;
    Ok(value)
}
fn derive(key: &SecretKey, peer: &PublicKey) -> [u8; 32] {
    let shared = diffie_hellman(key.to_nonzero_scalar(), peer.as_affine());
    let mut input = vec![0, 0, 0, 1];
    input.extend_from_slice(shared.raw_secret_bytes());
    input.extend_from_slice(&7u32.to_be_bytes());
    input.extend_from_slice(b"A256GCM");
    input.extend_from_slice(&0u32.to_be_bytes());
    input.extend_from_slice(&0u32.to_be_bytes());
    input.extend_from_slice(&256u32.to_be_bytes());
    let result = Sha256::digest(&input).into();
    input.zeroize();
    result
}
pub fn seal(recipient: &str, text: &str) -> Result<String> {
    let ephemeral = SecretKey::random(&mut OsRng);
    let point = ephemeral.public_key().to_encoded_point(false);
    let header = json!({"alg":"ECDH-ES","enc":"A256GCM","epk":{"kty":"EC","crv":"P-256","x":b64(point.x().ok_or(ERROR)?),"y":b64(point.y().ok_or(ERROR)?)}});
    let protected = b64(header.to_string().as_bytes());
    let mut aes = derive(&ephemeral, &public(recipient)?);
    let mut iv = [0u8; 12];
    OsRng.fill_bytes(&mut iv);
    let cipher = Aes256Gcm::new_from_slice(&aes).map_err(|_| ERROR)?;
    aes.zeroize();
    let ciphertext = cipher
        .encrypt(
            Nonce::from_slice(&iv),
            Payload {
                msg: text.as_bytes(),
                aad: protected.as_bytes(),
            },
        )
        .map_err(|_| ERROR)?;
    Ok(format!(
        "{}..{}.{}.{}",
        protected,
        b64(&iv),
        b64(&ciphertext[..ciphertext.len() - 16]),
        b64(&ciphertext[ciphertext.len() - 16..])
    ))
}
pub fn open(private_key: &str, jwe: &str) -> Result<String> {
    if jwe.len() > 2048 {
        return Err(ERROR);
    }
    let p: Vec<_> = jwe.split('.').collect();
    if p.len() != 5 || !p[1].is_empty() {
        return Err(ERROR);
    }
    let h: Value = serde_json::from_slice(&bytes(p[0])?).map_err(|_| ERROR)?;
    if field(&h, "alg")? != "ECDH-ES"
        || field(&h, "enc")? != "A256GCM"
        || h.as_object().ok_or(ERROR)?.len() != 3
    {
        return Err(ERROR);
    }
    let epk = &h["epk"];
    if field(epk, "kty")? != "EC"
        || field(epk, "crv")? != "P-256"
        || epk.as_object().ok_or(ERROR)?.len() != 4
    {
        return Err(ERROR);
    }
    let x = bytes(field(epk, "x")?)?;
    let y = bytes(field(epk, "y")?)?;
    if x.len() != 32 || y.len() != 32 {
        return Err(ERROR);
    }
    let mut sec = vec![4];
    sec.extend(x);
    sec.extend(y);
    let pubkey = PublicKey::from_sec1_bytes(&sec).map_err(|_| ERROR)?;
    let mut aes = derive(&private(private_key)?, &pubkey);
    let iv = bytes(p[2])?;
    let mut ciphertext = bytes(p[3])?;
    let tag = bytes(p[4])?;
    if iv.len() != 12 || tag.len() != 16 {
        return Err(ERROR);
    }
    ciphertext.extend(tag);
    let cipher = Aes256Gcm::new_from_slice(&aes).map_err(|_| ERROR)?;
    aes.zeroize();
    let plain = cipher
        .decrypt(
            Nonce::from_slice(&iv),
            Payload {
                msg: &ciphertext,
                aad: p[0].as_bytes(),
            },
        )
        .map_err(|_| ERROR)?;
    String::from_utf8(plain).map_err(|_| ERROR)
}
pub fn proof(secret: &str, invite: &str, device: &Value, credential_hash: &str) -> Result<String> {
    let text = format!(
        "FC2/claim\n{}\n{}\n{}\n{}\n{}\n{}",
        invite,
        field(device, "id")?,
        field(device, "name")?,
        field(device, "sign")?,
        field(device, "wrap")?,
        credential_hash
    );
    let mut mac = <Hmac<Sha256> as Mac>::new_from_slice(&bytes(secret)?).map_err(|_| ERROR)?;
    mac.update(text.as_bytes());
    Ok(b64(&mac.finalize().into_bytes()))
}
pub fn members(state: &Value) -> Result<&Vec<Value>> {
    state["members"].as_array().ok_or(ERROR)
}
pub fn next_manifest(
    identity: &Value,
    previous: Option<&str>,
    next_members: &[Value],
) -> Result<String> {
    let (room, epoch, prev) = if let Some(old) = previous {
        let p = payload(old)?;
        (
            field(&p, "room")?.to_string(),
            p["epoch"].as_u64().ok_or(ERROR)? + 1,
            hash(old),
        )
    } else {
        (id(), 1, String::new())
    };
    let topic = format!("fc2_{}_{}", room, &id()[..16]);
    let key = secret();
    let secret = json!({"room":room,"epoch":epoch,"topic":topic,"key":key}).to_string();
    let mut boxes = serde_json::Map::new();
    for m in next_members {
        boxes.insert(
            field(m, "id")?.to_string(),
            Value::String(seal(field(m, "wrap")?, &secret)?),
        );
    }
    jws(
        identity,
        &json!({"v":2,"room":room,"epoch":epoch,"previous":prev,"topic":topic,"members":next_members,"boxes":boxes,"signer":identity["device"]["id"]}),
    )
}
pub fn accept(next: &str, previous: Option<&str>, pin: Option<&str>) -> Result<Value> {
    let state = payload(next)?;
    let room = field(&state, "room")?;
    let topic = field(&state, "topic")?;
    if state["v"] != 2
        || !valid_id(room)
        || !topic.starts_with(&format!("fc2_{room}_"))
        || topic.len() != 53
        || !topic[37..]
            .bytes()
            .all(|b| b.is_ascii_hexdigit() && !b.is_ascii_uppercase())
    {
        return Err(ERROR);
    }
    let all = members(&state)?;
    if all.is_empty() || all.len() > 16 {
        return Err(ERROR);
    }
    let mut ids = std::collections::HashSet::new();
    for m in all {
        let id = field(m, "id")?;
        let name = field(m, "name")?;
        if !valid_id(id) || !ids.insert(id) || name.is_empty() || name.chars().count() > 64 {
            return Err(ERROR);
        }
        public(field(m, "sign")?)?;
        public(field(m, "wrap")?)?;
    }
    let signer = if let Some(old) = previous {
        let p = payload(old)?;
        if field(&state, "room")? != field(&p, "room")?
            || state["epoch"].as_u64() != p["epoch"].as_u64().map(|e| e + 1)
            || field(&state, "previous")? != hash(old)
            || topic == field(&p, "topic")?
        {
            return Err(ERROR);
        }
        let m = members(&p)?
            .iter()
            .find(|m| m["id"] == state["signer"])
            .ok_or(ERROR)?;
        field(m, "sign")?.to_string()
    } else {
        let m = all
            .iter()
            .find(|m| m["id"] == state["signer"])
            .ok_or(ERROR)?;
        let key = field(m, "sign")?;
        if Some(hash(key).as_str()) != pin {
            return Err(ERROR);
        }
        key.to_string()
    };
    verify_jws(next, &signer)?;
    Ok(state)
}
pub fn valid_id(s: &str) -> bool {
    s.len() == 32
        && s.bytes()
            .all(|b| b.is_ascii_hexdigit() && !b.is_ascii_uppercase())
}
pub fn key_box(record: &Value) -> Result<Value> {
    let state = payload(field(record, "manifest")?)?;
    let identity = &record["identity"];
    let id = field(&identity["device"], "id")?;
    let raw = open(
        field(identity, "wrapPrivate")?,
        state["boxes"][id].as_str().ok_or(ERROR)?,
    )?;
    let plain: Value = serde_json::from_str(&raw).map_err(|_| ERROR)?;
    if plain["room"] != state["room"]
        || plain["epoch"] != state["epoch"]
        || plain["topic"] != state["topic"]
        || bytes(field(&plain, "key")?)?.len() != 32
    {
        return Err(ERROR);
    }
    Ok(plain)
}
pub fn encode_frame(record: &Value, frame: &str) -> Result<String> {
    let state = payload(field(record, "manifest")?)?;
    let identity = &record["identity"];
    let id = field(&identity["device"], "id")?;
    let epoch = state["epoch"].as_u64().ok_or(ERROR)?;
    let input = format!(
        "FC2/frame\n{}\n{epoch}\n{id}\n{frame}",
        field(&state, "room")?
    );
    Ok(
        json!({"v":2,"d":id,"e":epoch,"f":frame,"s":sign(field(identity,"signPrivate")?,&input)?})
            .to_string(),
    )
}
pub fn decode_frame(record: &Value, encoded: &str) -> Result<String> {
    let state = payload(field(record, "manifest")?)?;
    let v: Value = serde_json::from_str(encoded).map_err(|_| ERROR)?;
    if v["v"] != 2 || v["e"] != state["epoch"] {
        return Err(ERROR);
    }
    let member = members(&state)?
        .iter()
        .find(|m| m["id"] == v["d"])
        .ok_or(ERROR)?;
    let frame = field(&v, "f")?;
    if frame.len() > 3800 {
        return Err(ERROR);
    }
    let input = format!(
        "FC2/frame\n{}\n{}\n{}\n{}",
        field(&state, "room")?,
        state["epoch"],
        field(&v, "d")?,
        frame
    );
    verify(field(member, "sign")?, &input, field(&v, "s")?)?;
    Ok(frame.into())
}
