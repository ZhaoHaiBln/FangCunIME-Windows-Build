import { invoke } from "@tauri-apps/api/core";
interface PairingState {
  devices: { id: string; name: string; local: boolean }[];
  status: string;
  invitation: null | { code: string; svg: string; expires: number };
  legacyMode?: boolean;
  paired?: boolean;
  hasRecord?: boolean;
}
export function initPairing(): void {
  const root = document.getElementById("pairing-card");
  if (!root) return;
  const status = document.getElementById("pairing-status")!;
  const list = document.getElementById("pairing-devices")!;
  const add = document.getElementById("pairing-add") as HTMLButtonElement;
  const dialog = document.getElementById("pairing-dialog") as HTMLDialogElement;
  const qr = document.getElementById("pairing-qr") as HTMLImageElement;
  const code = document.getElementById("pairing-code") as HTMLTextAreaElement;
  const remaining = document.getElementById("pairing-remaining")!;
  const mode = document.getElementById("pairing-mode") as HTMLButtonElement;
  const bootstrap = document.getElementById("pairing-bootstrap-dialog") as HTMLDialogElement;
  const bootstrapValue = document.getElementById("pairing-bootstrap-value") as HTMLTextAreaElement;
  const bootstrapHex = document.getElementById("pairing-bootstrap-hex") as HTMLTextAreaElement;
  const bootstrapMessage = document.getElementById("pairing-bootstrap-message")!;
  document.getElementById("pairing-bootstrap")!.onclick = async () => {
    try {
      const value = await invoke<{base64url: string; hex: string}>("pairing_bootstrap_digest");
      bootstrapValue.value = value.base64url; bootstrapHex.value = value.hex;
      bootstrapMessage.textContent = "不包含令牌原文；此摘要不能替代登录凭据。";
      bootstrap.showModal();
    } catch (error) { status.textContent = typeof error === "string" ? error : "摘要导出失败，请检查旧版连接"; }
  };
  document.getElementById("pairing-bootstrap-copy")!.onclick = async () => {
    try { await invoke("pairing_copy_bootstrap_digest"); bootstrapMessage.textContent = "登记值已复制，请交给服务管理员。"; }
    catch { bootstrapMessage.textContent = "复制失败，请重新导出摘要。"; }
  };
  document.getElementById("pairing-bootstrap-close")!.onclick = () => bootstrap.close();
  bootstrap.addEventListener("close", () => { bootstrapValue.value = ""; bootstrapHex.value = ""; });
  let busy = false;
  let state: PairingState | null = null;
  let lastSvg = "";
  const render = (next: PairingState): void => {
    state = next; status.textContent = next.status; list.replaceChildren();
    mode.hidden = !next.hasRecord || (!!next.legacyMode && !next.paired);
    mode.textContent = next.legacyMode ? "切回扫码配对" : "切换到旧版连接（v1）";
    mode.disabled = busy;
    for (const device of next.devices) {
      const row = document.createElement("div"); row.className = "pairing-device";
      const name = document.createElement("span"); name.textContent = device.name + (device.local ? "（本机）" : ""); row.append(name);
      if (next.devices.length > 1) {
        const remove = document.createElement("button"); remove.className = "mini-pill"; remove.textContent = "移除"; remove.disabled = busy || !!next.legacyMode;
        remove.onclick = () => { if (window.confirm(`移除 ${device.name}？该设备将停止同步，已收到的内容不会远程删除。`)) void action("remove", device.id); };
        row.append(remove);
      }
      list.append(row);
    }
    if (next.invitation && dialog.open) {
      if (lastSvg !== next.invitation.svg) { lastSvg = next.invitation.svg; qr.src = "data:image/svg+xml;charset=utf-8," + encodeURIComponent(lastSvg); }
      qr.hidden = false; code.value = next.invitation.code;
      remaining.textContent = `剩余 ${Math.max(0, Math.ceil(next.invitation.expires - Date.now() / 1000))} 秒 · 仅限自己的设备`;
    } else if (dialog.open) {
      qr.hidden = true; qr.removeAttribute("src"); code.value = ""; remaining.textContent = next.status;
    }
  };
  const action = async (name: string, deviceId: string | null = null): Promise<void> => {
    if (busy) return; busy = true; add.disabled = true;
    try {
      const value = await invoke<PairingState>("pairing_action", { action: name, deviceId, autoSend: (document.getElementById("pairing-auto-send") as HTMLInputElement).checked });
      if (name === "add" && !dialog.open) dialog.showModal();
      render(value);
    } catch (error) { status.textContent = typeof error === "string" ? error : "设备操作未完成，请重试"; }
    finally { busy = false; add.disabled = false; mode.disabled = false; list.querySelectorAll("button").forEach(b => b.disabled = !!state?.legacyMode); }
  };
  add.onclick = () => { void action("add"); };
  mode.onclick = () => { if (window.confirm("切换会暂停同步并保留两种模式的连接资料，切换后需手动开启共享。继续？")) void action(state?.legacyMode ? "paired" : "legacy"); };
  document.getElementById("pairing-close")!.onclick = () => dialog.close();
  dialog.addEventListener("close", () => { qr.removeAttribute("src"); code.value = ""; lastSvg = ""; if (state?.invitation) void action("cancel"); });
  document.getElementById("pairing-copy")!.onclick = async () => {
    try { await invoke("pairing_copy_code"); remaining.textContent = "临时配对码已复制，请只发送给自己的手机"; }
    catch { remaining.textContent = "配对码未能复制，请重新生成"; }
  };
  code.addEventListener("copy", event => { event.preventDefault(); document.getElementById("pairing-copy")!.click(); });
  const poll = async (): Promise<void> => {
    if (!document.hidden && !busy && (root.offsetParent !== null || dialog.open)) {
      try { render(await invoke<PairingState>("pairing_snapshot")); }
      catch { status.textContent = "设备配对需在方寸 Windows 客户端中使用"; }
    }
    window.setTimeout(() => void poll(), 2000);
  };
  void poll();
}
