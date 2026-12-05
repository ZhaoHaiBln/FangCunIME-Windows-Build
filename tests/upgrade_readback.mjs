// Read from the WebView of the installed EXE using its native commands.
import assert from "node:assert/strict";
import {setTimeout as wait} from "node:timers/promises";
const [port] = process.argv.slice(2);
let target;
let diagnostics = "debug endpoint did not respond";
for (let attempt = 0; attempt < 180 && !target; attempt++) {
  try {
    const listing = await (await fetch(`http://127.0.0.1:${port}/json/list`, {signal:AbortSignal.timeout(2000)})).json();
    diagnostics = "targets: " + listing.map(page => {
      const url = URL.parse(page.url);
      return `${page.type}:${url?.origin}${url?.pathname}`;
    }).join(", ");
    target = listing.find(page => {
      const url = URL.parse(page.url);
      return page.webSocketDebuggerUrl && ["page", "webview"].includes(page.type) &&
        url?.hostname === "tauri.localhost" && !url.searchParams.has("mode");
    });
  } catch (error) { diagnostics = error.cause?.code || error.message; }
  if (!target) await wait(250);
}
if (!target) {
  console.log("NOT VERIFIED: installed settings WebView unavailable on CI desktop (" + diagnostics + ")");
  process.exit(77);
}
const client = new WebSocket(target.webSocketDebuggerUrl);
await new Promise((resolve, reject) => {
  client.addEventListener("open", resolve, {once:true});
  client.addEventListener("error", reject, {once:true});
});
const expression = `(async () => {
  for (let attempt = 0; !window.__TAURI_INTERNALS__?.invoke && attempt < 100; attempt++)
    await new Promise(resolve => setTimeout(resolve, 50));
  const invoke = window.__TAURI_INTERNALS__.invoke;
  const settings = await invoke("load_settings");
  const library = await invoke("skin_library_snapshot");
  const words = await invoke("personal_dict_list");
  const history = await invoke("list_clipboard");
  return {scheme:settings.scheme, mode:settings.themeMode, pageSize:settings.pageSize,
    layout:settings.candidateLayout, glow:settings.typingGlow, active:library.activeId,
    renderedThemes:library.packs.filter(p => !p.unavailable && p.themes.light && p.themes.dark).map(p => p.id).sort(),
    activeManifest:library.active?.manifest?.id, words, history};
})()`;
const reply = await new Promise((resolve,reject) => {
  const timer = setTimeout(() => reject(new Error("Native readback timeout")), 25000);
  client.addEventListener("message", event => {
    const msg = JSON.parse(event.data);
    if (msg.id !== 1) return;
    clearTimeout(timer);
    if (msg.error || msg.result?.exceptionDetails) reject(new Error("Installed client could not read profile: " + JSON.stringify(msg.error || msg.result.exceptionDetails)));
    else resolve(msg.result.result.value);
  });
  client.send(JSON.stringify({id:1,method:"Runtime.evaluate",params:{expression,awaitPromise:true,returnByValue:true}}));
});
client.close();
assert.equal(reply.scheme, "pinyin");
assert.equal(reply.mode, "dark");
assert.equal(reply.pageSize, 8);
assert.equal(reply.layout, "single");
assert.equal(reply.glow, false);
assert.equal(reply.active, "local:fangcun.geek-mechanical");
assert.equal(reply.activeManifest, "fangcun.geek-mechanical");
assert.deepEqual(reply.renderedThemes, ["fangcun.frosted-glass","fangcun.geek-mechanical","fangcun.grass-mechanical"]);
assert.ok(reply.words.some(word => word.text === "银雾" && word.spelling === "yin wu"));
for (let i = 0; i <= 1; i++) {
  assert.ok(reply.history.some(item => item.id === `cb-upgrade-${i}` && item.text === `测试剪贴板 ${i}` && item.pinned === (i === 1)));
}
console.log("PASS installed client loaded settings, three original skin palettes, active skin, personal word and both clipboard history entries including pin state.");
