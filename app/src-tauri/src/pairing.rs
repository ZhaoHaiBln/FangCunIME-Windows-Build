//! Pairing control never exposes permanent credentials to the WebView.
use crate::{settings, settings_io, sync_manager::ShareManager, sync_windows};
use crypto::field;
use fangcun_pairing_core as crypto;
use fs2::FileExt;
use futures_util::StreamExt;
use serde_json::{json, Value};
use std::{
    fs::{self, File, OpenOptions},
    io::Read,
    sync::{Arc, Mutex},
    time::{Duration, SystemTime, UNIX_EPOCH},
};
use tauri::AppHandle;
use zeroize::Zeroize;

pub const SERVER: &str = "https://clip.kivohub.site";
const REVOKED: &str = "设备授权已失效，请重新配对";
const INVITE_GONE: &str = "邀请已过期或取消，请重新添加设备";
const PHONE_CONFIRMED: &str = "配对成功，手机已安全保存连接";
const AWAITING_PHONE: &str = "电脑已授权，等待手机确认保存";
pub fn bootstrap_digest(share: &ShareManager) -> Result<Value, String> {
    let saved = match share.legacy_pairing_snapshot()? {
        Some(legacy) => legacy,
        None => load_record()?
            .and_then(|r| r.get("legacy").cloned())
            .ok_or("未保存旧版引导身份，请先配置旧版连接")?,
    };
    if field(&saved, "server")? != SERVER || field(&saved, "topic")?.starts_with("fc2_") {
        return Err("仅可导出 clip.kivohub.site 的旧版身份引导摘要".into());
    }
    let mut token = field(&saved, "token")?.to_string();
    if token.is_empty() {
        return Err("尚未保存旧版服务令牌，无法计算引导摘要".into());
    }
    let digest = crypto::hash(&token);
    token.zeroize();
    let hex: String = crypto::bytes(&digest)?
        .iter()
        .map(|b| format!("{b:02x}"))
        .collect();
    Ok(json!({"base64url":digest,"hex":hex}))
}
fn now() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|x| x.as_secs())
        .unwrap_or(0)
}
fn path() -> std::path::PathBuf {
    settings::data_dir().join("clipboard-pairing-v2.bin")
}

pub fn load_record() -> Result<Option<Value>, String> {
    let file = match File::open(path()) {
        Ok(f) => f,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(None),
        Err(_) => return Err("无法读取设备配对资料".into()),
    };
    let mut encoded = String::new();
    file.take(600001)
        .read_to_string(&mut encoded)
        .map_err(|_| "无法读取设备配对资料")?;
    if encoded.len() > 600000 {
        return Err("设备配对资料过大".into());
    }
    let mut plain = sync_windows::unprotect(&crypto::bytes(&encoded)?).map_err(str::to_string)?;
    let value = serde_json::from_slice(&plain).map_err(|_| "设备配对资料损坏".to_string());
    plain.zeroize();
    value.map(Some)
}
fn save_record(value: &Value) -> Result<(), String> {
    let mut plain = value.to_string().into_bytes();
    if plain.len() > 400000 {
        return Err("设备资料过大".into());
    }
    let protected = sync_windows::protect(&plain).map_err(str::to_string);
    plain.zeroize();
    settings_io::replace_limited(&path(), &crypto::b64(&protected?), 600000)
}
pub fn wire_record(server: &str, topic: &str) -> Result<Option<Value>, String> {
    if !topic.starts_with("fc2_") {
        return Ok(None);
    }
    let record = load_record()?.ok_or("请重新扫码配对")?;
    let state = crypto::payload(field(&record, "manifest")?)?;
    if server != SERVER
        || field(&record, "server")? != SERVER
        || field(&state, "topic")? != topic
        || record["revoked"] == true
    {
        return Err(REVOKED.into());
    }
    Ok(Some(record))
}
pub struct PairingManager {
    owner: Option<File>,
    gate: tokio::sync::Mutex<()>,
    status: Mutex<String>,
    client: reqwest::Client,
}
impl PairingManager {
    pub fn new() -> Arc<Self> {
        let owner = fs::create_dir_all(settings::data_dir())
            .ok()
            .and_then(|_| {
                OpenOptions::new()
                    .create(true)
                    .truncate(false)
                    .read(true)
                    .write(true)
                    .open(path().with_extension("lock"))
                    .ok()
            })
            .and_then(|f| f.try_lock_exclusive().ok().map(|_| f));
        Arc::new(Self {
            owner,
            gate: tokio::sync::Mutex::new(()),
            status: Mutex::new("在安卓方寸中扫码，连接你的电脑".into()),
            client: reqwest::Client::builder()
                .https_only(true)
                .redirect(reqwest::redirect::Policy::none())
                .timeout(Duration::from_secs(20))
                .build()
                .expect("TLS client"),
        })
    }
    async fn call(&self, path: &str, token: &str, value: Option<&Value>) -> Result<Value, String> {
        let url = format!("{SERVER}/pair/v2/{path}");
        let request = if let Some(value) = value {
            self.client
                .post(url)
                .header("Content-Type", "application/json")
                .body(value.to_string())
        } else {
            self.client.get(url)
        };
        let response = request
            .bearer_auth(token)
            .send()
            .await
            .map_err(|_| "无法连接配对服务，请稍后重试")?;
        if !response.status().is_success() {
            if path == "bootstrap" && matches!(response.status().as_u16(), 401 | 403) {
                return Err(
                    "首台设备引导尚未授权，请先登记这台电脑的引导摘要；旧版共享仍可使用".into(),
                );
            }
            return Err(match response.status().as_u16() {
                401 | 403 => REVOKED,
                404 => "扫码配对服务尚未部署，原有共享仍可使用",
                409 => "设备状态已变化，请刷新后重试",
                410 => INVITE_GONE,
                429 => "操作过于频繁，请稍后重试",
                _ => "配对服务暂不可用",
            }
            .into());
        }
        let mut bytes = Vec::new();
        let mut stream = response.bytes_stream();
        while let Some(part) = stream.next().await {
            bytes.extend(part.map_err(|_| "配对响应中断")?);
            if bytes.len() > 131072 {
                return Err("配对响应过大".into());
            }
        }
        serde_json::from_slice(&bytes).map_err(|_| "配对响应格式错误".into())
    }
    fn status(&self, text: &str) {
        if let Ok(mut status) = self.status.lock() {
            *status = text.to_string();
        }
    }
    pub fn snapshot(&self) -> Result<Value, String> {
        let record = load_record()?;
        let has_record = record.is_some();
        let mut devices = Vec::new();
        let mut invitation = Value::Null;
        let mut legacy_mode = false;
        let mut paired = false;
        if let Some(record) = record {
            legacy_mode = record["legacyMode"] == true;
            paired = record["revoked"] != true
                && record["bootstrapPending"] != true
                && record.get("manifest").is_some();
            if record["revoked"] != true && record.get("manifest").is_some() {
                let state = crypto::payload(field(&record, "manifest")?)?;
                for m in crypto::members(&state)? {
                    devices.push(json!({"id":m["id"],"name":m["name"],"local":m["id"]==record["identity"]["device"]["id"]}));
                }
                if let Some(inv) = record.get("invitation") {
                    if inv["expires"].as_u64().unwrap_or(0) > now()
                        && inv["committed"] != true
                        && inv["done"] != true
                    {
                        let code = field(inv, "code")?;
                        let svg = qrcode::QrCode::new(code.as_bytes())
                            .map_err(|_| "无法生成二维码")?
                            .render::<qrcode::render::svg::Color>()
                            .min_dimensions(280, 280)
                            .build();
                        invitation = json!({"code":code,"svg":svg,"expires":inv["expires"]});
                    }
                }
            }
        }
        Ok(
            json!({"devices":devices,"invitation":invitation,"legacyMode":legacy_mode,"paired":paired,"hasRecord":has_record,"status":self.status.lock().map(|s|s.clone()).unwrap_or_default()}),
        )
    }
    pub fn start(self: &Arc<Self>, app: AppHandle, share: Arc<ShareManager>) {
        let manager = Arc::clone(self);
        tauri::async_runtime::spawn(async move {
            loop {
                if manager.owner.is_some() {
                    let _guard = manager.gate.lock().await;
                    if let Err(e) = manager.refresh(&app, &share).await {
                        manager.status(&e);
                    }
                }
                tokio::time::sleep(Duration::from_millis(2500)).await;
            }
        });
    }
    pub async fn action(
        &self,
        app: &AppHandle,
        share: &Arc<ShareManager>,
        action: &str,
        device_id: Option<&str>,
        auto_send: bool,
    ) -> Result<Value, String> {
        if self.owner.is_none() {
            return Err("设备配对由另一个方寸窗口管理".into());
        }
        let _guard = self.gate.lock().await;
        let result = match action {
            "add" => self.add(app, share, auto_send).await,
            "cancel" => self.cancel().await,
            "legacy" => self.switch_mode(app, share, true).await,
            "paired" => self.switch_mode(app, share, false).await,
            "remove" => {
                self.remove(app, share, device_id.ok_or("请选择设备")?)
                    .await
            }
            "refresh" => self.refresh(app, share).await,
            _ => Err("未知的设备操作".into()),
        };
        if let Err(error) = result {
            self.status(&error);
            return Err(error);
        }
        self.snapshot()
    }
    async fn add(
        &self,
        app: &AppHandle,
        share: &Arc<ShareManager>,
        auto_send: bool,
    ) -> Result<(), String> {
        let mut record = load_record()?.unwrap_or(Value::Null);
        if record.is_null() {
            let identity = crypto::identity("我的电脑")?;
            let manifest = crypto::next_manifest(&identity, None, &[identity["device"].clone()])?;
            record = json!({"server":SERVER,"identity":identity,"manifest":manifest,"bootstrapPending":true,"legacy":share.legacy_pairing_snapshot()?});
            // Persist before bootstrap; a timeout/restart reuses exactly the same request.
            save_record(&record)?;
        }
        if record["bootstrapPending"] == true {
            let token = share.pairing_bootstrap_token()?;
            self.call("bootstrap",&token,Some(&json!({"manifest":record["manifest"],"credentialHash":crypto::hash(field(&record["identity"],"token")?)}))).await?;
            record
                .as_object_mut()
                .ok_or("配对资料无效")?
                .remove("bootstrapPending");
            save_record(&record)?;
        }
        if record["legacyMode"] == true {
            self.switch_mode(app, share, false).await?;
        }
        self.refresh(app, share).await?;
        record = load_record()?.ok_or("配对资料不可用")?;
        if record["revoked"] == true {
            return Err(REVOKED.into());
        }
        self.cancel().await?;
        record = load_record()?.ok_or("配对资料不可用")?;
        let state = crypto::payload(field(&record, "manifest")?)?;
        let identity = &record["identity"];
        let invitation = crypto::id();
        let secret = crypto::secret();
        let expires = now() + 170;
        let qr = json!({"v":2,"server":SERVER,"room":state["room"],"id":invitation,"secret":secret,"expires":expires,"signer":crypto::hash(field(&identity["device"],"sign")?)});
        let code = format!("fangcun-pair-v2:{}", crypto::b64(qr.to_string().as_bytes()));
        self.call(
            "invitations",
            field(identity, "token")?,
            Some(&json!({"id":invitation,"auth":crypto::hash(&secret),"expires":expires})),
        )
        .await?;
        record["invitation"] = json!({"id":invitation,"secret":secret,"expires":expires,"code":code,"autoSend":auto_send});
        save_record(&record)?;
        self.status("请用安卓方寸扫码；二维码约 3 分钟内有效");
        Ok(())
    }
    async fn cancel(&self) -> Result<(), String> {
        if let Some(mut record) = load_record()? {
            if let Some(inv) = record.get("invitation") {
                // Closing a QR dialog must not discard the receipt for a committed phone.
                if inv["committed"] == true {
                    return Ok(());
                }
                if inv["expires"].as_u64().unwrap_or(0) > now() {
                    self.call(
                        &format!("invitations/{}/cancel", field(inv, "id")?),
                        field(&record["identity"], "token")?,
                        Some(&json!({})),
                    )
                    .await?;
                }
                record
                    .as_object_mut()
                    .ok_or("配对资料无效")?
                    .remove("invitation");
                save_record(&record)?;
            }
        }
        Ok(())
    }
    async fn refresh(&self, app: &AppHandle, share: &Arc<ShareManager>) -> Result<(), String> {
        let Some(mut record) = load_record()? else {
            return Ok(());
        };
        if record["bootstrapPending"] == true
            || record["revoked"] == true
            || record["legacyMode"] == true
        {
            return Ok(());
        }
        let identity = record["identity"].clone();
        let token = field(&identity, "token")?;
        let previous = field(&record, "manifest")?.to_string();
        let state = crypto::payload(&previous)?;
        let response = match self
            .call(&format!("state?after={}", state["epoch"]), token, None)
            .await
        {
            Ok(v) => v,
            Err(e) if e == REVOKED => {
                record["revoked"] = json!(true);
                save_record(&record)?;
                share.revoke_pairing(app)?;
                self.status(REVOKED);
                return Ok(());
            }
            Err(e) => return Err(e),
        };
        let mut current = previous;
        for next in response["changes"].as_array().ok_or("设备列表格式无效")? {
            let next = next.as_str().ok_or("设备列表格式无效")?;
            crypto::accept(next, Some(&current), None)?;
            current = next.to_string();
        }
        if current != field(&record, "manifest")? {
            record["manifest"] = json!(current);
            crypto::key_box(&record)?;
            save_record(&record)?;
        }
        // Initial bootstrap only authorizes invitations. Keep the existing v1 route
        // until a signed membership change proves that another device joined.
        let paired = crypto::payload(field(&record, "manifest")?)?["epoch"]
            .as_u64()
            .unwrap_or(0)
            > 1;
        if paired {
            share.install_pairing(app, &record, false)?;
        }
        let Some(inv) = record.get("invitation").cloned() else {
            self.status(if paired {
                "设备授权列表已同步"
            } else {
                "添加设备后，用安卓方寸扫码"
            });
            return Ok(());
        };
        if inv["done"] == true {
            self.status(if inv["pendingManifest"] == record["manifest"] {
                PHONE_CONFIRMED
            } else {
                "设备授权列表已同步"
            });
            return Ok(());
        }
        // An admitted phone may save its configuration after the QR has expired.
        // Only the authenticated invitation status can confirm that final step.
        let status = match self
            .call(&format!("invitations/{}", field(&inv, "id")?), token, None)
            .await
        {
            Ok(status) => status,
            Err(error) if error == INVITE_GONE => {
                record
                    .as_object_mut()
                    .ok_or("配对资料无效")?
                    .remove("invitation");
                save_record(&record)?;
                self.status(if inv["committed"] == true {
                    "手机保存回执已过期，请核对设备列表"
                } else {
                    INVITE_GONE
                });
                return Ok(());
            }
            Err(error) => return Err(error),
        };
        if status["state"] == "committed" && inv["committed"] != true {
            share.set_enabled(app, true)?;
            share.set_auto_send(app, inv["autoSend"] == true)?;
            record["invitation"]["committed"] = json!(true);
            record["invitation"]["secret"] = Value::Null;
            record["invitation"]["code"] = Value::Null;
            save_record(&record)?;
        }
        if status["acknowledged"] == true {
            record["invitation"]["done"] = json!(true);
            record["invitation"]["secret"] = Value::Null;
            record["invitation"]["code"] = Value::Null;
            save_record(&record)?;
            self.status(PHONE_CONFIRMED);
            return Ok(());
        }
        if status["state"] == "committed" {
            self.status(AWAITING_PHONE);
            return Ok(());
        }
        if status["state"] == "claimed" {
            let claim = &status["claim"];
            let device = &claim["device"];
            let expected = crypto::proof(
                field(&inv, "secret")?,
                field(&inv, "id")?,
                device,
                field(claim, "credentialHash")?,
            )?;
            if field(claim, "proof")? != expected {
                return Err("扫码握手验证失败，请取消后重新生成二维码".into());
            }
            let next = if let Some(saved) = inv.get("pendingManifest") {
                saved.as_str().ok_or("配对资料无效")?.to_string()
            } else {
                let state = crypto::payload(field(&record, "manifest")?)?;
                let mut members = crypto::members(&state)?.clone();
                members.push(device.clone());
                crypto::next_manifest(&identity, Some(field(&record, "manifest")?), &members)?
            };
            record["invitation"]["pendingManifest"] = json!(next);
            save_record(&record)?;
            self.call(
                "commit",
                token,
                Some(&json!({"id":inv["id"],"manifest":next})),
            )
            .await?;
            record["manifest"] = json!(next);
            save_record(&record)?;
            share.install_pairing(app, &record, true)?;
            share.set_auto_send(app, inv["autoSend"] == true)?;
            record["invitation"]["committed"] = json!(true);
            record["invitation"]["secret"] = Value::Null;
            record["invitation"]["code"] = Value::Null;
            save_record(&record)?;
            self.status(AWAITING_PHONE);
        }
        Ok(())
    }
    async fn remove(
        &self,
        app: &AppHandle,
        share: &Arc<ShareManager>,
        id: &str,
    ) -> Result<(), String> {
        self.refresh(app, share).await?;
        let record = load_record()?.ok_or("尚未配对")?;
        if record["revoked"] == true || record["legacyMode"] == true {
            return Err(REVOKED.into());
        }
        let old = field(&record, "manifest")?;
        let state = crypto::payload(old)?;
        let members: Vec<_> = crypto::members(&state)?
            .iter()
            .filter(|m| m["id"] != id)
            .cloned()
            .collect();
        if members.is_empty() || members.len() + 1 != crypto::members(&state)?.len() {
            return Err("不能移除最后一台设备".into());
        }
        let next = crypto::next_manifest(&record["identity"], Some(old), &members)?;
        self.call(
            "remove",
            field(&record["identity"], "token")?,
            Some(&json!({"deviceId":id,"manifest":next})),
        )
        .await?;
        self.refresh(app, share).await
    }
    async fn switch_mode(
        &self,
        app: &AppHandle,
        share: &Arc<ShareManager>,
        legacy: bool,
    ) -> Result<(), String> {
        let mut record = load_record()?.ok_or("尚未保存扫码配对资料，当前可直接使用旧版连接")?;
        if legacy {
            // A relay outage must not prevent returning to the saved v1 route.
            let _ = self.cancel().await;
            record = load_record()?.ok_or("配对资料不可用")?;
            record
                .as_object_mut()
                .ok_or("配对资料无效")?
                .remove("invitation");
            share.set_enabled(app, false)?;
            record["legacyMode"] = json!(true);
            save_record(&record)?;
            share.restore_legacy_pairing(app, record.get("legacy"))?;
            self.status("当前使用旧版连接；扫码配对已暂停");
        } else {
            if record["revoked"] == true || record["bootstrapPending"] == true {
                return Err(REVOKED.into());
            }
            share.set_enabled(app, false)?;
            share.set_auto_send(app, false)?;
            if let Some(saved) = share.legacy_pairing_snapshot()? {
                record["legacy"] = saved;
            }
            record["legacyMode"] = json!(false);
            save_record(&record)?;
            self.refresh(app, share).await?;
            if load_record()?.is_some_and(|saved| saved["revoked"] == true) {
                return Err(REVOKED.into());
            }
            self.status("已切回扫码配对，请在下方开启共享");
        }
        Ok(())
    }
}
