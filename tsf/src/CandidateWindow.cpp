#include "CandidateWindow.hpp"
#include "DllMain.hpp"
#include "fangcun/CandidateCellLayout.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace fangcun::tsf {

namespace {

constexpr wchar_t kCandidateWndClass[] = L"FangCunCandidateWindowClass";
constexpr wchar_t kUiFontFamily[] = L"Microsoft YaHei UI";
constexpr float kCandidateTrailingPadding = 12.0f;
constexpr float kStripPadding = 6.0f;
constexpr float kStripBorder = 1.0f;

constexpr float kStockWindowRadiusDp = 16.0f;
constexpr float kStockCandidateRadiusDp = 11.0f;

// Runtime lookup keeps Windows 10 support and adds no new DLL dependency.
// Windows 11 rounds the frame itself (8px, antialiased, with shadow). When it
// accepts, the window drops its own GDI region and draws at the same radius with
// the system border hidden, so only one outline is visible.
constexpr float kSystemWindowRadiusDp = 8.0f;
bool preferRoundedCandidateWindow(HWND window) {
    using SetAttribute = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
    static const auto setAttribute = []() -> SetAttribute {
        const auto module = LoadLibraryExW(L"dwmapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        return module ? reinterpret_cast<SetAttribute>(GetProcAddress(module, "DwmSetWindowAttribute")) : nullptr;
    }();
    if (!window || !setAttribute) return false;
    constexpr DWORD cornerPreference = 33, borderColor = 34;
    constexpr DWORD rounded = 2, noBorder = 0xFFFFFFFE;
    if (FAILED(setAttribute(window, cornerPreference, &rounded, sizeof(rounded)))) return false;
    return SUCCEEDED(setAttribute(window, borderColor, &noBorder, sizeof(noBorder)));
}

template <typename T>
void safeRelease(T*& ptr) {
    if (ptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

std::wstring utf8ToWide(std::string_view utf8) {
    if (utf8.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), len);
    return out;
}

D2D1_COLOR_F toD2DColor(ColorArgb c) {
    return D2D1::ColorF(
        static_cast<FLOAT>(c.r) / 255.0f,
        static_cast<FLOAT>(c.g) / 255.0f,
        static_cast<FLOAT>(c.b) / 255.0f,
        static_cast<FLOAT>(c.a) / 255.0f);
}

UINT queryDpiForWindow(HWND hwnd) {
    using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
    static auto fn = reinterpret_cast<GetDpiForWindowFn>(
        GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
    if (fn && hwnd) {
        UINT d = fn(hwnd);
        if (d > 0) return d;
    }
    HDC hdc = GetDC(hwnd);
    UINT d = hdc ? static_cast<UINT>(GetDeviceCaps(hdc, LOGPIXELSX)) : 96;
    if (hdc) ReleaseDC(hwnd, hdc);
    return d > 0 ? d : 96;
}

bool isClientAreaAnimationEnabled() {
    HIGHCONTRASTW contrast{sizeof(HIGHCONTRASTW)};
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
        (contrast.dwFlags & HCF_HIGHCONTRASTON)) return false;
    BOOL enabled = TRUE;
    if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0)) {
        return enabled != FALSE;
    }
    return true;
}

int64_t monotonicNowNanos() {
    auto now = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();
}

float measureTextWidthDip(IDWriteFactory* factory, IDWriteTextFormat* format, const std::wstring& text) {
    if (!factory || !format || text.empty()) return 0.0f;
    IDWriteTextLayout* layout = nullptr;
    if (FAILED(factory->CreateTextLayout(
            text.c_str(),
            static_cast<UINT32>(text.size()),
            format,
            4096.0f,
            512.0f,
            &layout)) || !layout) {
        return 0.0f;
    }
    DWRITE_TEXT_METRICS metrics = {};
    float w = 0.0f;
    if (SUCCEEDED(layout->GetMetrics(&metrics))) {
        w = metrics.widthIncludingTrailingWhitespace;
    }
    layout->Release();
    return w;
}

float measureTextHeightDip(IDWriteFactory* factory, IDWriteTextFormat* format, const std::wstring& text) {
    if (!factory || !format || text.empty()) return 0.0f;
    IDWriteTextLayout* layout = nullptr;
    if (FAILED(factory->CreateTextLayout(
            text.c_str(),
            static_cast<UINT32>(text.size()),
            format,
            4096.0f,
            512.0f,
            &layout)) || !layout) {
        return 0.0f;
    }
    DWRITE_TEXT_METRICS metrics = {};
    float h = 0.0f;
    if (SUCCEEDED(layout->GetMetrics(&metrics))) {
        h = metrics.height;
    }
    layout->Release();
    return h;
}

} // namespace

CandidateWindow::CandidateWindow(
    SelectCallback onSelect,
    SettingsCallback onOpenSettings,
    PageCallback onPageChange,
    PageSizeCallback onPageSize)
    : onSelect_(std::move(onSelect)),
      onOpenSettings_(std::move(onOpenSettings)),
      onPageChange_(std::move(onPageChange)),
      onPageSize_(std::move(onPageSize)) {}

CandidateWindow::~CandidateWindow() {
    destroy();
}

bool CandidateWindow::ensureFactories() {
    if (!d2dFactory_) {
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &d2dFactory_))) {
            return false;
        }
    }
    if (!dwriteFactory_) {
        if (FAILED(DWriteCreateFactory(
                DWRITE_FACTORY_TYPE_SHARED,
                __uuidof(IDWriteFactory),
                reinterpret_cast<IUnknown**>(&dwriteFactory_)))) {
            return false;
        }
    }
    return true;
}

void CandidateWindow::releaseFactories() {
    safeRelease(codeFormat_);
    safeRelease(primaryFormat_);
    safeRelease(secondaryFormat_);
    safeRelease(indexFormat_);
    releaseDeviceResources();
    safeRelease(dwriteFactory_);
    safeRelease(d2dFactory_);
}

bool CandidateWindow::ensureDeviceResources() {
    if (!hwnd_ || !ensureFactories()) return false;
    if (renderTarget_) return true;

    D2D1_SIZE_U size = D2D1::SizeU(
        static_cast<UINT32>(std::max(1, width_)),
        static_cast<UINT32>(std::max(1, height_)));

    D2D1_RENDER_TARGET_PROPERTIES rtProps = D2D1::RenderTargetProperties();
    rtProps.dpiX = static_cast<FLOAT>(dpi_);
    rtProps.dpiY = static_cast<FLOAT>(dpi_);

    HRESULT hr = d2dFactory_->CreateHwndRenderTarget(
        rtProps,
        D2D1::HwndRenderTargetProperties(hwnd_, size),
        &renderTarget_);
    if (SUCCEEDED(hr) && renderTarget_) {
        renderTarget_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
        rebuildCustomBitmaps();
        return true;
    }
    return false;
}

void CandidateWindow::releaseDeviceResources() {
    releaseCustomBitmaps();
    safeRelease(edgeMask_);
    for (auto& brush : stripBrushes_) safeRelease(brush);
    safeRelease(renderTarget_);
}

bool CandidateWindow::create(HWND parentOwner) {
    if (hwnd_) return true;
    ensureFactories();

    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &CandidateWindow::wndProc;
    wc.hInstance = g_hInstance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kCandidateWndClass;
    RegisterClassExW(&wc);

    hwnd_ = CreateWindowExW(
        WS_EX_NOACTIVATE | WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        kCandidateWndClass,
        L"",
        WS_POPUP,
        0, 0, width_, height_,
        parentOwner,
        nullptr,
        g_hInstance,
        this);

    if (!hwnd_) return false;
    systemRounded_ = preferRoundedCandidateWindow(hwnd_);
    dpi_ = queryDpiForWindow(hwnd_);
    recomputeHeaderBudget();
    recalculateSize();
    return true;
}

void CandidateWindow::destroy() {
    customCache_.reset(); customSkin_.reset(); builtinSkin_.reset(); customId_.clear(); customHash_.clear(); builtinId_.clear(); builtinHash_.clear(); releaseCustomBitmaps();
    if (hwnd_) {
        if (glowTimerActive_) {
            KillTimer(hwnd_, kGlowTimerId);
            glowTimerActive_ = false;
        }
        glowEngine_.clear();
        releaseFactories();
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    } else {
        releaseFactories();
    }
    visibleCode_.clear();
    visibleCodeWidthDp_ = 0.0f;
}

int CandidateWindow::scaleForDpi(int px) const {
    return MulDiv(px, static_cast<int>(dpi_), 96);
}

float CandidateWindow::dpToPx(float dp) const {
    return dp * static_cast<float>(dpi_) / 96.0f;
}

void CandidateWindow::setCustomSkin(const std::filesystem::path& root, const std::string& id, const std::string& hash, bool dark) {
    if (customDataRoot_ == root && customId_ == id && customHash_ == hash && customDark_ == dark) return;
    customDataRoot_ = root; customId_ = id; customHash_ = hash; customDark_ = dark;
    skin_ = SkinPreset::SystemDefault;
    customSkin_.reset(); builtinSkin_.reset(); builtinId_.clear(); builtinHash_.clear(); releaseCustomBitmaps();
    if (!id.empty() && !customCache_) customCache_ = std::make_unique<CustomSkinCache>();
    const bool decodeArtwork = !id.empty() && !usesDesktopCandidateStyle(id);
    if (customCache_) customCache_->request(hwnd_, root, id, hash, dark, decodeArtwork);
    if (hwnd_) {
        if (id.empty()) {
            recomputeHeaderBudget(); recalculateSize();
            if (hasCaretRect_) moveNearCaret(lastCaretRect_);
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

const LoadedBuiltinStyle* CandidateWindow::activeBuiltinStyle() const {
    return nullptr; // Retired builtin references never affect the file-only renderer.
}

void CandidateWindow::setBuiltinStyle(const std::filesystem::path&, const std::string&, const std::string&, bool) {
    builtinSkin_.reset(); builtinId_.clear(); builtinHash_.clear();
}

void CandidateWindow::consumeCustomSkin() {
    if (!customCache_) return;
    if (customId_.empty()) {
        builtinSkin_.reset();
        recomputeHeaderBudget(); recalculateSize();
        if (hasCaretRect_) moveNearCaret(lastCaretRect_);
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    builtinSkin_.reset();
    auto ready = customCache_->takeReady();
    if (ready && ready == customSkin_ && renderTarget_) {
        bool uploaded = true;
        for (size_t i = 0; i < customBitmaps_.size(); ++i) {
            if (ready->pixels[i] && !customBitmaps_[i]) { uploaded = false; break; }
        }
        // Multiple pointer-free notifications can refer to the same latest
        // snapshot. Keep its GPU textures unless device loss left them absent.
        if (uploaded) return;
    }
    customSkin_ = std::move(ready);
    releaseCustomBitmaps();
    if (customSkin_ && (customSkin_->spec.id != customId_ || customSkin_->spec.hash != customHash_ || customSkin_->dark != customDark_)) customSkin_.reset();
    skin_ = customSkin_ ? customSkin_->spec.baseSkin : SkinPreset::SystemDefault;
    rebuildCustomBitmaps();
    recomputeHeaderBudget(); recalculateSize();
    if (hasCaretRect_) moveNearCaret(lastCaretRect_);
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void CandidateWindow::releaseCustomBitmaps() {
    for (auto*& image : customBitmaps_) safeRelease(image);
}
void CandidateWindow::rebuildCustomBitmaps() {
    if (!renderTarget_ || !customSkin_) return;
    for (size_t i = 0; i < customBitmaps_.size(); ++i) {
        const auto& image = customSkin_->pixels[i]; if (!image || customBitmaps_[i]) continue;
        for (size_t j = 0; j < i; ++j) if (customSkin_->pixels[j] == image && customBitmaps_[j]) {
            customBitmaps_[i] = customBitmaps_[j]; customBitmaps_[i]->AddRef(); break;
        }
        if (customBitmaps_[i]) continue;
        const auto properties = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
        renderTarget_->CreateBitmap(D2D1::SizeU(image->width, image->height), image->bgra.data(), image->width * 4, &properties, &customBitmaps_[i]);
    }
}
void CandidateWindow::drawCustomImage(skin::ImageRole role, D2D1_RECT_F bounds) {
    if (!customSkin_ || !renderTarget_) return;
    const auto index = static_cast<size_t>(role); auto* bitmap = customBitmaps_[index];
    const auto& spec = customSkin_->theme().images[index]; const auto& image = customSkin_->pixels[index];
    if (!bitmap || !spec || !image || bounds.right <= bounds.left || bounds.bottom <= bounds.top) return;
    if (spec->scale == skin::ImageScale::Tile) {
        ID2D1BitmapBrush* tiled = nullptr;
        const auto properties = D2D1::BitmapBrushProperties(D2D1_EXTEND_MODE_WRAP, D2D1_EXTEND_MODE_WRAP, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        const float scale = 1.0f / customSkin_->spec.assetScale;
        const auto brushProperties = D2D1::BrushProperties(1.0f, D2D1::Matrix3x2F::Scale(scale, scale) * D2D1::Matrix3x2F::Translation(bounds.left, bounds.top));
        if (SUCCEEDED(renderTarget_->CreateBitmapBrush(bitmap, &properties, &brushProperties, &tiled)) && tiled) {
            renderTarget_->PushAxisAlignedClip(bounds, D2D1_ANTIALIAS_MODE_ALIASED);
            renderTarget_->FillRectangle(bounds, tiled);
            renderTarget_->PopAxisAlignedClip(); tiled->Release();
        }
        return;
    }
    const auto slices = skin::imageSlices(*spec, image->width, image->height, customSkin_->spec.assetScale, bounds.right - bounds.left, bounds.bottom - bounds.top);
    // Nine-slice pieces must share whole device-pixel edges. Fractional edges get
    // antialiased coverage on both neighbours and show up as light seam lines.
    const float scale = dpi_ / 96.0f;
    const auto snap = [scale](float dip) { return std::round(dip * scale) / scale; };
    const auto previousMode = renderTarget_->GetAntialiasMode();
    renderTarget_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
    renderTarget_->PushAxisAlignedClip(bounds, D2D1_ANTIALIAS_MODE_ALIASED);
    for (const auto& slice : slices) {
        const auto source = D2D1::RectF(slice.sl, slice.st, slice.sr, slice.sb);
        const auto destination = D2D1::RectF(snap(bounds.left + slice.dl), snap(bounds.top + slice.dt),
                                             snap(bounds.left + slice.dr), snap(bounds.top + slice.db));
        if (destination.right <= destination.left || destination.bottom <= destination.top) continue;
        renderTarget_->DrawBitmap(bitmap, &destination, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, &source);
    }
    renderTarget_->PopAxisAlignedClip();
    renderTarget_->SetAntialiasMode(previousMode);
}
bool CandidateWindow::customImageEdgeColors(skin::ImageRole role, ColorArgb& top, ColorArgb& bottom) const {
    if (!customSkin_) return false;
    const auto index = static_cast<size_t>(role);
    const auto& spec = customSkin_->theme().images[index]; const auto& image = customSkin_->pixels[index];
    if (!spec || !image || image->width < 4 || image->height < 4) return false;
    // Sample the opaque body just inside the left corner column, near the top and bottom.
    const uint32_t x = std::min(image->width - 1, std::max<uint32_t>(spec->insets[0], 1));
    const auto read = [&](uint32_t y, ColorArgb& out) {
        const uint8_t* p = image->bgra.data() + (static_cast<size_t>(y) * image->width + x) * 4;
        if (p[3] < 250) return false;
        out = ColorArgb{0xFF, p[2], p[1], p[0]};
        return true;
    };
    return read(image->height / 8, top) && read(image->height - 1 - image->height / 8, bottom);
}

void CandidateWindow::update(
    const std::string& composing,
    const std::vector<std::string>& candidates,
    int selectedIndex,
    bool pending,
    InputScheme scheme,
    SkinPreset skin,
    bool darkMode,
    int firstCandidateSize,
    bool typingGlow) {
    if (toastActive_) {
        toastActive_ = false;
        if (hwnd_) KillTimer(hwnd_, kToastTimerId);
    }
    bool composingChanged = (composing != lastGlowComposing_);
    lastGlowComposing_ = composing;

    composing_ = composing;
    candidates_ = candidates;
    selectedIndex_ = selectedIndex;
    hoveredCandidate_ = -1;
    pending_ = pending;
    scheme_ = scheme;
    skin_ = customSkin_ ? customSkin_->spec.baseSkin : SkinPreset::SystemDefault;
    darkMode_ = darkMode;
    if (!customId_.empty() && customDark_ != darkMode) setCustomSkin(customDataRoot_, customId_, customHash_, darkMode);
    firstCandidateSize_ = std::clamp(firstCandidateSize, HeaderMetricsSpec::kFirstCandidateMinSp, HeaderMetricsSpec::kFirstCandidateMaxSp);
    typingGlow_ = typingGlow;

    glowEngine_.setEnabled(typingGlow_);
    glowEngine_.setMotionAllowed(isClientAreaAnimationEnabled());

    if (!hwnd_) return;
    dpi_ = queryDpiForWindow(hwnd_);
    recomputeHeaderBudget();
    recalculateSize();

    if (composingChanged && !composing_.empty()) {
        glowEngine_.trigger(false, 0.0f, 0.0f);
        glowEngine_.advanceFrame(monotonicNowNanos());
    } else if (composing_.empty()) {
        glowEngine_.clear();
    }
    syncGlowTimer();

    if (hasCaretRect_) {
        moveNearCaret(lastCaretRect_);
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void CandidateWindow::showModeToast(bool englishMode, SkinPreset skin, bool darkMode) {
    if (!hwnd_) return;
    composing_.clear();
    candidates_.clear();
    toastActive_ = true;
    toastEnglish_ = englishMode;
    skin_ = customSkin_ ? customSkin_->spec.baseSkin : SkinPreset::SystemDefault;
    darkMode_ = darkMode;
    if (!customId_.empty() && customDark_ != darkMode) setCustomSkin(customDataRoot_, customId_, customHash_, darkMode);

    dpi_ = queryDpiForWindow(hwnd_);
    recomputeHeaderBudget();
    recalculateSize();

    if (!hasCaretRect_) {
        POINT pt{};
        if (GetCursorPos(&pt)) {
            lastCaretRect_ = RECT{pt.x, pt.y - 20, pt.x + 2, pt.y};
            hasCaretRect_ = true;
        }
    }
    if (hasCaretRect_) {
        moveNearCaret(lastCaretRect_);
    }
    show();
    SetTimer(hwnd_, kToastTimerId, kToastDurationMs, nullptr);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void CandidateWindow::recomputeHeaderBudget() {
    if (!ensureFactories()) return;
    const std::optional<std::string> font = customSkin_ ? std::optional<std::string>(customSkin_->spec.fontFamily) : std::nullopt;
    const bool mono = font ? *font == "mono" : false;
    const bool serif = font ? *font == "serif" : false;
    const wchar_t* candidateFont = font && mono ? L"Consolas" : serif ? L"SimSun" : kUiFontFamily;
    const wchar_t* codeFont = !customSkin_ || mono ? L"Consolas" : serif ? L"Georgia" : kUiFontFamily;
    const wchar_t* indexFont = !customSkin_ || mono ? L"Consolas" : kUiFontFamily;
    const std::array<std::wstring_view, 3> fonts{candidateFont, codeFont, indexFont};
    const float firstSize = desktopFirstCandidateSize(firstCandidateSize_);
    const float indexSize = std::clamp(firstSize * .7f, 12.0f, 14.0f);
    // An imported file can change the effective face or scale without changing the base.
    if (lastBudgetSkin_ == skin_ && lastBudgetFirstSize_ == firstCandidateSize_ &&
        lastBudgetDpi_ == dpi_ && lastBudgetFonts_ == fonts &&
        primaryFormat_ && primaryFormat_->GetFontSize() == firstSize &&
        indexFormat_ && indexFormat_->GetFontSize() == indexSize) {
        return;
    }

    safeRelease(codeFormat_);
    safeRelease(primaryFormat_);
    safeRelease(secondaryFormat_);
    safeRelease(indexFormat_);

    auto makeFormat = [this](float sizeDip, DWRITE_FONT_WEIGHT weight, IDWriteTextFormat** out, const wchar_t* family = kUiFontFamily) {
        const auto create = [&](const wchar_t* name) {
            return dwriteFactory_->CreateTextFormat(name, nullptr, weight,
                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, sizeDip, L"", out);
        };
        if (FAILED(create(family)) && family != kUiFontFamily) create(kUiFontFamily);
        if (*out) {
            (*out)->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            (*out)->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
    };

    makeFormat(static_cast<float>(HeaderMetricsSpec::kCodeSp + 1), DWRITE_FONT_WEIGHT_MEDIUM, &codeFormat_, codeFont);
    makeFormat(firstSize, DWRITE_FONT_WEIGHT_MEDIUM, &primaryFormat_, candidateFont);
    makeFormat(firstSize, DWRITE_FONT_WEIGHT_NORMAL, &secondaryFormat_, candidateFont);
    makeFormat(indexSize, DWRITE_FONT_WEIGHT_MEDIUM, &indexFormat_, indexFont);

    const DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    for (auto* format : {primaryFormat_, secondaryFormat_}) {
        IDWriteInlineObject* ellipsis = nullptr;
        if (format && SUCCEEDED(dwriteFactory_->CreateEllipsisTrimmingSign(format, &ellipsis))) {
            format->SetTrimming(&trimming, ellipsis);
            safeRelease(ellipsis);
        }
    }

    std::wstring probe = utf8ToWide(HeaderMetricsSpec::kMeasurementProbe);
    float hPrimary = measureTextHeightDip(dwriteFactory_, primaryFormat_, probe);
    float hSecondary = measureTextHeightDip(dwriteFactory_, secondaryFormat_, probe);
    float hIndex = measureTextHeightDip(dwriteFactory_, indexFormat_, L"123456789");
    float hCode = measureTextHeightDip(dwriteFactory_, codeFormat_, L"Agjy0123456789'");

    candidateHeightDp_ = std::max(
        32.0f,
        std::max({hPrimary, hSecondary, hIndex}) + 4.0f);
    codeHeightDp_ = std::max(28.0f, hCode + 6.0f);
    headerHeightDp_ = std::max(
        HeaderMetricsSpec::kHeaderMinimumDp,
        codeHeightDp_ + candidateHeightDp_ + 8.0f);

    lastBudgetSkin_ = skin_;
    lastBudgetFirstSize_ = firstCandidateSize_;
    lastBudgetDpi_ = dpi_;
    lastBudgetFonts_ = fonts;
}

void CandidateWindow::computePageBounds(
    size_t& pageStart,
    size_t& pageEnd,
    size_t& currentPage,
    size_t& totalPages) const {
    size_t totalCount = candidates_.size();
    if (totalCount == 0) {
        pageStart = 0;
        pageEnd = 0;
        currentPage = 0;
        totalPages = 0;
        return;
    }
    size_t safeSelected = (selectedIndex_ >= 0 && static_cast<size_t>(selectedIndex_) < totalCount)
        ? static_cast<size_t>(selectedIndex_)
        : 0;
    if (!pageStarts_.empty() && pageStarts_.front() == 0 && pageStarts_.back() < totalCount) {
        auto it = std::upper_bound(pageStarts_.begin(), pageStarts_.end(), safeSelected);
        currentPage = it == pageStarts_.begin() ? 0 : static_cast<size_t>((it - pageStarts_.begin()) - 1);
        totalPages = pageStarts_.size();
        pageStart = pageStarts_[currentPage];
        pageEnd = (currentPage + 1 < totalPages) ? pageStarts_[currentPage + 1] : totalCount;
        return;
    }
    size_t ps = (pageSize_ >= 1 && pageSize_ <= 9) ? pageSize_ : kPageSize;
    totalPages = (totalCount + ps - 1) / ps;
    currentPage = safeSelected / ps;
    pageStart = currentPage * ps;
    pageEnd = std::min(totalCount, pageStart + ps);
}

void CandidateWindow::recalculateSize() {
    if (!hwnd_) return;
    // WM_LBUTTONDOWN can precede the scheduled WM_PAINT after paging.
    // Never map a click using rectangles for the previous words or DPI.
    candidateRects_.clear();
    candidateIndices_.clear();
    prevPageRect_ = nextPageRect_ = settingsRect_ = RECT{};
    ensureFactories();
    visibleCode_.clear();
    visibleCodeWidthDp_ = 0.0f;

    if (toastActive_ && composing_.empty()) {
        pageStarts_.clear();
        decorationTrailingDp_ = 0.0f;
        int newW = static_cast<int>(std::ceil(dpToPx(108.0f)));
        int newH = static_cast<int>(std::ceil(dpToPx(40.0f)));
        if (newW != width_ || newH != height_) {
            width_ = newW;
            height_ = newH;
            SetWindowPos(hwnd_, nullptr, 0, 0, width_, height_,
                         SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            if (renderTarget_) {
                renderTarget_->SetDpi(static_cast<FLOAT>(dpi_), static_cast<FLOAT>(dpi_));
                renderTarget_->Resize(D2D1::SizeU(
                    static_cast<UINT32>(std::max(1, width_)),
                    static_cast<UINT32>(std::max(1, height_))));
            }
        }
        updateWindowRegion();
        return;
    }

    // The host composition owns all preedit text. Its length must never grow
    // this window or reserve an invisible first column.
    singleCodeWidth_ = 0.0f;
    // Constrain in logical pixels to the caret monitor, including high-DPI
    // desktops. Long phrases reduce per-page count before ellipsizing.
    float maximumWidth = kDesktopCandidateMaxWidth;
    MONITORINFO monitor{sizeof(MONITORINFO)};
    const HMONITOR handle = MonitorFromRect(&lastCaretRect_, MONITOR_DEFAULTTONEAREST);
    if (handle && GetMonitorInfoW(handle, &monitor)) {
        maximumWidth = std::min(maximumWidth,
            static_cast<float>(monitor.rcWork.right - monitor.rcWork.left) * 96.0f / dpi_ - 20.0f);
    }
    maximumWidth = std::max(maximumWidth, 160.0f);
    const float textSize = primaryFormat_ ? primaryFormat_->GetFontSize() : 18.0f;
    const float padding = (kStripPadding + kStripBorder) * 2.0f;
    const float pagerSlotWidth = kDesktopPagerButtonWidth * 2.0f + 6.0f;
    const float candidatePadding = 12.0f + kDesktopCandidateIndexWidth + kCandidateTrailingPadding;
    const float cellMinimum = 40.0f + std::max(16.0f, textSize) + 2.0f;
    const float rowHeight = std::max(34.0f, candidateHeightDp_ + 4.0f);
    // Skin decorations in a wide right cap (e.g. a portrait badge) stay visible.
    decorationTrailingDp_ = 0.0f;
    if (customSkin_) {
        const auto index = static_cast<size_t>(skin::ImageRole::Candidates);
        const auto& spec = customSkin_->theme().images[index]; const auto& image = customSkin_->pixels[index];
        if (spec && image) {
            decorationTrailingDp_ = std::min(maximumWidth * 0.25f, skin::trailingDecorationDp(
                *spec, image->width, image->height, customSkin_->spec.assetScale, rowHeight + padding));
        }
    }
    maximumWidth = std::max(160.0f, maximumWidth - decorationTrailingDp_);
    const size_t maxPerPage = compactCandidatePageSize(preferredPageSize_, maximumWidth, textSize);
    std::vector<float> measuredWidths;
    measuredWidths.reserve(candidates_.size());
    for (const auto& candidate : candidates_) {
        const float wordWidth = measureTextWidthDip(dwriteFactory_, primaryFormat_, utf8ToWide(candidate));
        measuredWidths.push_back(std::max(cellMinimum, std::ceil(wordWidth) + candidatePadding));
    }
    pageStarts_ = compactCandidatePageStarts(
        measuredWidths,
        maxPerPage,
        maximumWidth - padding,
        maximumWidth - padding - pagerSlotWidth);
    pageSize_ = maxPerPage;
    if (onPageSize_) onPageSize_(pageSize_);
    if (onPageLayout_) onPageLayout_(pageStarts_);
    size_t start = 0, end = 0, page = 0, pages = 0;
    computePageBounds(start, end, page, pages);
    const float pagerWidth = pages > 1 ? pagerSlotWidth : 0.0f;
    horizontalCellWidths_.clear();
    horizontalCellWidths_.reserve(end - start);
    float contentWidth = pagerWidth;
    for (size_t index = start; index < end; ++index) {
        const float wordWidth = measureTextWidthDip(dwriteFactory_, index == start ? primaryFormat_ : secondaryFormat_,
            utf8ToWide(candidates_[index]));
        const float itemWidth = std::max(cellMinimum, std::ceil(wordWidth) + candidatePadding);
        horizontalCellWidths_.push_back(itemWidth);
        contentWidth += itemWidth;
    }
    const float fittedWidth = std::clamp(contentWidth, 80.0f, maximumWidth - padding);
    fitCompactCandidateWidths(horizontalCellWidths_, fittedWidth - pagerWidth, cellMinimum);
    const int newW = static_cast<int>(std::ceil(dpToPx(fittedWidth + padding + decorationTrailingDp_)));
    const int newH = static_cast<int>(std::ceil(dpToPx(rowHeight + padding)));
    if (newW != width_ || newH != height_) {
        width_ = newW;
        height_ = newH;
        SetWindowPos(hwnd_, nullptr, 0, 0, width_, height_, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        if (renderTarget_) {
            renderTarget_->SetDpi(static_cast<FLOAT>(dpi_), static_cast<FLOAT>(dpi_));
            renderTarget_->Resize(D2D1::SizeU(
                static_cast<UINT32>(std::max(1, width_)), static_cast<UINT32>(std::max(1, height_))));
        }
    }
    updateWindowRegion();
}

void CandidateWindow::updateWindowRegion() {
    if (!hwnd_) return;
    systemRounded_ = preferRoundedCandidateWindow(hwnd_);
    if (systemRounded_ && !toastActive_) {
        SetWindowRgn(hwnd_, nullptr, TRUE);
        return;
    }
    const int radius = toastActive_ ? height_ / 2 : static_cast<int>(std::lround(dpToPx(kStockWindowRadiusDp)));
    HRGN region = CreateRoundRectRgn(0, 0, width_ + 1, height_ + 1, radius * 2, radius * 2);
    if (region && !SetWindowRgn(hwnd_, region, TRUE)) DeleteObject(region);
}

void CandidateWindow::moveNearCaret(const RECT& caretRect) {
    HWND fg = GetForegroundWindow();
    auto isValidRect = [](const RECT& r) {
        if (r.left == 0 && r.top == 0 && r.right == 0 && r.bottom == 0) return false;
        if (r.left < -32000 || r.top < -32000 || r.right > 32000 || r.bottom > 32000) return false;
        return MonitorFromRect(&r, MONITOR_DEFAULTTONULL) != nullptr;
    };

    RECT resolved = caretRect;
    if (!isValidRect(resolved)) {
        GUITHREADINFO gti = {};
        gti.cbSize = sizeof(gti);
        if (GetGUIThreadInfo(0, &gti) && gti.hwndCaret) {
            RECT rc = gti.rcCaret;
            POINT tl{rc.left, rc.top};
            POINT br{rc.right, rc.bottom};
            if (ClientToScreen(gti.hwndCaret, &tl) && ClientToScreen(gti.hwndCaret, &br)) {
                RECT candidate{tl.x, tl.y, br.x, br.y};
                if (isValidRect(candidate)) {
                    resolved = candidate;
                }
            }
        }
    }

    if (!isValidRect(resolved) && hasCaretRect_ && fg && lastCaretFgWnd_ == fg && isValidRect(lastCaretRect_)) {
        resolved = lastCaretRect_;
    }

    if (!isValidRect(resolved)) {
        RECT fgRect{};
        bool hasFgRect = fg && GetWindowRect(fg, &fgRect);
        POINT pt{};
        if (GetCursorPos(&pt) && (!hasFgRect || PtInRect(&fgRect, pt))) {
            resolved = RECT{pt.x, pt.y - scaleForDpi(20), pt.x + 2, pt.y};
        } else if (hasFgRect) {
            int cx = fgRect.left + std::max<int>(scaleForDpi(40), static_cast<int>(fgRect.right - fgRect.left) / 3);
            int cy = fgRect.bottom - scaleForDpi(120);
            resolved = RECT{cx, cy - scaleForDpi(20), cx + 2, cy};
        }
    }

    const auto previousMonitor = MonitorFromRect(&lastCaretRect_, MONITOR_DEFAULTTONEAREST);
    const auto currentMonitor = MonitorFromRect(&resolved, MONITOR_DEFAULTTONEAREST);
    lastCaretRect_ = resolved;
    lastCaretFgWnd_ = fg;
    hasCaretRect_ = isValidRect(resolved);
    if (!hwnd_) return;
    if (previousMonitor != currentMonitor) recalculateSize();

    int x = resolved.left;
    int y = resolved.bottom + scaleForDpi(6);

    POINT pt{resolved.left, resolved.bottom};
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi = {};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(mon, &mi)) {
        RECT work = mi.rcWork;
        if (x + width_ > work.right) {
            x = std::max<int>(work.left, static_cast<int>(work.right) - width_ - scaleForDpi(8));
        }
        if (x < work.left) x = work.left;
        if (y + height_ > work.bottom) {
            y = resolved.top - height_ - scaleForDpi(6);
        }
        if (y + height_ > work.bottom) {
            y = static_cast<int>(work.bottom) - height_ - scaleForDpi(8);
        }
        if (y < work.top) y = work.top;
    }

    SetWindowPos(hwnd_, HWND_TOPMOST, x, y, width_, height_, SWP_NOACTIVATE);
}

void CandidateWindow::show() {
    if (!hwnd_) return;
    HWND fg = GetForegroundWindow();
    if (!hasCaretRect_ || (fg && lastCaretFgWnd_ != fg)) {
        moveNearCaret(RECT{});
    }
    if (!IsWindowVisible(hwnd_)) {
        ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    }
    syncGlowTimer();
}

void CandidateWindow::hide() {
    lastGlowComposing_.clear();
    hoveredCandidate_ = -1;
    if (toastActive_) {
        toastActive_ = false;
        if (hwnd_) KillTimer(hwnd_, kToastTimerId);
    }
    glowEngine_.clear();
    syncGlowTimer();
    if (hwnd_ && IsWindowVisible(hwnd_)) {
        ShowWindow(hwnd_, SW_HIDE);
    }
}

bool CandidateWindow::isVisible() const {
    return hwnd_ != nullptr && IsWindowVisible(hwnd_) != FALSE;
}

void CandidateWindow::syncGlowTimer() {
    if (!hwnd_) return;
    bool needTimer = isVisible() && glowEngine_.isEnabled() && glowEngine_.isMotionAllowed() && glowEngine_.activeCount() > 0;
    if (needTimer && !glowTimerActive_) {
        SetTimer(hwnd_, kGlowTimerId, kGlowTimerIntervalMs, nullptr);
        glowTimerActive_ = true;
    } else if (!needTimer && glowTimerActive_) {
        KillTimer(hwnd_, kGlowTimerId);
        glowTimerActive_ = false;
    }
}

void CandidateWindow::onGlowTimer() {
    glowEngine_.advanceFrame(monotonicNowNanos());
    syncGlowTimer();
    if (hwnd_) {
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

LRESULT CALLBACK CandidateWindow::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    CandidateWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<CandidateWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<CandidateWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self) {
        switch (msg) {
        case CustomSkinCache::ReadyMessage:
            if (self) self->consumeCustomSkin();
            return 0;
            case WM_PAINT:
                self->onPaint();
                return 0;
            case WM_TIMER:
                if (wp == kGlowTimerId) {
                    self->onGlowTimer();
                    return 0;
                }
                if (wp == kToastTimerId) {
                    KillTimer(hwnd, kToastTimerId);
                    self->toastActive_ = false;
                    if (self->composing_.empty()) {
                        self->hide();
                    }
                    return 0;
                }
                break;
            case WM_LBUTTONDOWN:
                self->onLButtonDown(static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp)));
                return 0;
            case WM_MOUSEMOVE:
                self->updateHover(static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp)), true);
                return 0;
            case WM_MOUSELEAVE:
                self->updateHover(0, 0, false);
                return 0;
            case WM_MOUSEWHEEL: {
                short delta = GET_WHEEL_DELTA_WPARAM(wp);
                if (self->wheelPaging_ && !self->pending_ && self->onPageChange_ && delta != 0) {
                    self->onPageChange_(delta < 0 ? 1 : -1);
                }
                return 0;
            }
            case WM_MOUSEACTIVATE:
                return MA_NOACTIVATE;
            case WM_DPICHANGED:
                self->dpi_ = HIWORD(wp);
                self->recomputeHeaderBudget();
                self->recalculateSize();
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            case WM_SETTINGCHANGE:
                self->glowEngine_.setMotionAllowed(isClientAreaAnimationEnabled());
                self->syncGlowTimer();
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void CandidateWindow::onLButtonDown(int x, int y) {
    POINT pt{x, y};
    if (candidateRects_.empty() && !pending_ && !toastActive_) UpdateWindow(hwnd_);
    if (onOpenSettings_ && PtInRect(&settingsRect_, pt)) {
        onOpenSettings_();
        return;
    }
    if (pending_) return;
    if (onPageChange_ && PtInRect(&prevPageRect_, pt)) {
        onPageChange_(-1);
        return;
    }
    if (onPageChange_ && PtInRect(&nextPageRect_, pt)) {
        onPageChange_(1);
        return;
    }
    if (!onSelect_) return;
    for (size_t i = 0; i < candidateRects_.size() && i < candidateIndices_.size(); ++i) {
        if (PtInRect(&candidateRects_[i], pt)) {
            onSelect_(candidateIndices_[i]);
            return;
        }
    }
}

void CandidateWindow::updateHover(int x, int y, bool inside) {
    int hovered = -1;
    if (inside && !pending_) {
        TRACKMOUSEEVENT tracking{sizeof(TRACKMOUSEEVENT), TME_LEAVE, hwnd_, 0};
        TrackMouseEvent(&tracking);
        const POINT point{x, y};
        for (size_t i = 0; i < candidateRects_.size() && i < candidateIndices_.size(); ++i) {
            if (PtInRect(&candidateRects_[i], point)) {
                hovered = static_cast<int>(candidateIndices_[i]);
                break;
            }
        }
    }
    if (hoveredCandidate_ != hovered) {
        hoveredCandidate_ = hovered;
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

// Cache the mask and the four spectral brushes for the lifetime of the D2D
// target. Composite the strokes first, so even six rapid presses cannot pierce
// the mask. Text, selection artwork and paging controls are drawn afterwards.
void CandidateWindow::drawStripLight(float width, float height, const std::array<ColorArgb, 4>& palette) {
    std::array<StripLight, TypingGlowEngine::kStripLimit> frame;
    const size_t count = glowEngine_.stripFrame(width, frame);
    if (!count || height <= 0) return;

    const auto createBrush = [&](const D2D1_GRADIENT_STOP* stops, UINT32 length, ID2D1LinearGradientBrush** out) {
        ID2D1GradientStopCollection* colors = nullptr;
        if (FAILED(renderTarget_->CreateGradientStopCollection(stops, length, &colors))) return;
        renderTarget_->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(
            D2D1::Point2F(0, 0), D2D1::Point2F(0, height)), colors, out);
        colors->Release();
    };
    if (!edgeMask_) {
        const auto white = ColorArgb::fromHex(0xFFFFFFFF);
        const auto alpha = [white](float a) { return toD2DColor(white.withAlpha(a)); };
        const D2D1_GRADIENT_STOP mask[] = {
            {0.f, alpha(.88f)}, {.09f, alpha(.53f)}, {.25f, alpha(.055f)},
            {.75f, alpha(.055f)}, {.91f, alpha(.53f)}, {1.f, alpha(.88f)}
        };
        createBrush(mask, 6, &edgeMask_);
        if (!edgeMask_) return;
    }
    edgeMask_->SetEndPoint(D2D1::Point2F(0, height));
    const auto bounds = D2D1::RectF(0, 0, width, height);
    auto layer = D2D1::LayerParameters(bounds);
    layer.opacityBrush = edgeMask_;
    renderTarget_->PushLayer(layer, nullptr);
    for (size_t i = 0; i < count; ++i) {
        const auto& light = frame[i];
        const auto seed = palette[light.seed];
        const auto key = seed.toColorRef() | (darkMode_ ? 0x01000000u : 0u);
        auto& brush = stripBrushes_[light.seed];
        if (stripSeeds_[light.seed] != key) safeRelease(brush);
        if (!brush) {
            const auto ramp = stripSpectrum(seed, darkMode_);
            D2D1_GRADIENT_STOP stops[7]{};
            stops[0] = {0, toD2DColor(ramp.front().withAlpha(0))};
            for (size_t k = 0; k < ramp.size(); ++k)
                stops[k + 1] = {.14f + .18f * static_cast<float>(k), toD2DColor(ramp[k])};
            stops[6] = {1, toD2DColor(ramp.back().withAlpha(0))};
            createBrush(stops, 7, &brush);
            if (!brush) continue;
            stripSeeds_[light.seed] = key;
        }
        brush->SetStartPoint({light.center - light.halfWidth, 0});
        brush->SetEndPoint({light.center + light.halfWidth, 0});
        brush->SetOpacity(light.opacity);
        renderTarget_->FillRectangle(bounds, brush);
    }
    renderTarget_->PopLayer();
}

void CandidateWindow::onPaint() {
    PAINTSTRUCT ps{};
    BeginPaint(hwnd_, &ps);
    if (!ensureDeviceResources()) {
        EndPaint(hwnd_, &ps);
        return;
    }

    const auto* custom = customSkin_ ? &customSkin_->theme() : nullptr;
    const auto color = ColorArgb::fromHex;
    const auto role = [&](skin::ColorRole name, uint32_t light, uint32_t dark) {
        return custom ? custom->color(name) : color(darkMode_ ? dark : light);
    };
    // Cloud Glass stock palette, or exact imported .fcskin colors with refined
    // floating-island geometry. Phone key textures never stretch across desktop rows.
    const auto background = role(skin::ColorRole::CandidateBackground, 0xFFFAF8F5, 0xFF131826);
    const auto ink = readableCandidateInk(role(skin::ColorRole::CandidateText, 0xFF1C1917, 0xFFF4F6FB), background);
    const auto muted = readableCandidateInk(role(skin::ColorRole::Muted, 0xFF6D655E, 0xFF9BA7BE), background);
    const auto selection = role(skin::ColorRole::Selection, 0xFFD83B12, 0xFFE64820);
    const auto selectedInk = custom ? readableCandidateInk(custom->color(skin::ColorRole::OnSelection), selection) : color(0xFFFFFFFF);
    const auto border = role(skin::ColorRole::Border, 0xFFD8DCE6, 0xFF313D56);
    const auto backgroundTop = color(darkMode_ ? 0xFF1C2336 : 0xFFFFFFFF);
    const auto backgroundBottom = color(darkMode_ ? 0xFF0F131F : 0xFFF2F4F8);
    const auto selectionTop = color(darkMode_ ? 0xFFCE411A : 0xFFD33B13);
    const auto selectionBottom = color(0xFFB9310F);
    const auto specularRim = color(darkMode_ ? 0x38FFFFFF : 0xE6FFFFFF);
    const std::array<ColorArgb, 4> cloudGlassGlow{
        color(darkMode_ ? 0xFFFF653C : 0xFFFF6238),
        color(darkMode_ ? 0xFF8B5CF6 : 0xFFFFA07A),
        color(darkMode_ ? 0xFF34D399 : 0xFFFB7185),
        color(darkMode_ ? 0xFF38BDF8 : 0xFFF59E0B),
    };
    const float w = width_ * 96.0f / dpi_, h = height_ * 96.0f / dpi_;
    const float inset = kStripBorder + kStripPadding;
    const float left = inset, right = w - inset - decorationTrailingDp_, top = inset, bottom = h - inset;
    const auto rect = [](float l, float t, float r, float b) { return D2D1::RectF(l, t, r, b); };
    const auto fillVerticalGradient = [&](const D2D1_ROUNDED_RECT& roundedRect, ColorArgb topColor, ColorArgb bottomColor) {
        const D2D1_GRADIENT_STOP stops[] = {
            {0.0f, toD2DColor(topColor)},
            {1.0f, toD2DColor(bottomColor)},
        };
        ID2D1GradientStopCollection* stopsCollection = nullptr;
        if (FAILED(renderTarget_->CreateGradientStopCollection(stops, 2, &stopsCollection)) || !stopsCollection) {
            return false;
        }
        ID2D1LinearGradientBrush* gradient = nullptr;
        const auto props = D2D1::LinearGradientBrushProperties(
            D2D1::Point2F(0.0f, roundedRect.rect.top),
            D2D1::Point2F(0.0f, roundedRect.rect.bottom));
        const bool ok = SUCCEEDED(renderTarget_->CreateLinearGradientBrush(props, stopsCollection, &gradient)) && gradient;
        if (ok) {
            renderTarget_->FillRoundedRectangle(roundedRect, gradient);
            gradient->Release();
        }
        stopsCollection->Release();
        return ok;
    };

    candidateRects_.clear();
    candidateIndices_.clear();
    prevPageRect_ = nextPageRect_ = settingsRect_ = RECT{};
    const auto hasCustomImage = [&](skin::ImageRole imageRole) {
        if (!customSkin_) return false;
        const auto idx = static_cast<size_t>(imageRole);
        return customBitmaps_[idx] != nullptr &&
               customSkin_->theme().images[idx].has_value() &&
               customSkin_->pixels[idx] != nullptr;
    };
    renderTarget_->BeginDraw();
    renderTarget_->SetTransform(D2D1::Matrix3x2F::Identity());
    renderTarget_->Clear(toD2DColor(background));
    const float outerRadius = toastActive_ ? (h - 1.0f) * 0.5f : systemRounded_ ? kSystemWindowRadiusDp : kStockWindowRadiusDp;
    if (!custom) {
        fillVerticalGradient(D2D1::RoundedRect(rect(0.0f, 0.0f, w, h), outerRadius, outerRadius),
            backgroundTop, backgroundBottom);
    } else if (hasCustomImage(skin::ImageRole::Candidates)) {
        // Art scaled to a short window gets smaller corners than the 16dp window
        // outline; paint the outline shape in the art's own edge colours first.
        ColorArgb edgeTop, edgeBottom;
        if (customImageEdgeColors(skin::ImageRole::Candidates, edgeTop, edgeBottom))
            fillVerticalGradient(D2D1::RoundedRect(rect(0.0f, 0.0f, w, h), outerRadius, outerRadius), edgeTop, edgeBottom);
        drawCustomImage(skin::ImageRole::Candidates, rect(0.0f, 0.0f, w, h));
    }
    ID2D1SolidColorBrush* brush = nullptr;
    renderTarget_->CreateSolidColorBrush(toD2DColor(ink), &brush);
    if (brush) {
        const auto text = [&](const std::wstring& label, IDWriteTextFormat* format, D2D1_RECT_F bounds, ColorArgb foreground) {
            if (!format || bounds.right <= bounds.left || label.empty()) return;
            brush->SetColor(toD2DColor(foreground));
            renderTarget_->DrawText(label.c_str(), static_cast<UINT32>(label.size()), format, bounds,
                brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
        };
        const auto hitRect = [&](D2D1_RECT_F r) -> RECT {
            return {std::lround(dpToPx(r.left)), std::lround(dpToPx(r.top)),
                    std::lround(dpToPx(r.right)), std::lround(dpToPx(r.bottom))};
        };
        if (toastActive_ && composing_.empty()) {
            const auto chip = rect(left + 1.0f, top, left + 33.0f, bottom);
            const auto chipRounded = D2D1::RoundedRect(chip, (chip.bottom - chip.top) * 0.5f, (chip.bottom - chip.top) * 0.5f);
            if (custom && hasCustomImage(skin::ImageRole::Selection)) {
                drawCustomImage(skin::ImageRole::Selection, chip);
            } else if (custom || !fillVerticalGradient(chipRounded, selectionTop, selectionBottom)) {
                brush->SetColor(toD2DColor(selection));
                renderTarget_->FillRoundedRectangle(chipRounded, brush);
            }
            const std::wstring badge = toastEnglish_ ? L"EN" : L"中";
            const float badgeW = measureTextWidthDip(dwriteFactory_, codeFormat_, badge);
            const float badgeX = chip.left + std::max(0.0f, ((chip.right - chip.left) - badgeW) * 0.5f);
            text(badge, codeFormat_, rect(badgeX, chip.top, chip.right, chip.bottom), selectedInk);
            text(toastEnglish_ ? L"英文" : L"中文", codeFormat_, rect(chip.right + 10.0f, top, right, bottom), ink);
        } else {
            drawStripLight(w - decorationTrailingDp_, h, custom ? custom->glow : cloudGlassGlow);
            const bool geek = customId_ == "fangcun.geek-mechanical";
            const bool mechanical = customId_ == "fangcun.grass-mechanical";
            const float pillRadius = geek ? 3.f : mechanical ? 7.f : kStockCandidateRadiusDp;
            size_t start = 0, end = 0, page = 0, pages = 0;
            computePageBounds(start, end, page, pages);
            float x = left;
            for (size_t index = start; index < end && (index - start) < horizontalCellWidths_.size(); ++index) {
                const size_t local = index - start;
                const auto cell = rect(x, top, x + horizontalCellWidths_[local], bottom);
                const bool active = !pending_ && static_cast<int>(index) == selectedIndex_;
                const bool hover = !pending_ && static_cast<int>(index) == hoveredCandidate_;
                if (active) {
                    if (custom && hasCustomImage(skin::ImageRole::Selection)) {
                        drawCustomImage(skin::ImageRole::Selection, cell);
                    } else {
                        const auto pill = D2D1::RoundedRect(cell, pillRadius, pillRadius);
                        if (custom || !fillVerticalGradient(pill, selectionTop, selectionBottom)) {
                            brush->SetColor(toD2DColor(selection));
                            renderTarget_->FillRoundedRectangle(pill, brush);
                        }
                        if (mechanical || geek) {
                            brush->SetColor(toD2DColor(color(geek ? 0x66000000 : 0x30000000)));
                            renderTarget_->DrawLine({cell.left + pillRadius, cell.bottom - 1.5f},
                                {cell.right - pillRadius, cell.bottom - 1.5f}, brush, 2.f);
                        }
                        if (!custom || customId_ == "fangcun.frosted-glass") {
                            brush->SetColor(toD2DColor(color(0x36FFFFFF)));
                            renderTarget_->DrawRoundedRectangle(
                                D2D1::RoundedRect(rect(cell.left + 0.5f, cell.top + 0.5f, cell.right - 0.5f, cell.bottom - 0.5f),
                                    pillRadius, pillRadius),
                                brush, 1.0f);
                        }
                    }
                } else if (hover) {
                    brush->SetColor(toD2DColor(ColorArgb::lerp(background, ink, darkMode_ ? 0.11f : 0.06f)));
                    renderTarget_->FillRoundedRectangle(
                        D2D1::RoundedRect(cell, pillRadius, pillRadius), brush);
                }
                const float numberX = cell.left + 12.0f;
                const float wordX = numberX + kDesktopCandidateIndexWidth;
                text(std::to_wstring(local + 1), indexFormat_, rect(numberX, top, wordX, bottom),
                    active ? selectedInk : muted);
                text(utf8ToWide(candidates_[index]), local == 0 ? primaryFormat_ : secondaryFormat_,
                    rect(wordX, top, cell.right - kCandidateTrailingPadding, bottom),
                    active ? selectedInk : pending_ ? muted : ink);
                candidateRects_.push_back(hitRect(cell));
                candidateIndices_.push_back(index);
                x = cell.right;
            }
            if (pages > 1) {
                const float pagerLeft = right - kDesktopPagerButtonWidth * 2.0f;
                brush->SetColor(toD2DColor(ColorArgb::lerp(background, border, 0.65f)));
                renderTarget_->DrawLine(D2D1::Point2F(pagerLeft - 3, top + 7), D2D1::Point2F(pagerLeft - 3, bottom - 7), brush, 1);
                for (int direction : {-1, 1}) {
                    const bool enabled = !pending_ && (direction < 0 ? page > 0 : page + 1 < pages);
                    const float startX = pagerLeft + (direction > 0 ? kDesktopPagerButtonWidth : 0.0f);
                    const auto cell = rect(startX, top, startX + kDesktopPagerButtonWidth, bottom);
                    const float cx = startX + kDesktopPagerButtonWidth * .5f, cy = (top + bottom) * .5f;
                    brush->SetColor(toD2DColor(enabled ? ink : ColorArgb::lerp(background, ink, .32f)));
                    renderTarget_->DrawLine(D2D1::Point2F(cx - direction * 2, cy - 4), D2D1::Point2F(cx + direction * 2, cy), brush, 1.5f);
                    renderTarget_->DrawLine(D2D1::Point2F(cx + direction * 2, cy), D2D1::Point2F(cx - direction * 2, cy + 4), brush, 1.5f);
                    if (enabled) (direction < 0 ? prevPageRect_ : nextPageRect_) = hitRect(cell);
                }
            }
        }
        if (!custom) {
            brush->SetColor(toD2DColor(specularRim));
            const float innerRadius = std::max(0.0f, outerRadius - 1.0f);
            renderTarget_->DrawRoundedRectangle(
                D2D1::RoundedRect(rect(1.5f, 1.5f, w - 1.5f, h - 1.5f), innerRadius, innerRadius), brush, 1.0f);
        }
        brush->SetColor(toD2DColor(border));
        renderTarget_->DrawRoundedRectangle(D2D1::RoundedRect(rect(.5f, .5f, w - .5f, h - .5f), outerRadius, outerRadius), brush, 1.0f);
        brush->Release();
    }
    if (renderTarget_->EndDraw() == D2DERR_RECREATE_TARGET) releaseDeviceResources();
    EndPaint(hwnd_, &ps);
}

} // namespace fangcun::tsf
