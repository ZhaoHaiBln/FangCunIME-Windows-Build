// Component-level fallback for service sessions with no system foreground key sink.
// The host retains the TIP's callbacks. Document manager, context, text store,
// edit sessions, composition, candidate HWND and dictionary remain the installed
// and Windows implementations; this host does not implement input or editing.
#pragma once
class ComponentInputHost final : public ITfThreadMgr, public ITfSource, public ITfKeystrokeMgr {
    using Sink = Microsoft::WRL::ComPtr<ITfKeyEventSink>;
    LONG refs_ = 1;
    Microsoft::WRL::ComPtr<ITfThreadMgr> thread_;
    Microsoft::WRL::ComPtr<ITfThreadMgrEventSink> events_;
    Sink sink_;
public:
    explicit ComponentInputHost(ITfThreadMgr* thread) : thread_(thread) {}
    ITfKeyEventSink* sink() const { return sink_.Get(); }
    STDMETHODIMP QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (iid == IID_IUnknown || iid == IID_ITfThreadMgr) *out = static_cast<ITfThreadMgr*>(this);
        else if (iid == IID_ITfKeystrokeMgr) *out = static_cast<ITfKeystrokeMgr*>(this);
        else if (iid == IID_ITfSource) *out = static_cast<ITfSource*>(this);
        else return E_NOINTERFACE;
        AddRef(); return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&refs_); }
    STDMETHODIMP_(ULONG) Release() override { ULONG count = InterlockedDecrement(&refs_); if (!count) delete this; return count; }
    STDMETHODIMP Activate(TfClientId* p) override { return thread_->Activate(p); }
    STDMETHODIMP Deactivate() override { return E_NOTIMPL; }
    STDMETHODIMP CreateDocumentMgr(ITfDocumentMgr** p) override { return thread_->CreateDocumentMgr(p); }
    STDMETHODIMP EnumDocumentMgrs(IEnumTfDocumentMgrs** p) override { return thread_->EnumDocumentMgrs(p); }
    STDMETHODIMP GetFocus(ITfDocumentMgr** p) override { return thread_->GetFocus(p); }
    STDMETHODIMP SetFocus(ITfDocumentMgr* p) override { return thread_->SetFocus(p); }
    STDMETHODIMP AssociateFocus(HWND h, ITfDocumentMgr* p, ITfDocumentMgr** old) override { return thread_->AssociateFocus(h,p,old); }
    STDMETHODIMP IsThreadFocus(BOOL* p) override { return thread_->IsThreadFocus(p); }
    STDMETHODIMP GetFunctionProvider(REFCLSID id, ITfFunctionProvider** p) override { return thread_->GetFunctionProvider(id,p); }
    STDMETHODIMP EnumFunctionProviders(IEnumTfFunctionProviders** p) override { return thread_->EnumFunctionProviders(p); }
    STDMETHODIMP GetGlobalCompartment(ITfCompartmentMgr** p) override { return thread_->GetGlobalCompartment(p); }
    STDMETHODIMP AdviseSink(REFIID iid, IUnknown* sink, DWORD* cookie) override {
        if (iid != IID_ITfThreadMgrEventSink || !sink || !cookie || events_) return E_INVALIDARG;
        const HRESULT hr = sink->QueryInterface(IID_PPV_ARGS(&events_));
        if (SUCCEEDED(hr)) *cookie = 1;
        return hr;
    }
    STDMETHODIMP UnadviseSink(DWORD cookie) override {
        if (cookie != 1 || !events_) return E_INVALIDARG;
        events_.Reset(); return S_OK;
    }
    STDMETHODIMP AdviseKeyEventSink(TfClientId, ITfKeyEventSink* sink, BOOL) override {
        if (!sink || sink_) return E_INVALIDARG;
        sink_ = sink; return S_OK;
    }
    STDMETHODIMP UnadviseKeyEventSink(TfClientId) override { sink_.Reset(); return S_OK; }
    // There is no system foreground keyboard in this fallback.
    STDMETHODIMP GetForeground(CLSID*) override { return E_NOTIMPL; }
    STDMETHODIMP TestKeyDown(WPARAM, LPARAM, BOOL*) override { return E_NOTIMPL; }
    STDMETHODIMP TestKeyUp(WPARAM, LPARAM, BOOL*) override { return E_NOTIMPL; }
    STDMETHODIMP KeyDown(WPARAM, LPARAM, BOOL*) override { return E_NOTIMPL; }
    STDMETHODIMP KeyUp(WPARAM, LPARAM, BOOL*) override { return E_NOTIMPL; }
    STDMETHODIMP GetPreservedKey(ITfContext*, const TF_PRESERVEDKEY*, GUID*) override { return E_NOTIMPL; }
    STDMETHODIMP IsPreservedKey(REFGUID, const TF_PRESERVEDKEY*, BOOL*) override { return E_NOTIMPL; }
    STDMETHODIMP PreserveKey(TfClientId, REFGUID, const TF_PRESERVEDKEY*, const WCHAR*, ULONG) override { return E_NOTIMPL; }
    STDMETHODIMP UnpreserveKey(REFGUID, const TF_PRESERVEDKEY*) override { return E_NOTIMPL; }
    STDMETHODIMP SetPreservedKeyDescription(REFGUID, const WCHAR*, ULONG) override { return E_NOTIMPL; }
    STDMETHODIMP GetPreservedKeyDescription(REFGUID, BSTR*) override { return E_NOTIMPL; }
    STDMETHODIMP SimulatePreservedKey(ITfContext*, REFGUID, BOOL*) override { return E_NOTIMPL; }
};
