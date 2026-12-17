"""Real Windows companion and installed palettes, synthetic IPC and audio only."""
import hashlib
import json
from pathlib import Path
import sys
from urllib.parse import urlsplit
from zipfile import ZipFile

from playwright.sync_api import expect, sync_playwright
from skin_ui_regression import SKIN_MOCK, shared, tab

base = sys.argv[1]
out = Path(sys.argv[2])
out.mkdir(parents=True, exist_ok=True)
assert urlsplit(base).hostname == '127.0.0.1' and urlsplit(base).scheme == 'http'


def check_strip_contrast(colors, tone):
    # Bound the centre band by mixing in black on light or white on dark.
    # The composite mask limits ALL strokes together to 14 / 255 here.
    def rgb(key):
        return bytes.fromhex(colors[key][1:])

    def luminance(channels):
        def linear(v):
            return v / 12.92 if v <= .04045 else ((v + .055) / 1.055) ** 2.4
        return .05 + sum(k * linear(x / 255) for k, x in zip((.2126, .7152, .0722), channels))

    overlay = 255 if tone == "dark" else 0
    center = [round((241 * x + 14 * overlay) / 255) for x in rgb("candidateBackground")]
    for role, bg in (("muted", center), ("candidateText", center), ("onSelection", rgb("selection"))):
        ratio = luminance(rgb(role)) / luminance(bg)
        assert max(ratio, 1 / ratio) >= 4.5, (tone, role, ratio)


def exercise(browser, pack, tone):
    with ZipFile(pack) as z:
        manifest = json.loads(z.read("manifest.json"))
        thumb = z.read(manifest["preview"])
    check_strip_contrast(manifest["themes"][tone]["colors"], tone)
    tag = pack.name.split(".")[1] + "-" + tone
    opts = dict(settings=dict(shared.SETTINGS, themeMode=tone, darkMode=tone == "dark"),
                ai=dict(shared.CONFIG, enabled=True, speechEnabled=True, textKeySaved=True, speechKeySaved=True))
    lib = dict(installed=True, active=True, hash=hashlib.sha256(pack.read_bytes()).hexdigest(), manifest=manifest)
    ctx = browser.new_context(viewport=dict(width=1120,height=780), color_scheme=tone, locale="zh-CN")
    ctx.add_init_script(shared.MOCK.replace("__FIXTURE_CONFIG__", json.dumps(opts)) + "\n" +
                        SKIN_MOCK.replace("__SKIN_CONFIG__", json.dumps(lib)))

    def local(route):
        if route.request.url.startswith(base):
            route.continue_()
        elif urlsplit(route.request.url).hostname == 'fcskin.localhost':
            route.fulfill(content_type="image/png",body=thumb)
        else:
            route.abort()

    ctx.route("**/*",local)
    page = ctx.new_page()
    page.set_default_timeout(5000)
    errors = []
    page.on('pageerror',lambda err: errors.append(str(err)))
    page.goto(base,wait_until='networkidle')
    expect(page.locator('html')).to_have_attribute('data-local-skin',manifest["id"])
    tab(page,'input')
    strip = page.locator('#cand-window-preview')
    expect(strip).to_have_attribute("data-glow", ",".join(manifest['themes'][tone]['glow']))
    expect(strip.locator('.cand-num')).to_have_text(list('12345'))
    idle = strip.screenshot()
    page.locator('#trial-input').fill('方寸 · 试打')
    pulse = strip.locator('.glow-pulse')
    expect(pulse).to_have_count(1)
    pulse.evaluate("el=>{let a=el.getAnimations()[0];a.pause();a.currentTime=155}")
    assert idle != strip.screenshot(path=out/(tag+'.png'))
    if 'frosted' in tag:
        page.screenshot(path=out/('input-'+tone+'.png'))
    pulse.evaluate("el=>el.getAnimations()[0].finish()")
    expect(pulse).to_have_count(0)
    assert idle == strip.screenshot()
    tab(page,'effects')
    page.locator('#play-strip-light').evaluate('el=>{for(let i=0;i<8;i++)el.click()}')
    expect(page.locator('#effects-strip .glow-pulse')).to_have_count(3)
    page.emulate_media(reduced_motion="reduce")
    expect(page.locator('.glow-pulse')).to_have_count(0)
    expect(page.locator('#play-strip-light')).to_be_disabled()
    page.emulate_media(reduced_motion="no-preference")
    page.emulate_media(forced_colors="active")
    expect(page.locator('#play-strip-light')).to_be_disabled()
    page.emulate_media(forced_colors="none")
    expect(page.locator('#play-strip-light')).to_be_enabled()
    page.locator('#first-plus').click()
    expect(page.locator('#first-val')).to_have_text('18.5 px')
    expect(page.locator('#effects-strip .cand-word').first).to_have_css('font-size','18.5px')
    page.set_viewport_size(dict(width=760,height=600))
    assert page.evaluate("document.documentElement.scrollWidth<=innerWidth")
    if 'frosted' in tag:
        page.locator('#play-strip-light').click()
        page.locator('#effects-strip .glow-pulse').last.evaluate('el=>{let a=el.getAnimations()[0];a.pause();a.currentTime=180}')
        page.screenshot(path=out/('effects-'+tone+'.png'))
        page.locator('#sw-glow').uncheck()
        expect(page.locator('.glow-pulse')).to_have_count(0)
        page.set_viewport_size(dict(width=1120,height=840))
        tab(page,'ai')
        shared.start_recording(page)
        page.evaluate("""() => {
          const processor = window.__aiFixture.audio.processors.at(-1);
          for (let i=0;i<42;i++) {
            const data = new Float32Array(4096).fill(10**(-2.8+2.55*Math.sin(i*.47)**2));
            processor.onaudioprocess({inputBuffer:{length:data.length,numberOfChannels:1,getChannelData:()=>data}});
          }
        }""")
        assert page.locator('#ai-meter i').evaluate_all('b=>new Set(b.map(x=>x.style.transform)).size')>10
        page.wait_for_timeout(150)
        page.screenshot(path=out/('voice-'+tone+'.png'))
        page.locator('#ai-cancel').click()
        expect(page.locator('#ai-meter')).to_be_hidden()
        expect(page.locator('#ai-meter')).to_have_attribute('aria-valuenow','0')
        assert not shared.count(page,"ai_transcribe")
    assert not errors, errors
    ctx.close()
    print('PASS',tag,flush=True)


with sync_playwright() as pw:
    browser=pw.chromium.launch(executable_path='/usr/bin/chromium',args=['--no-sandbox'])
    packs=sorted((Path(__file__).parents[1]/'installer/skins').glob('*.fcskin'))
    assert len(packs)==3
    for skin in packs:
        for mode in ("light","dark"):
            exercise(browser,skin,mode)
    browser.close()
