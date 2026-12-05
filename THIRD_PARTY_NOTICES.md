# 第三方数据与组件声明

- 项目：iDvel/rime-ice
- 使用内容：`cn_dicts` 字表与基础词库，`double_pinyin_flypy.schema.yaml` 的小鹤双拼 algebra 规则。
- 许可证：GNU General Public License v3.0（GPL-3.0）。
- 上游：https://github.com/iDvel/rime-ice

本工程未复制 Trime 或其他 GPL 输入法的代码实现；引擎与 Windows TSF 服务为独立实现。词库与规则沿数据授权路线使用。若公开发布衍生软件，需履行按 GPL-3.0 开源的义务。

## 本地皮肤包的归档与图像组件

Windows 伴侣使用以下 Rust 组件读取 ZIP、校验 CRC、解压 PNG 并检查图像。具体解析边界由方寸的 `.fcskin v1` 规范限定；没有复制其他输入法的皮肤实现。

| 组件 | 版本范围 | 上游 | 许可与随附文本 |
| --- | --- | --- | --- |
| zip | 0.6.6 | https://github.com/zip-rs/zip | MIT：[文本](licenses/skin-pack/zip-LICENSE) |
| png | 0.17.16 | https://github.com/image-rs/image-png | MIT / Apache-2.0：[MIT](licenses/skin-pack/png-LICENSE-MIT)、[Apache](licenses/skin-pack/png-LICENSE-APACHE) |
| crc32fast | 1.x | https://github.com/srijs/rust-crc32fast | MIT / Apache-2.0：[MIT](licenses/skin-pack/crc32fast-LICENSE-MIT)、[Apache](licenses/skin-pack/crc32fast-LICENSE-APACHE) |
| flate2 | 1.x | https://github.com/rust-lang/flate2-rs | MIT / Apache-2.0：[MIT](licenses/skin-pack/flate2-LICENSE-MIT)、[Apache](licenses/skin-pack/flate2-LICENSE-APACHE) |

## 个人词典

Windows 伴侣使用 rusqlite 0.32 和 libsqlite3-sys 0.30 访问现有个人词典数据库。这两个组件使用 MIT 许可，随附 [许可文本](licenses/rusqlite-LICENSE)。随库编译的 SQLite 属于 [公有领域](https://sqlite.org/copyright.html)。

## 剪贴板扫码配对 v2

- qrcode 0.14.1（https://github.com/kennytm/qrcode-rust），二维码 SVG 编码，MIT / Apache-2.0。
- RustCrypto p256 0.13.2、hmac 0.12.1（https://github.com/RustCrypto），P-256 ECDH/ES256 与握手 HMAC，MIT / Apache-2.0。共享协议沿用 AES-GCM、SHA-2、rand、base64、serde_json、zeroize 等依赖，完整锁定版本见 `app/src-tauri/Cargo.lock` 和 `shared/pairing-core/Cargo.lock`。
- 新增组件许可原文位于 `licenses/pairing/`，与现有 `licenses/` 一起进入 Windows 分发包。协议实现为方寸源码；不把 JOSE 组合称为端到端协议审计认证。

## 单实例窗口管理

`tauri-plugin-single-instance` 2.5.5（https://github.com/tauri-apps/plugins-workspace）用于将重复启动转交已有 Windows 伴侣窗口，MIT / Apache-2.0 双许可；随包附 [MIT](licenses/single-instance/LICENSE_MIT) 和 [Apache-2.0](licenses/single-instance/LICENSE_APACHE-2.0) 文本。
