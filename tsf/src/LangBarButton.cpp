#include "LangBarButton.hpp"
#include "DllMain.hpp"
#include "Guid.hpp"
#include "ResourceIds.h"

#include <ctffunc.h>
#include <ocidl.h>
#include <oleauto.h>
#include <olectl.h>
#include <strsafe.h>

#include <array>
#include <cwchar>
#include <utility>

namespace fangcun::tsf {

namespace {

using Action = LangBarButton::Action;

struct MenuItem {
    Action action;
    const wchar_t* label;
    bool active = false;
    bool available = true;
};

std::array<MenuItem, 8> menuItems(bool english, InputScheme scheme, bool punctuation, bool companionAvailable) {
    return {{
        {Action::Chinese, L"中文", !english},
        {Action::English, L"英文", english},
        {Action::Flypy, L"小鹤双拼", scheme == InputScheme::Flypy},
        {Action::Pinyin, L"全拼", scheme == InputScheme::Pinyin},
        {Action::NineKey, L"九宫格", scheme == InputScheme::NineKey},
        {Action::Punctuation, L"中文标点", punctuation},
        {Action::Clipboard, L"剪贴板", false, companionAvailable},
        {Action::Settings, L"打开设置", false, companionAvailable},
    }};
}

HRESULT copyText(BSTR* result, const wchar_t* value) {
    if (!result) return E_INVALIDARG;
    *result = SysAllocString(value);
    return *result ? S_OK : E_OUTOFMEMORY;
}

} // namespace

LangBarButton::LangBarButton(std::function<void(Action)> invoke)
    : invoke_(std::move(invoke)) {
    DllAddRef();
}

LangBarButton::~LangBarButton() {
    if (sink_) sink_->Release();
    DllRelease();
}

void LangBarButton::disconnect() {
    invoke_ = {};
}

void LangBarButton::sync(bool english, InputScheme scheme, bool chinesePunctuation, bool taskbarDark, bool companionAvailable) {
    const bool modeChanged = english_ != english || taskbarDark_ != taskbarDark;
    english_ = english;
    scheme_ = scheme;
    chinesePunctuation_ = chinesePunctuation;
    taskbarDark_ = taskbarDark;
    companionAvailable_ = companionAvailable;
    if (modeChanged) notify(TF_LBI_ICON | TF_LBI_TEXT | TF_LBI_TOOLTIP);
}

void LangBarButton::notify(DWORD flags) {
    if (!sink_) return;
    auto* listener = sink_;
    listener->AddRef();
    listener->OnUpdate(flags);
    listener->Release();
}

STDMETHODIMP LangBarButton::QueryInterface(REFIID iid, void** object) {
    if (!object) return E_POINTER;
    *object = nullptr;
    if (IsEqualIID(iid, IID_IUnknown) || IsEqualIID(iid, __uuidof(ITfLangBarItem)) ||
        IsEqualIID(iid, __uuidof(ITfLangBarItemButton))) {
        *object = static_cast<ITfLangBarItemButton*>(this);
    } else if (IsEqualIID(iid, __uuidof(ITfSource))) {
        *object = static_cast<ITfSource*>(this);
    } else {
        return E_NOINTERFACE;
    }
    AddRef();
    return S_OK;
}

STDMETHODIMP_(ULONG) LangBarButton::AddRef() { return ++references_; }

STDMETHODIMP_(ULONG) LangBarButton::Release() {
    const auto references = --references_;
    if (references == 0) delete this;
    return references;
}

STDMETHODIMP LangBarButton::GetInfo(TF_LANGBARITEMINFO* info) {
    if (!info) return E_POINTER;
    *info = {};
    info->clsidService = CLSID_FangCunTextService;
    info->guidItem = GUID_LBI_INPUTMODE;
    info->dwStyle = TF_LBI_STYLE_BTN_BUTTON | TF_LBI_STYLE_SHOWNINTRAY;
    return StringCchCopyW(info->szDescription, _countof(info->szDescription), L"方寸输入模式");
}

STDMETHODIMP LangBarButton::GetStatus(DWORD* status) {
    if (!status) return E_POINTER;
    *status = status_;
    return S_OK;
}

STDMETHODIMP LangBarButton::Show(BOOL show) {
    const DWORD next = show ? 0 : TF_LBI_STATUS_HIDDEN;
    if (next != status_) {
        status_ = next;
        notify(TF_LBI_STATUS);
    }
    return S_OK;
}

const wchar_t* LangBarButton::modeText() const { return english_ ? L"A" : L"中"; }

STDMETHODIMP LangBarButton::GetTooltipString(BSTR* tooltip) {
    return copyText(tooltip, english_ ? L"方寸 · 英文" : L"方寸 · 中文");
}

STDMETHODIMP LangBarButton::OnClick(TfLBIClick click, POINT position, const RECT*) {
    if (click == TF_LBI_CLK_LEFT) return OnMenuSelect(static_cast<UINT>(Action::ToggleLanguage));
    if (click != TF_LBI_CLK_RIGHT) return S_OK;

    auto owner = GetForegroundWindow();
    if (!owner) return S_OK;
    const auto menu = CreatePopupMenu();
    if (!menu) return E_FAIL;
    for (const auto& item : menuItems(english_, scheme_, chinesePunctuation_, companionAvailable_)) {
        if (!item.available) continue;
        AppendMenuW(menu, MF_STRING | (item.active ? MF_CHECKED : MF_UNCHECKED),
            static_cast<UINT_PTR>(item.action), item.label);
    }
    const auto command = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
        position.x, position.y, owner, nullptr);
    DestroyMenu(menu);
    return command ? OnMenuSelect(static_cast<UINT>(command)) : S_OK;
}

STDMETHODIMP LangBarButton::InitMenu(ITfMenu* menu) {
    if (!menu) return E_POINTER;
    for (const auto& item : menuItems(english_, scheme_, chinesePunctuation_, companionAvailable_)) {
        if (!item.available) continue;
        const HRESULT hr = menu->AddMenuItem(static_cast<UINT>(item.action),
            item.active ? TF_LBMENUF_CHECKED : 0, nullptr, nullptr, item.label,
            static_cast<ULONG>(std::wcslen(item.label)), nullptr);
        if (FAILED(hr)) return hr;
    }
    return S_OK;
}

STDMETHODIMP LangBarButton::OnMenuSelect(UINT command) {
    if (command < static_cast<UINT>(Action::ToggleLanguage) || command > static_cast<UINT>(Action::Settings)) {
        return E_INVALIDARG;
    }
    auto callback = invoke_;
    if (callback) callback(static_cast<Action>(command));
    return S_OK;
}

STDMETHODIMP LangBarButton::GetIcon(HICON* icon) {
    if (!icon) return E_POINTER;
    const int resource = !english_ ? IDI_CHINESE : taskbarDark_ ? IDI_ENGLISH_DARK : IDI_ENGLISH_LIGHT;
    *icon = static_cast<HICON>(LoadImageW(g_hInstance, MAKEINTRESOURCEW(resource), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
    return *icon ? S_OK : E_FAIL;
}

STDMETHODIMP LangBarButton::GetText(BSTR* text) { return copyText(text, modeText()); }

STDMETHODIMP LangBarButton::AdviseSink(REFIID iid, IUnknown* unknown, DWORD* cookie) {
    if (!unknown || !cookie) return E_INVALIDARG;
    *cookie = TF_INVALID_COOKIE;
    if (!IsEqualIID(iid, __uuidof(ITfLangBarItemSink))) return CONNECT_E_CANNOTCONNECT;
    if (sink_) return CONNECT_E_ADVISELIMIT;
    const auto hr = unknown->QueryInterface(iid, reinterpret_cast<void**>(&sink_));
    if (FAILED(hr)) return CONNECT_E_CANNOTCONNECT;
    sinkCookie_ = nextCookie_++;
    *cookie = sinkCookie_;
    return S_OK;
}

STDMETHODIMP LangBarButton::UnadviseSink(DWORD cookie) {
    if (!sink_ || cookie != sinkCookie_) return CONNECT_E_NOCONNECTION;
    auto* previous = std::exchange(sink_, nullptr);
    previous->Release();
    return S_OK;
}

} // namespace fangcun::tsf
