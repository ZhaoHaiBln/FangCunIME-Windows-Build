#pragma once

#include "fangcun/InputScheme.hpp"

#include <msctf.h>
#include <windows.h>

#include <functional>

namespace fangcun::tsf {

class LangBarButton final : public ITfLangBarItemButton, public ITfSource {
public:
    enum class Action : UINT {
        ToggleLanguage = 1,
        Chinese,
        English,
        Flypy,
        Pinyin,
        NineKey,
        Punctuation,
        Clipboard,
        Settings,
    };

    explicit LangBarButton(std::function<void(Action)> invoke);

    void sync(bool english, InputScheme scheme, bool chinesePunctuation, bool taskbarDark, bool companionAvailable);
    void disconnect();

    STDMETHODIMP QueryInterface(REFIID iid, void** object) override;
    STDMETHODIMP_(ULONG) AddRef() override;
    STDMETHODIMP_(ULONG) Release() override;
    STDMETHODIMP GetInfo(TF_LANGBARITEMINFO* info) override;
    STDMETHODIMP GetStatus(DWORD* status) override;
    STDMETHODIMP Show(BOOL show) override;
    STDMETHODIMP GetTooltipString(BSTR* tooltip) override;
    STDMETHODIMP OnClick(TfLBIClick click, POINT position, const RECT* area) override;
    STDMETHODIMP InitMenu(ITfMenu* menu) override;
    STDMETHODIMP OnMenuSelect(UINT command) override;
    STDMETHODIMP GetIcon(HICON* icon) override;
    STDMETHODIMP GetText(BSTR* text) override;
    STDMETHODIMP AdviseSink(REFIID iid, IUnknown* unknown, DWORD* cookie) override;
    STDMETHODIMP UnadviseSink(DWORD cookie) override;

private:
    ~LangBarButton();
    void notify(DWORD flags);
    const wchar_t* modeText() const;

    ULONG references_ = 1;
    DWORD status_ = 0;
    DWORD sinkCookie_ = 0;
    DWORD nextCookie_ = 1;
    ITfLangBarItemSink* sink_ = nullptr;
    std::function<void(Action)> invoke_;
    bool english_ = false;
    InputScheme scheme_ = InputScheme::Flypy;
    bool chinesePunctuation_ = true;
    bool taskbarDark_ = false;
    bool companionAvailable_ = true;
};

} // namespace fangcun::tsf
