import { invoke, isTauri } from "@tauri-apps/api/core";

interface PersonalWord { text: string; spelling: string; }
const node = <T extends HTMLElement>(id: string) => document.getElementById(id) as T;
const panel = node<HTMLDetailsElement>("personal-dictionary");
const form = node<HTMLFormElement>("dictionary-form");
const text = node<HTMLInputElement>("dictionary-text");
const spelling = node<HTMLInputElement>("dictionary-spelling");
const list = node<HTMLUListElement>("dictionary-list");
const status = node("dictionary-status");
const error = node("dictionary-error");
const confirmation = node("dictionary-clear-confirm");
const native = isTauri();
let words: PersonalWord[] = [];
let loaded = false;
let busy = false;
let disposed = false;

function showError(failure: unknown): void {
  // These commands only return local dictionary errors; never render IPC values as HTML.
  const message = typeof failure === "string" ? failure.trim() : "";
  error.textContent = message && message.length <= 240 ? message : "个人词典操作失败，请重试";
  error.hidden = false;
}
function validResult(value: unknown): PersonalWord[] {
  if (!Array.isArray(value) || value.length > 500 || value.some(item => !item || typeof item.text !== "string" || typeof item.spelling !== "string")) {
    throw "个人词典返回格式不正确，请重新读取";
  }
  return value;
}
const forgetWord = node<HTMLInputElement>("forget-word");
forgetWord.addEventListener("input", updateControls);
node("forget-form").addEventListener("submit", async event => {
  event.preventDefault();
  const word = forgetWord.value.trim();
  if (!native || !loaded || busy || disposed || !word) return;
  busy = true; error.hidden = true; status.textContent = "正在重置词频…"; updateControls();
  try {
    const removed = await invoke<boolean>("personal_dict_forget", { text: word });
    if (disposed) return;
    status.textContent = removed ? "已忘记「" + word + "」的词频" : "没有找到该词的学习记录";
    if (removed) forgetWord.value = "";
  } catch (failure) {
    if (!disposed) { status.textContent = "重置失败，请重试"; showError(failure); }
  } finally { busy = false; if (!disposed) updateControls(); }
});
function updateControls(): void {
  forgetWord.disabled = busy;
  node<HTMLButtonElement>("forget-frequency").disabled = !native || !loaded || busy || !forgetWord.value.trim();
  panel.setAttribute("aria-busy", String(busy));
  text.disabled = busy;
  spelling.disabled = busy;
  node<HTMLButtonElement>("dictionary-add").disabled = !native || !loaded || busy || !text.value.trim() || !spelling.value.trim();
  node<HTMLButtonElement>("dictionary-reload").disabled = !native || busy;
  node<HTMLButtonElement>("dictionary-clear-learning").disabled = !native || !loaded || busy;
  node<HTMLButtonElement>("dictionary-clear-yes").disabled = !native || busy;
  node<HTMLButtonElement>("dictionary-clear-no").disabled = busy;
  list.querySelectorAll<HTMLButtonElement>("button").forEach(button => { button.disabled = busy; });
}
function renderList(): void {
  list.replaceChildren();
  for (const entry of words) {
    const row = document.createElement("li"); row.className = "dictionary-word";
    const label = document.createElement("span"); label.textContent = entry.text;
    const phonetic = document.createElement("small"); phonetic.textContent = entry.spelling; label.append(phonetic);
    const remove = document.createElement("button"); remove.type = "button"; remove.className = "mini-pill";
    remove.textContent = "删除"; remove.setAttribute("aria-label", "删除词语“" + entry.text + "”");
    remove.addEventListener("click", () => { void mutate("personal_dict_remove", entry, "已删除词语"); });
    row.append(label, remove); list.append(row);
  }
  if (!words.length) {
    const empty = document.createElement("li"); empty.className = "dictionary-help";
    empty.textContent = "还没有个人词语，可在上方添加。"; list.append(empty);
  }
}
async function reload(): Promise<void> {
  if (!native || busy || disposed) return;
  busy = true; error.hidden = true; status.textContent = "正在读取个人词典…"; updateControls();
  try {
    const result = validResult(await invoke<PersonalWord[]>("personal_dict_list"));
    if (disposed) return;
    words = result; loaded = true; renderList(); status.textContent = `已读取 ${words.length} / 500 条词语`;
  } catch (failure) {
    if (!disposed) { status.textContent = loaded ? "读取失败，已保留当前列表" : "读取失败，请重试"; showError(failure); }
  } finally { busy = false; if (!disposed) updateControls(); }
}
async function mutate(command: "personal_dict_add" | "personal_dict_remove", entry: PersonalWord, success: string): Promise<void> {
  if (!native || !loaded || busy || disposed) return;
  busy = true; error.hidden = true; status.textContent = "正在保存个人词典…"; updateControls();
  try {
    const result = validResult(await invoke<PersonalWord[]>(command, { text: entry.text, spelling: entry.spelling }));
    if (disposed) return;
    words = result; renderList(); status.textContent = `${success} · ${words.length} / 500 条`;
    if (command === "personal_dict_add") { text.value = ""; spelling.value = ""; }
  } catch (failure) {
    if (!disposed) { status.textContent = "保存失败，已保留词语和输入内容"; showError(failure); }
  } finally {
    busy = false;
    if (!disposed) { updateControls(); if (command === "personal_dict_add") text.focus(); }
  }
}
form.addEventListener("submit", event => {
  event.preventDefault();
  const entry = { text: text.value.trim(), spelling: spelling.value.trim() };
  if (!entry.text || !entry.spelling) return;
  // Complete phonetic and Han validation stays authoritative in the native engine.
  void mutate("personal_dict_add", entry, "已添加词语");
});
text.addEventListener("input", updateControls);
spelling.addEventListener("input", updateControls);
panel.addEventListener("toggle", () => { if (panel.open && !loaded) void reload(); });
node("dictionary-reload").addEventListener("click", () => { void reload(); });
node("dictionary-clear-learning").addEventListener("click", () => {
  if (busy || !loaded) return;
  confirmation.hidden = false; node("dictionary-clear-no").focus();
});
node("dictionary-clear-no").addEventListener("click", () => {
  if (busy) return;
  confirmation.hidden = true; node("dictionary-clear-learning").focus();
});
node("dictionary-clear-yes").addEventListener("click", async () => {
  if (!native || busy || confirmation.hidden || disposed) return;
  busy = true; error.hidden = true; status.textContent = "正在清空词频学习记录…"; updateControls();
  try {
    await invoke<void>("personal_dict_clear_learning");
    if (disposed) return;
    confirmation.hidden = true; status.textContent = "已清空词频学习，个人词典已保留";
  } catch (failure) {
    if (!disposed) { status.textContent = "清空失败，学习记录未确认删除，请重试"; showError(failure); }
  } finally { busy = false; if (!disposed) updateControls(); }
});
window.addEventListener("beforeunload", () => { disposed = true; });
if (!native) status.textContent = "界面预览 · 个人词典需在方寸桌面伴侣中使用";
updateControls();
