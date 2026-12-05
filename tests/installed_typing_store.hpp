#pragma once
#include <textstor.h>
#include <algorithm>
#include <string>
#include <wrl/client.h>

// A minimal editable Windows TSF host for CI desktops where RichEdit never
// creates its own document manager. Text arrives exclusively via TSF edits.
class TestTextStore final : public ITextStoreACP, public ITfContextOwnerCompositionSink {
public:
    explicit TestTextStore(HWND view) : view_(view) {}
    bool compositionEnded() const { return ended_; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (iid == IID_IUnknown || iid == IID_ITextStoreACP) *out = static_cast<ITextStoreACP*>(this);
        else if (iid == IID_ITfContextOwnerCompositionSink) *out = static_cast<ITfContextOwnerCompositionSink*>(this);
        else return E_NOINTERFACE;
        AddRef(); return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override { ULONG n = --refs_; if (!n) delete this; return n; }
    HRESULT STDMETHODCALLTYPE AdviseSink(REFIID iid, IUnknown* sink, DWORD) override {
        if (iid != IID_ITextStoreACPSink || !sink) return E_INVALIDARG;
        return sink->QueryInterface(IID_PPV_ARGS(sink_.ReleaseAndGetAddressOf()));
    }
    HRESULT STDMETHODCALLTYPE UnadviseSink(IUnknown*) override { sink_.Reset(); return S_OK; }
    HRESULT STDMETHODCALLTYPE RequestLock(DWORD flags, HRESULT* result) override {
        if (!result || !sink_) return E_UNEXPECTED;
        if (locked_) {
            if (flags & TS_LF_SYNC) *result = TS_E_SYNCHRONOUS;
            else { pending_ |= flags; *result = TS_S_ASYNC; }
            return S_OK;
        }
        locked_ = true;
        *result = sink_->OnLockGranted(flags);
        while (pending_) { DWORD next = pending_; pending_ = 0; sink_->OnLockGranted(next); }
        locked_ = false;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetStatus(TS_STATUS* status) override {
        if (!status) return E_POINTER;
        status->dwDynamicFlags = 0; status->dwStaticFlags = TS_SS_NOHIDDENTEXT; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE QueryInsert(LONG start, LONG end, ULONG, LONG* a, LONG* b) override {
        if (!range(start, end) || !a || !b) return E_INVALIDARG;
        *a = start; *b = end; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetSelection(ULONG index, ULONG count, TS_SELECTION_ACP* out, ULONG* fetched) override {
        if (!fetched || !out || !count || (index != 0 && index != TS_DEFAULT_SELECTION)) return E_INVALIDARG;
        *out = selection_; *fetched = 1; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetSelection(ULONG count, const TS_SELECTION_ACP* in) override {
        if (count != 1 || !in || !range(in->acpStart, in->acpEnd)) return E_INVALIDARG;
        selection_ = *in; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetText(LONG start, LONG end, WCHAR* plain, ULONG capacity, ULONG* returned,
                                      TS_RUNINFO* runs, ULONG runCapacity, ULONG* runCount, LONG* next) override {
        if (end == -1) end = static_cast<LONG>(text_.size());
        if (!range(start, end) || (capacity && (!plain || !returned)) || (runCapacity && (!runs || !runCount))) return E_INVALIDARG;
        ULONG size = static_cast<ULONG>(end - start);
        if (capacity) size = std::min(size, capacity);
        if (!capacity && !runCapacity) size = 0;
        if (returned) *returned = 0;
        if (runCount) *runCount = 0;
        if (size && plain && capacity) { std::copy_n(text_.data() + start, size, plain); *returned = size; }
        if (size && runs && runCapacity) { runs[0] = {size, TS_RT_PLAIN}; *runCount = 1; }
        if (next) *next = start + static_cast<LONG>(size);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetText(DWORD, LONG start, LONG end, const WCHAR* chars, ULONG n, TS_TEXTCHANGE* change) override {
        if (!range(start, end) || (!chars && n) || !change) return E_INVALIDARG;
        text_.replace(start, end - start, chars ? chars : L"", n);
        selection_.acpStart = selection_.acpEnd = start + static_cast<LONG>(n);
        *change = {start, end, selection_.acpEnd};
        SetWindowTextW(view_, text_.c_str());
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetFormattedText(LONG, LONG, IDataObject**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetEmbedded(LONG, REFGUID, REFIID, IUnknown**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE QueryInsertEmbedded(const GUID*, const FORMATETC*, BOOL* canInsert) override {
        if (!canInsert) return E_POINTER; *canInsert = FALSE; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE InsertEmbedded(DWORD,LONG,LONG,IDataObject*,TS_TEXTCHANGE*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE InsertTextAtSelection(DWORD flags, const WCHAR* chars, ULONG n, LONG* a, LONG* b, TS_TEXTCHANGE* change) override {
        const LONG start = selection_.acpStart, end = selection_.acpEnd;
        if (flags & TS_IAS_QUERYONLY) { if (a) *a = start; if (b) *b = end; return S_OK; }
        TS_TEXTCHANGE inserted{};
        HRESULT hr = SetText(0, start, end, chars, n, &inserted);
        if (FAILED(hr)) return hr;
        if (a) *a = start;
        if (b) *b = inserted.acpNewEnd;
        if (change) *change = inserted;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE InsertEmbeddedAtSelection(DWORD,IDataObject*,LONG*,LONG*,TS_TEXTCHANGE*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE RequestSupportedAttrs(DWORD, ULONG, const TS_ATTRID*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE RequestAttrsAtPosition(LONG, ULONG, const TS_ATTRID*, DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE RequestAttrsTransitioningAtPosition(LONG,ULONG,const TS_ATTRID*,DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE FindNextAttrTransition(LONG,LONG halt,ULONG,const TS_ATTRID*,DWORD,LONG* next,BOOL* found,LONG* offset) override {
        if (!next || !found || !offset) return E_INVALIDARG;
        *next = halt; *found = FALSE; *offset = 0; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE RetrieveRequestedAttrs(ULONG, TS_ATTRVAL*, ULONG* fetched) override {
        if (!fetched) return E_POINTER; *fetched = 0; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetEndACP(LONG* end) override { if (!end) return E_POINTER; *end = static_cast<LONG>(text_.size()); return S_OK; }
    HRESULT STDMETHODCALLTYPE GetActiveView(TsViewCookie* view) override { if (!view) return E_POINTER; *view = 1; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetACPFromPoint(TsViewCookie, const POINT*, DWORD, LONG* position) override {
        if (!position) return E_POINTER; *position = selection_.acpEnd; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetTextExt(TsViewCookie, LONG start, LONG end, RECT* rect, BOOL* clipped) override {
        if (!rect || !clipped || !range(start, end)) return E_INVALIDARG;
        POINT point{8 + 12 * start, 8}; ClientToScreen(view_, &point);
        *rect = {point.x, point.y, point.x + 1 + 12 * (end - start), point.y + 20}; *clipped = FALSE; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetScreenExt(TsViewCookie, RECT* rect) override { return rect && GetWindowRect(view_, rect) ? S_OK : E_INVALIDARG; }
    HRESULT STDMETHODCALLTYPE GetWnd(TsViewCookie, HWND* window) override { if (!window) return E_POINTER; *window = view_; return S_OK; }
    HRESULT STDMETHODCALLTYPE OnStartComposition(ITfCompositionView*, BOOL* accept) override {
        if (!accept) return E_POINTER; *accept = TRUE; started_ = true; ended_ = false; return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnUpdateComposition(ITfCompositionView*, ITfRange*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnEndComposition(ITfCompositionView*) override { ended_ = started_; return S_OK; }
private:
    bool range(LONG start, LONG end) const { return start >= 0 && start <= end && static_cast<size_t>(end) <= text_.size(); }
    ULONG refs_ = 1;
    HWND view_;
    std::wstring text_;
    TS_SELECTION_ACP selection_{0, 0, {TS_AE_END, FALSE}};
    Microsoft::WRL::ComPtr<ITextStoreACPSink> sink_;
    bool locked_ = false, started_ = false, ended_ = false;
    DWORD pending_ = 0;
};
