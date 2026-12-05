// Exercise the registered, installed TIP through a real RichEdit document and Windows TSF.
// The harness sends virtual keys to the system keystroke manager; it never supplies the output text.
#define NOMINMAX
#include <windows.h>
#include <msctf.h>
#include <richedit.h>
#include <wrl/client.h>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>
#include "../tsf/include/Guid.hpp"
#include "installed_typing_store.hpp"
#include "installed_typing_thread.hpp"

using Microsoft::WRL::ComPtr;
using namespace fangcun::tsf;

static void pump(DWORD duration) {
    const auto deadline = GetTickCount64() + duration;
    do {
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 20, QS_ALLINPUT);
    } while (GetTickCount64() < deadline);
}

static HWND candidateWindow() {
    HWND window = nullptr;
    EnumThreadWindows(GetCurrentThreadId(), [](HWND hwnd, LPARAM data) -> BOOL {
        wchar_t name[100]{};
        GetClassNameW(hwnd, name, 100);
        if (wcscmp(name, L"FangCunCandidateWindowClass") || !IsWindowVisible(hwnd)) return TRUE;
        *reinterpret_cast<HWND*>(data) = hwnd;
        return FALSE;
    }, reinterpret_cast<LPARAM>(&window));
    return window;
}

static bool press(ITfKeystrokeMgr* mgr, ITfKeyEventSink* direct, ITfContext* context, WPARAM key) {
    BOOL eaten = FALSE;
    const LPARAM flags = 1 | (static_cast<LPARAM>(MapVirtualKeyW(static_cast<UINT>(key), MAPVK_VK_TO_VSC)) << 16);
    HRESULT hr = direct ? direct->OnTestKeyDown(context, key, flags, &eaten) : mgr->TestKeyDown(key, flags, &eaten);
    if (FAILED(hr) || !eaten) return false;
    hr = direct ? direct->OnKeyDown(context, key, flags, &eaten) : mgr->KeyDown(key, flags, &eaten);
    if (FAILED(hr) || !eaten) return false;
    const LPARAM released = flags | static_cast<LPARAM>(0xC0000000u);
    hr = direct ? direct->OnTestKeyUp(context, key, released, &eaten) : mgr->TestKeyUp(key, released, &eaten);
    if (SUCCEEDED(hr) && eaten) {
        if (direct) direct->OnKeyUp(context, key, released, &eaten);
        else mgr->KeyUp(key, released, &eaten);
    }
    pump(90);
    return true;
}

static std::wstring documentText(HWND edit) {
    wchar_t text[128]{};
    GetWindowTextW(edit, text, 128);
    return text;
}

static int result(int code, const char* reason, HRESULT hr = S_OK) {
    std::printf("TYPING_RESULT=%s reason=%s hr=0x%08lx\n", code == 0 ? "PASS" : code == 77 ? "UNVERIFIED" : "FAIL", reason, static_cast<unsigned long>(hr));
    return code;
}

static bool captureCandidate(HWND hwnd, const wchar_t* path) {
    RECT r{};
    if (!GetClientRect(hwnd, &r) || r.right <= 0 || r.bottom <= 0 || r.right > 3500 || r.bottom > 500) return false;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = r.right;
    bi.bmiHeader.biHeight = -r.bottom;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void* pixels = nullptr;
    HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &pixels, nullptr, 0);
    if (!bmp || !pixels) { if (bmp) DeleteObject(bmp); DeleteDC(dc); return false; }
    HGDIOBJ old = SelectObject(dc, bmp);
    // Render just the controlled process's candidate window, never the full runner desktop.
    bool ok = PrintWindow(hwnd, dc, 2 /* PW_RENDERFULLCONTENT */) != FALSE;
    GdiFlush();
    const DWORD bytes = r.right * r.bottom * 4;
    if (ok) {
        auto* colors = static_cast<const DWORD*>(pixels);
        LONG nonuniform = 0;
        for (DWORD n = 0; n < bytes / 4; ++n) if ((colors[n] & 0xffffff) != (colors[0] & 0xffffff)) ++nonuniform;
        ok = nonuniform > 150;
    }
    if (ok) {
        BITMAPFILEHEADER header{};
        header.bfType = 0x4D42;
        header.bfOffBits = sizeof(header) + sizeof(bi.bmiHeader);
        header.bfSize = header.bfOffBits + bytes;
        FILE* out = _wfopen(path, L"wb");
        ok = out && fwrite(&header, sizeof(header), 1, out) == 1 && fwrite(&bi.bmiHeader, sizeof(bi.bmiHeader), 1, out) == 1 && fwrite(pixels, bytes, 1, out) == 1;
        if (out) fclose(out);
    }
    SelectObject(dc, old); DeleteObject(bmp); DeleteDC(dc);
    return ok;
}

int wmain(int argc, wchar_t** argv) {
    if (argc != 3) return result(1, "expected-installed-directory-and-candidate-bitmap-path");
    if (FAILED(OleInitialize(nullptr))) return result(77, "OLE-unavailable");
    SetProcessDPIAware();
    ComPtr<ITfThreadMgr> thread;
    HRESULT hr = CoCreateInstance(CLSID_TF_ThreadMgr, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&thread));
    if (FAILED(hr)) return result(77, "system-TSF-unavailable", hr);
    TfClientId tid = TF_CLIENTID_NULL;
    if (FAILED(hr = thread->Activate(&tid))) return result(77, "TSF-thread-activation-unavailable", hr);
    if (!LoadLibraryW(L"Msftedit.dll")) return result(77, "system-RichEdit-unavailable");
    HWND parent = CreateWindowExW(0, L"STATIC", L"FangCun installed input test", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 100, 100, 640, 240, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    HWND edit = CreateWindowExW(0, L"RICHEDIT50W", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_MULTILINE, 10, 10, 580, 130, parent, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!edit || !parent) return result(77, "desktop-editor-unavailable");
    SendMessageW(edit, EM_SETEDITSTYLE, SES_USECTF, SES_USECTF);
    ShowWindow(parent, SW_SHOW); SetForegroundWindow(parent); SetActiveWindow(parent); SetFocus(edit); pump(500);
    ComPtr<ITfInputProcessorProfileMgr> profiles;
    if (FAILED(hr = CoCreateInstance(CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&profiles)))) return result(77, "system-profile-manager-unavailable", hr);
    TF_INPUTPROCESSORPROFILE info{};
    if (FAILED(hr = profiles->GetProfile(TF_PROFILETYPE_INPUTPROCESSOR, kLangIdZhCn, CLSID_FangCunTextService, GUID_FangCunProfile_Flypy, nullptr, &info))) return result(1, "installed-profile-missing", hr);
    hr = profiles->ActivateProfile(TF_PROFILETYPE_INPUTPROCESSOR, kLangIdZhCn, CLSID_FangCunTextService, GUID_FangCunProfile_Flypy, nullptr, TF_IPPMF_DONTCARECURRENTINPUTLANGUAGE | TF_IPPMF_FORPROCESS | TF_IPPMF_ENABLEPROFILE);
    const bool activationAccepted = SUCCEEDED(hr);
    SetFocus(edit); pump(1500);
    TF_INPUTPROCESSORPROFILE active{};
    hr = profiles->GetActiveProfile(GUID_TFCAT_TIP_KEYBOARD, &active);
    const bool profileActive = activationAccepted && SUCCEEDED(hr) && IsEqualGUID(active.clsid, CLSID_FangCunTextService)
                               && IsEqualGUID(active.guidProfile, GUID_FangCunProfile_Flypy);
    ComPtr<ITfDocumentMgr> document;
    ComPtr<ITfContext> context;
    ComPtr<TestTextStore> store;
    if (FAILED(thread->GetFocus(&document)) || !document || FAILED(document->GetTop(&context)) || !context) {
        puts("RICHEDIT_TYPING=UNVERIFIED reason=RichEdit-has-no-TSF-input-context");
        // Register an editable application document explicitly, as TSF-aware editors do.
        // Use a separate display window; the original RichEdit cannot own these edits.
        ShowWindow(edit, SW_HIDE);
        edit = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 10, 10, 580, 130,
                               parent, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!edit) return result(77, "explicit-text-store-view-unavailable");
        SetFocus(edit);
        store.Attach(new TestTextStore(edit));
        document.Reset(); context.Reset();
        if (FAILED(hr = thread->CreateDocumentMgr(&document))) return result(77, "system-document-manager-creation-failed", hr);
        TfEditCookie cookie = 0;
        if (FAILED(hr = document->CreateContext(tid, 0, static_cast<ITextStoreACP*>(store.Get()), &context, &cookie))) return result(77, "system-context-creation-failed", hr);
        if (FAILED(hr = document->Push(context.Get()))) return result(77, "system-context-push-failed", hr);
        if (FAILED(hr = thread->SetFocus(document.Get()))) return result(77, "system-document-focus-failed", hr);
        pump(500);
        ComPtr<ITfDocumentMgr> focused;
        if (FAILED(hr = thread->GetFocus(&focused)) || focused.Get() != document.Get()) return result(77, "system-document-lost-focus", hr);
    }
    printf("TYPING_HOST=%s\n", store ? "explicit-ITextStoreACP" : "RichEdit");
    fflush(stdout);
    ComPtr<ITfKeystrokeMgr> keys;
    if (FAILED(hr = thread.As(&keys))) return result(77, "system-keystroke-manager-unavailable", hr);
    ComPtr<ITfTextInputProcessor> manualTip;
    ComPtr<ITfKeyEventSink> manualSink;
    ComPtr<ComponentInputHost> componentHost;
    CLSID foreground{};
    bool automatic = profileActive && GetModuleHandleW(L"FangCunTSF.dll") &&
                     SUCCEEDED(keys->GetForeground(&foreground)) && IsEqualGUID(foreground, CLSID_FangCunTextService);
    if (!automatic) {
        puts("SYSTEM_INPUT_ROUTE=UNVERIFIED reason=no-active-FangCun-keystroke-sink");
        // Construct the registered installed service, using its real client ID in the
        // real TSF thread/context; do not report this as ordinary OS keyboard routing.
        ComPtr<ITfClientId> ids;
        TfClientId tipId = TF_CLIENTID_NULL;
        if (FAILED(hr = thread.As(&ids)) || FAILED(hr = ids->GetClientId(CLSID_FangCunTextService, &tipId))) return result(77, "could-not-obtain-TIP-client-id", hr);
        if (FAILED(hr = CoCreateInstance(CLSID_FangCunTextService, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&manualTip)))) return result(1, "registered-TIP-instantiation-failed", hr);
        if (FAILED(hr = manualTip->Activate(thread.Get(), tipId))) {
            printf("NATIVE_TIP_ACTIVATION=UNVERIFIED hr=0x%08lx\n", static_cast<unsigned long>(hr));
            // The released TIP collapses both registration errors to E_FAIL. Probe the
            // same subscriptions separately on the real manager and undo successful ones.
            ComPtr<ITfSource> source;
            ComPtr<ITfThreadMgrEventSink> events;
            DWORD eventCookie = 0;
            HRESULT eventHr = thread.As(&source);
            if (SUCCEEDED(eventHr)) eventHr = manualTip.As(&events);
            if (SUCCEEDED(eventHr)) eventHr = source->AdviseSink(IID_ITfThreadMgrEventSink, events.Get(), &eventCookie);
            if (SUCCEEDED(eventHr)) source->UnadviseSink(eventCookie);
            HRESULT keyHr = manualTip.As(&manualSink);
            if (SUCCEEDED(keyHr)) keyHr = keys->AdviseKeyEventSink(tipId, manualSink.Get(), TRUE);
            if (SUCCEEDED(keyHr)) keys->UnadviseKeyEventSink(tipId);
            printf("SYSTEM_REGISTRATION thread-events=0x%08lx foreground-key-sink=0x%08lx\n",
                   static_cast<unsigned long>(eventHr), static_cast<unsigned long>(keyHr));
            manualSink.Reset();
            componentHost.Attach(new ComponentInputHost(thread.Get()));
            if (FAILED(hr = manualTip->Activate(componentHost.Get(), tid))) return result(77, "component-host-activation-unavailable", hr);
            manualSink = componentHost->sink();
            if (!manualSink) return result(1, "TIP-did-not-register-component-key-sink");
        } else if (FAILED(hr = manualTip.As(&manualSink))) return result(1, "registered-TIP-key-sink-unavailable", hr);
        manualSink->OnSetFocus(TRUE);
    }
    printf("TYPING_ROUTE=%s\n", componentHost ? "component-host-local-key-sink" : automatic ? "Windows-keystroke-manager" : "registered-COM-TIP-direct-key-sink");
    wchar_t loaded[32768]{};
    HMODULE module = GetModuleHandleW(L"FangCunTSF.dll");
    if (!module || !GetModuleFileNameW(module, loaded, 32768)) return result(77, "installed-TIP-not-loaded-by-system");
    std::error_code ec;
    if (!std::filesystem::equivalent(loaded, std::filesystem::path(argv[1]) / L"FangCunTSF.dll", ec)) return result(1, "system-loaded-a-different-DLL");
    for (char key : std::string("NI")) if (!press(keys.Get(), manualSink.Get(), context.Get(), key)) return result(1, "letter-not-handled-by-active-TIP");
    HWND candidate = nullptr;
    for (int i = 0; i < 40 && !candidate; ++i) { pump(100); candidate = candidateWindow(); }
    if (!candidate) return result(1, "TIP-did-not-display-candidate-window");
    RECT cr{};
    for (int i = 0; i < 80; ++i) {
        pump(100);
        GetClientRect(candidate, &cr);
        if (cr.bottom > 0 && cr.right > 4 * cr.bottom) break;
    }
    pump(300);
    GetClientRect(candidate, &cr);
    std::printf("CANDIDATE_HWND_CLIENT_PX=%ldx%ld\n", cr.right, cr.bottom);
    if (!cr.bottom || cr.right < 2 * cr.bottom) return result(1, "candidate-strip-geometry-not-horizontal");
    std::printf("CANDIDATE_BITMAP=%s\n", captureCandidate(candidate, argv[2]) ? "captured" : "unavailable");
    if (!press(keys.Get(), manualSink.Get(), context.Get(), '1')) return result(1, "number-one-not-handled");
    pump(400);
    const std::wstring text = documentText(edit);
    if (text.empty() || text.find_first_not_of(L"\r\n") == std::wstring::npos || candidateWindow()) return result(1, "candidate-did-not-commit-or-dismiss");
    for (auto c : text) if (c < 0x3400 || c > 0x9FFF) return result(1, "editor-text-not-Chinese");
    std::printf("COMMITTED_CODEPOINT=U+%04x length=%zu\n", unsigned(text[0]), text.size());
    if (store && !store.Get()->compositionEnded()) return result(1, "native-text-store-composition-never-ended");
    if (manualTip) manualTip->Deactivate();
    if (!automatic) {
        puts("TYPING_COMPONENT_RESULT=PASS installed-TIP-candidate-and-Han-commit");
        return result(77, "system-input-route-unverified-component-commit-observed");
    }
    return result(0, store ? "installed-TSF-ITextStoreACP-numbered-candidate-committed" : "installed-TSF-RichEdit-numbered-candidate-committed");
}
