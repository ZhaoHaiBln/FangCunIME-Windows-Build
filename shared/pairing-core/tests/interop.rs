use fangcun_pairing_core::*;
use serde_json::{json, Value};
fn vectors() -> Value {
    serde_json::from_str(include_str!("../fixtures/vectors.json")).unwrap()
}
#[test]
fn python_jose_and_rust_interoperate() {
    let f = vectors();
    let owner = &f["owner"];
    let phone = &f["phone"];
    let initial = field(&f, "initial").unwrap();
    let paired = field(&f, "paired").unwrap();
    accept(
        initial,
        None,
        Some(&hash(field(&owner["device"], "sign").unwrap())),
    )
    .unwrap();
    accept(paired, Some(initial), None).unwrap();
    let a = key_box(&json!({"identity":owner,"manifest":paired})).unwrap();
    let b = key_box(&json!({"identity":phone,"manifest":paired})).unwrap();
    assert_eq!(a, b);
    assert_eq!(
        proof(
            field(&f, "secret").unwrap(),
            field(&f, "invite").unwrap(),
            &phone["device"],
            field(&f["claim"], "credentialHash").unwrap()
        )
        .unwrap(),
        f["claim"]["proof"]
    );
}
#[test]
fn ciphertext_signer_is_verified() {
    let f = vectors();
    let record = json!({"identity":f["owner"],"manifest":f["paired"]});
    assert_eq!(
        decode_frame(&record, field(&f, "wire").unwrap()).unwrap(),
        f["frame"]
    );
}
#[test]
fn removed_device_cannot_decrypt_new_epoch() {
    let f = vectors();
    accept(
        field(&f, "removed").unwrap(),
        Some(field(&f, "paired").unwrap()),
        None,
    )
    .unwrap();
    assert!(key_box(&json!({"identity":f["phone"],"manifest":f["removed"]})).is_err());
    assert!(decode_frame(
        &json!({"identity":f["owner"],"manifest":f["removed"]}),
        field(&f, "wire").unwrap()
    )
    .is_err());
}
#[test]
fn tampering_wrong_pin_and_rollback_fail() {
    let f = vectors();
    let initial = field(&f, "initial").unwrap();
    assert!(accept(initial, None, Some("wrong")).is_err());
    assert!(accept(initial, Some(field(&f, "paired").unwrap()), None).is_err());
    let mut state = payload(field(&f, "paired").unwrap()).unwrap();
    state["topic"] = json!(format!(
        "fc2_{}_0000000000000000",
        state["room"].as_str().unwrap()
    ));
    let attacker = identity("attacker").unwrap();
    let forged = jws(&attacker, &state).unwrap();
    assert!(accept(&forged, Some(initial), None).is_err());
}
#[test]
fn own_jwe_is_standard_and_authenticates_header() {
    let a = identity("A").unwrap();
    let box_value = seal(field(&a["device"], "wrap").unwrap(), "私密内容").unwrap();
    assert_eq!(
        open(field(&a, "wrapPrivate").unwrap(), &box_value).unwrap(),
        "私密内容"
    );
    let b = identity("B").unwrap();
    assert!(open(field(&b, "wrapPrivate").unwrap(), &box_value).is_err());
}
#[test]
fn rotation_changes_topic_and_key() {
    let f = vectors();
    let old = field(&f, "paired").unwrap();
    let next = next_manifest(&f["owner"], Some(old), &[f["owner"]["device"].clone()]).unwrap();
    accept(&next, Some(old), None).unwrap();
    assert_ne!(
        payload(old).unwrap()["topic"],
        payload(&next).unwrap()["topic"]
    );
    assert_ne!(
        key_box(&json!({"identity":f["owner"],"manifest":old})).unwrap()["key"],
        key_box(&json!({"identity":f["owner"],"manifest":next})).unwrap()["key"]
    );
}
#[test]
fn bootstrap_digest_matches_service_encoding() {
    assert_eq!(
        fangcun_pairing_core::hash("fangcun-v2-format-check"),
        "bnelms5pVxxbRYqqR4z85tTF85t1TBNe69qN9OCF0Y8"
    );
}
