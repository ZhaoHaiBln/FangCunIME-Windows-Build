"""Feature-retention checks for the redesigned real Tauri frontend.

Runs actual local Vite modules in Chromium with deterministic IPC. It does not
claim Windows WebView2, TSF, database, microphone, or network-service acceptance.
"""
from __future__ import annotations

import argparse
import importlib.util
import json
from pathlib import Path
import shutil
import sys
from datetime import datetime, timezone
from xml.etree import ElementTree as ET

from playwright.sync_api import expect, sync_playwright

sys.dont_write_bytecode = True
spec = importlib.util.spec_from_file_location("companion", Path(__file__).with_name("ui_regression.py"))
assert spec and spec.loader
ui = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ui)
ui.MOCK = ui.MOCK.replace("window.__fixture = fixture;", r"""
  fixture.words=[{text:'方寸',spelling:'fang cun'}];
  fixture.deferDictionary=false;fixture.pendingDictionary=[];fixture.learningCleared=0;
  fixture.commitDictionary=(command,args)=>{
    if(command==='personal_dict_clear_learning'){fixture.learningCleared++;return null;}
    if(command==='personal_dict_add'){
      if(!/^[\u3400-\u9fff]{1,32}$/.test(args.text) || !/^[a-zü:]+(?:[ '\-][a-zü:]+)*$/i.test(args.spelling))throw '请填写词语和逐字完整拼音';
      if(!fixture.words.some(word=>word.text===args.text&&word.spelling===args.spelling))fixture.words.push(clone(args));
    } else if(command==='personal_dict_remove')fixture.words=fixture.words.filter(word=>word.text!==args.text||word.spelling!==args.spelling);
    return clone(fixture.words);
  };
  fixture.finishDictionary=()=>{const pending=fixture.pendingDictionary.shift();if(!pending)throw Error('No pending dictionary operation');try{pending.resolve(fixture.commitDictionary(pending.command,pending.args));}catch(error){pending.reject(error);}};
  window.__fixture = fixture;
""")
ui.MOCK = ui.MOCK.replace("if (command === 'list_clipboard')", r"""
      if(command==='personal_dict_list')return clone(fixture.words);
      if(['personal_dict_add','personal_dict_remove','personal_dict_clear_learning'].includes(command)){
        if(fixture.deferDictionary)return await new Promise((resolve,reject)=>fixture.pendingDictionary.push({command,args:clone(args),resolve,reject}));
        return fixture.commitDictionary(command,args);
      }
      if (command === 'list_clipboard')
""")


def dictionary(page):
    ui.tab(page, "input")
    page.locator("#personal-dictionary > summary").click()
    expect(page.locator("#dictionary-list .dictionary-word")).to_have_count(1)
    expect(page.locator("#dictionary-add")).to_be_disabled()


def approved_palette(browser, tone):
    with ui.app(browser, mode=tone) as page:
        expected = {
            "light": {"shell": "rgb(246, 247, 251)", "accent": "rgb(48, 70, 168)", "caret": "rgb(233, 165, 32)", "window": "rgb(252, 252, 255)"},
            "dark": {"shell": "rgb(20, 26, 45)", "accent": "rgb(143, 163, 255)", "caret": "rgb(245, 193, 90)", "window": "rgb(30, 36, 58)"},
        }[tone]
        actual = page.evaluate("""() => ({shell:getComputedStyle(document.querySelector('.win-shell')).backgroundColor,
            accent:getComputedStyle(document.querySelector('#cand-window-preview .is-selected')).backgroundColor,
            caret:getComputedStyle(document.querySelector('#cand-window-preview .cand-caret')).backgroundColor,
            window:getComputedStyle(document.querySelector('#cand-window-preview')).backgroundColor})""")
        ui.check(actual == expected, f"Approved blue/gold {tone} palette mismatch: {actual}")
        expect(page.locator("#sidebar-nav button")).to_have_count(7)
        for pane in ("general", "input", "theme", "effects", "clipboard", "ai", "about"):
            ui.tab(page, pane)
            expect(page.locator(f'[data-tab="{pane}"]')).to_have_attribute("aria-current", "page")
            ui.no_horizontal_overflow(page)
        ui.tab(page, "input")
        ui.shot(page, f"redesign-input-{tone}")
        ui.tab(page, "general")
        ui.shot(page, f"redesign-general-{tone}")


def candidate_layouts(browser):
    with ui.app(browser, mode="light", width=760, height=600) as page:
        for layout in ("double", "single", "vertical"):
            page.locator("#sel-candidate-layout").select_option(layout)
            page.wait_for_function("layout=>window.__fixture.settings.candidateLayout===layout", arg=layout)
            expect(page.locator("#cand-window-preview")).to_have_attribute("data-candidate-layout", layout)
            expect(page.locator("#cand-window-preview .cand-word")).to_have_count(5)
            ui.no_horizontal_overflow(page)
        ui.check(page.evaluate("window.__fixture.settings.shiftToggleEnglish"), "Redesign changed Shift preference")
        ui.check(page.evaluate("window.__fixture.settings.clipboardEnabled"), "Redesign changed clipboard setting")


def dictionary_add_remove_and_lazy_load(browser):
    with ui.app(browser) as page:
        ui.check(ui.count(page, "personal_dict_list") == 0, "Dictionary must load only on deliberate expansion")
        page.locator("#settings-search").fill("个人词典")
        expect(page.locator("#personal-dictionary")).to_have_attribute("open", "")
        expect(page.locator("#dictionary-list .dictionary-word")).to_have_count(1)
        ui.wait_count(page, "personal_dict_list", 1)
        page.locator("#dictionary-text").fill("测试")
        page.locator("#dictionary-spelling").fill("ce shi")
        page.locator("#dictionary-add").click()
        expect(page.locator("#dictionary-list .dictionary-word")).to_have_count(2)
        expect(page.locator("#dictionary-text")).to_have_value("")
        expect(page.locator("#dictionary-spelling")).to_have_value("")
        ui.check(page.evaluate("window.__fixture.calls.find(c=>c.command==='personal_dict_add').args") == {"text": "测试", "spelling": "ce shi"}, "Dictionary IPC contract was changed")
        page.get_by_role("button", name="删除词语“测试”", exact=True).click()
        expect(page.locator("#dictionary-list .dictionary-word")).to_have_count(1)
        expect(page.locator("#dictionary-list")).to_contain_text("方寸")


def dictionary_failures_and_inert_content(browser):
    with ui.app(browser) as page:
        dictionary(page)
        page.locator("#dictionary-text").fill("测试")
        page.locator("#dictionary-spelling").fill("ce shi")
        page.evaluate("window.__fixture.fail('personal_dict_add')")
        page.locator("#dictionary-add").click()
        expect(page.locator("#dictionary-error")).to_be_visible()
        expect(page.locator("#dictionary-text")).to_have_value("测试")
        expect(page.locator("#dictionary-spelling")).to_have_value("ce shi")
        expect(page.locator("#dictionary-list .dictionary-word")).to_have_count(1)
        page.locator("#dictionary-add").click()
        expect(page.locator("#dictionary-list .dictionary-word")).to_have_count(2)
        page.evaluate("window.__fixture.words.push({text:'<img src=x onerror=alert(1)>',spelling:'safe text'})")
        page.locator("#dictionary-reload").click()
        expect(page.locator("#dictionary-list")).to_contain_text("<img src=x onerror=alert(1)>")
        ui.check(page.locator("#dictionary-list img").count() == 0, "Dictionary text must never become markup")


def dictionary_busy_and_confirmation(browser):
    with ui.app(browser) as page:
        dictionary(page)
        page.locator("#dictionary-clear-learning").click()
        expect(page.locator("#dictionary-clear-confirm")).to_be_visible()
        ui.check(ui.count(page, "personal_dict_clear_learning") == 0, "Opening confirmation must not clear learning")
        page.locator("#dictionary-clear-no").click()
        expect(page.locator("#dictionary-clear-confirm")).to_be_hidden()
        page.locator("#dictionary-clear-learning").click()
        page.evaluate("window.__fixture.deferDictionary=true")
        page.locator("#dictionary-clear-yes").click()
        ui.wait_count(page, "personal_dict_clear_learning", 1)
        expect(page.locator("#dictionary-clear-yes")).to_be_disabled()
        expect(page.locator("#dictionary-reload")).to_be_disabled()
        page.evaluate("window.__fixture.finishDictionary()")
        expect(page.locator("#dictionary-clear-confirm")).to_be_hidden()
        expect(page.locator("#dictionary-status")).to_contain_text("个人词典已保留")
        expect(page.locator("#dictionary-list .dictionary-word")).to_have_count(1)
        ui.check(page.evaluate("window.__fixture.learningCleared") == 1, "Learning clear must run once")


def dictionary_initial_read_rejection(browser):
    with ui.app(browser, failures={"personal_dict_list": 1}) as page:
        page.locator("#personal-dictionary > summary").click()
        expect(page.locator("#dictionary-error")).to_be_visible()
        expect(page.locator("#dictionary-add")).to_be_disabled()
        page.locator("#dictionary-reload").click()
        expect(page.locator("#dictionary-list .dictionary-word")).to_have_count(1)
        expect(page.locator("#dictionary-error")).to_be_hidden()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    ui.OUT = args.output.resolve(); ui.OUT.mkdir(parents=True, exist_ok=True)
    with sync_playwright() as playwright:
        browser = playwright.chromium.launch(executable_path=shutil.which("chromium"), headless=True, args=["--no-sandbox", "--disable-dev-shm-usage"])
        for name, operation in [
            ("approved_light_full_navigation", lambda browser: approved_palette(browser, "light")),
            ("approved_dark_full_navigation", lambda browser: approved_palette(browser, "dark")),
            ("candidate_layouts_and_saved_behaviour", candidate_layouts),
            ("dictionary_lazy_add_remove", dictionary_add_remove_and_lazy_load),
            ("dictionary_failure_draft_and_inert_content", dictionary_failures_and_inert_content),
            ("dictionary_busy_and_explicit_learning_confirmation", dictionary_busy_and_confirmation),
            ("dictionary_read_failure_retry", dictionary_initial_read_rejection),
        ]:
            ui.run_case(name, lambda operation=operation: operation(browser))
        browser.close()
    ui.run_case("no_external_requests", lambda: ui.check(not ui.UNEXPECTED_NETWORK, "Unexpected external requests"))
    result = {"checked_at": datetime.now(timezone.utc).isoformat(), "platform": "Linux Chromium actual Tauri frontend, deterministic IPC; not native Windows acceptance", "tests": len(ui.RESULTS), "failures": sum(not row["passed"] for row in ui.RESULTS), "results": ui.RESULTS}
    (ui.OUT / "redesign-ui-regression.json").write_text(json.dumps(result, ensure_ascii=False, indent=2) + "\n")
    suite = ET.Element("testsuite", name="WindowsRedesignRetention", tests=str(result["tests"]), failures=str(result["failures"]), errors="0", skipped="0")
    for row in ui.RESULTS:
        case = ET.SubElement(suite, "testcase", classname="WindowsRedesignRetention", name=row["name"], time=str(row["seconds"]))
        if not row["passed"]: ET.SubElement(case, "failure").text = row["error"]
    ET.ElementTree(suite).write(ui.OUT / "redesign-ui-regression.xml", encoding="utf-8", xml_declaration=True)
    print(json.dumps({key: result[key] for key in ("tests", "failures", "platform")}, ensure_ascii=False), flush=True)
    raise SystemExit(bool(result["failures"]))


if __name__ == "__main__":
    main()
