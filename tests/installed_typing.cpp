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

static bool press(ITfKeystrokeMgr* mgr, WPARAM key) {
    BOOL eaten = FALSE;
    const LPARAM flags = 1 | (static_cast<LPARAM>(MapVirtualKeyW(static_cast<UINT>(key), MAPVK_VK_TO_VSC)) << 16);
    if (FAILED(mgr->TestKeyDown(key, flags, &eaten)) || !eaten) return false;
    if (FAILED(mgr->KeyDown(key, flags, &eaten)) || !eaten) return false;
    const LPARAM released = flags | static_cast<LPARAM>(0xC0000000u);
    if (SUCCEEDED(mgr->TestKeyUp(key, released, &eaten)) && eaten) mgr->KeyUp(key, released, &eaten);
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
    if (FAILED(hr)) return result(77, "runner-could-not-activate-Chinese-profile", hr);
    SetFocus(edit); pump(1500);
    TF_INPUTPROCESSORPROFILE active{};
    hr = profiles->GetActiveProfile(GUID_TFCAT_TIP_KEYBOARD, &active);
    if (FAILED(hr) || !IsEqualGUID(active.guidProfile, GUID_FangCunProfile_Flypy)) return result(77, "runner-did-not-activate-requested-profile", hr);
    ComPtr<ITfDocumentMgr> document;
    ComPtr<ITfContext> context;
    if (FAILED(thread->GetFocus(&document)) || !document || FAILED(document->GetTop(&context)) || !context) return result(77, "RichEdit-has-no-TSF-input-context");
    wchar_t loaded[32768]{};
    HMODULE module = GetModuleHandleW(L"FangCunTSF.dll");
    if (!module || !GetModuleFileNameW(module, loaded, 32768)) return result(77, "installed-TIP-not-loaded-by-system");
    std::error_code ec;
    if (!std::filesystem::equivalent(loaded, std::filesystem::path(argv[1]) / L"FangCunTSF.dll", ec)) return result(1, "system-loaded-a-different-DLL");
    ComPtr<ITfKeystrokeMgr> keys;
    if (FAILED(hr = thread.As(&keys))) return result(77, "system-keystroke-manager-unavailable", hr);
    for (char key : std::string("NI")) if (!press(keys.Get(), key)) return result(1, "letter-not-handled-by-active-TIP");
    HWND candidate = nullptr;
    for (int i = 0; i < 40 && !candidate; ++i) { pump(100); candidate = candidateWindow(); }
    if (!candidate) return result(1, "TIP-did-not-display-candidate-window");
    pump(1500); // Let the actual asynchronous dictionary lookup and first paint settle.
    RECT cr{}; GetClientRect(candidate, &cr);
    std::printf("CANDIDATE_HWND_CLIENT_PX=%ldx%ld\n", cr.right, cr.bottom);
    if (!cr.bottom || cr.right < 2 * cr.bottom) return result(1, "candidate-strip-geometry-not-horizontal");
    std::printf("CANDIDATE_BITMAP=%s\n", captureCandidate(candidate, argv[2]) ? "captured" : "unavailable");
    if (!press(keys.Get(), '1')) return result(1, "number-one-not-handled");
    pump(400);
    const std::wstring text = documentText(edit);
    if (text.empty() || text.find_first_not_of(L"\r\n") == std::wstring::npos || candidateWindow()) return result(1, "candidate-did-not-commit-or-dismiss");
    for (auto c : text) if (c < 0x3400 || c > 0x9FFF) return result(1, "editor-text-not-Chinese");
    std::printf("COMMITTED_CODEPOINT=U+%04x length=%zu\n", unsigned(text[0]), text.size());
    return result(0, "installed-TSF-RichEdit-numbered-candidate-committed");
}
