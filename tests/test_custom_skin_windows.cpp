#include "CustomSkinCache.hpp"
#include "CandidateWindow.hpp"
#include "fangcun/CandidateCellLayout.hpp"
#include <wrl/client.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <filesystem>
#include <string_view>
#include <thread>
#include <stdexcept>
namespace fangcun::tsf {
HINSTANCE g_hInstance = GetModuleHandleW(nullptr);
struct CandidateWindowTestAccess {
    static HWND hwnd(const CandidateWindow& window) { return window.hwnd_; }
    static bool loaded(const CandidateWindow& window, const std::string& hash) {
        return hash.empty() ? !window.customSkin_ : window.customSkin_ && window.customSkin_->spec.hash == hash;
    }
    static IDWriteTextFormat* primary(const CandidateWindow& window) { return window.primaryFormat_; }
    static IDWriteTextFormat* index(const CandidateWindow& window) { return window.indexFormat_; }
    static IDWriteTextFormat* secondary(const CandidateWindow& window) { return window.secondaryFormat_; }
    static const std::wstring& visibleCode(const CandidateWindow& window) { return window.visibleCode_; }
    static int width(const CandidateWindow& window) { return window.width_; }
    static int height(const CandidateWindow& window) { return window.height_; }
    static bool singleRow(const CandidateWindow& window) { return window.layout_ == CandidateLayout::SingleRow; }
    static bool roundedPlate(const CandidateWindow& window) {
        // Windows 11 rounds the frame itself; older systems keep the GDI region.
        if (window.systemRounded_) return true;
        const HRGN region = CreateRectRgn(0, 0, 0, 0);
        if (!region) return false;
        const bool rounded = GetWindowRgn(window.hwnd_, region) != ERROR &&
            !PtInRegion(region, 0, 0) && PtInRegion(region, window.width_ / 2, window.height_ / 2);
        DeleteObject(region);
        return rounded;
    }
    static void paint(CandidateWindow& window) {
        // Exercise Direct2D and the hit regions the painter creates while the HWND remains hidden.
        InvalidateRect(window.hwnd_, nullptr, FALSE);
        SendMessageW(window.hwnd_, WM_PAINT, 0, 0);
    }
    static const std::vector<RECT>& cells(const CandidateWindow& window) { return window.candidateRects_; }
    static const std::vector<size_t>& indices(const CandidateWindow& window) { return window.candidateIndices_; }
    static RECT previous(const CandidateWindow& window) { return window.prevPageRect_; }
    static RECT next(const CandidateWindow& window) { return window.nextPageRect_; }
    static float buttonWidth(const CandidateWindow& window, RECT target) {
        return (target.right - target.left) * 96.0f / static_cast<float>(window.dpi_);
    }
    static void click(CandidateWindow& window, RECT target) {
        const LONG x = (target.left + target.right) / 2;
        const LONG y = (target.top + target.bottom) / 2;
        SendMessageW(window.hwnd_, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
    }
    static std::wstring family(const CandidateWindow& window, bool code=false) {
        auto* format = code ? window.codeFormat_ : window.primaryFormat_;
        if (!format) return {};
        std::wstring name(static_cast<size_t>(format->GetFontFamilyNameLength()) + 1, L'\0');
        if (FAILED(format->GetFontFamilyName(name.data(), static_cast<UINT32>(name.size())))) return {};
        name.resize(name.size()-1);return name;
    }
    static bool hasCandidateColor(const CandidateWindow& window,uint8_t red) {
        return window.customSkin_ && window.customSkin_->theme().color(skin::ColorRole::CandidateText).r == red;
    }
    static bool hasDecodedRole(const CandidateWindow& window, skin::ImageRole role) {
        const auto idx = static_cast<size_t>(role);
        return window.customSkin_ && window.customSkin_->pixels[idx] != nullptr;
    }
    static bool neutral(const CandidateWindow& window) {
        return window.skin_ == fangcun::SkinPreset::SystemDefault && !window.activeBuiltinStyle();
    }
};
}
using namespace fangcun::tsf;
using namespace fangcun::skin;
#define CHECK(c,m) do{if(!(c)){std::cerr<<"[FAIL] "<<m<<" at "<<__LINE__<<'\n';return 1;}}while(false)
std::string iniFixture(const std::string& hash, std::string_view id = "fangcun.test",
                       std::string_view base = "mechanical") {
    std::string s = "schema_version=1\nid=" + std::string(id) + "\nhash=" + hash +
        "\nbase_skin=" + std::string(base) + "\nasset_scale=2\nfont_family=sans\npress_offset_dp=1\n";
    for(const auto mode:{"light_","dark_"}){
        for(const auto key:colorNames)s+=std::string(mode)+std::string(key)+"=#123456\n";
        for(int i=0;i<4;++i)s+=std::string(mode)+"glow_"+std::to_string(i)+"=#abcdef\n";
        s+=std::string(mode)+"image_candidates=light/paper.png\n"+mode+"scale_candidates=stretch\n"+mode+"insets_candidates=0,0,0,0\n";
    }return s;
}
bool waitNotification(HWND hwnd){
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(8);
    while(std::chrono::steady_clock::now()<deadline){MSG msg{};if(PeekMessageW(&msg,hwnd,CustomSkinCache::ReadyMessage,CustomSkinCache::ReadyMessage,PM_REMOVE))return true;MsgWaitForMultipleObjects(0,nullptr,FALSE,10,QS_POSTMESSAGE);}return false;
}
void drainNotifications(HWND hwnd){MSG msg{};while(PeekMessageW(&msg,hwnd,CustomSkinCache::ReadyMessage,CustomSkinCache::ReadyMessage,PM_REMOVE)) {}}
bool waitCandidateStyle(CandidateWindow& window,const std::string& hash) {
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(8);
    while(std::chrono::steady_clock::now()<deadline) {
        MSG msg{};
        if(PeekMessageW(&msg,CandidateWindowTestAccess::hwnd(window),CustomSkinCache::ReadyMessage,CustomSkinCache::ReadyMessage,PM_REMOVE)) {
            DispatchMessageW(&msg);
            if(CandidateWindowTestAccess::loaded(window,hash))return true;
        }
        MsgWaitForMultipleObjects(0,nullptr,FALSE,10,QS_POSTMESSAGE);
    }
    return false;
}
void writeBytes(const std::filesystem::path& path,const void* data,size_t size){std::ofstream out(path,std::ios::binary);out.write(static_cast<const char*>(data),static_cast<std::streamsize>(size));if(!out)throw std::runtime_error("Cannot write owned fixture");}
int main(){
    wchar_t temporary[MAX_PATH]{},unique[MAX_PATH]{};CHECK(GetTempPathW(MAX_PATH,temporary)&&GetTempFileNameW(temporary,L"fcs",0,unique),"Create private temporary path");
    DeleteFileW(unique);const std::filesystem::path root(unique);std::filesystem::create_directory(root);
    struct Cleanup{std::filesystem::path root;~Cleanup(){std::error_code ec;std::filesystem::remove_all(root,ec);}}cleanup{root};
    const std::string hash(64,'a');const auto pack=root/"skins"/hash;std::filesystem::create_directories(pack/"light");
    const auto ini=iniFixture(hash);writeBytes(pack/"resolved.ini",ini.data(),ini.size());
    const unsigned char png[]{137,80,78,71,13,10,26,10,0,0,0,13,73,72,68,82,0,0,0,2,0,0,0,2,8,6,0,0,0,114,182,13,36,0,0,0,20,73,68,65,84,120,156,99,248,207,192,240,31,8,27,24,128,52,24,0,0,68,210,9,120,182,135,35,75,0,0,0,0,73,69,78,68,174,66,96,130};
    writeBytes(pack/"light/paper.png",png,sizeof(png));
    const HWND hwnd=CreateWindowExW(0,L"STATIC",L"skin-test",0,0,0,0,0,HWND_MESSAGE,nullptr,GetModuleHandleW(nullptr),nullptr);CHECK(hwnd,"Create notification sink");
    struct WindowCleanup{HWND hwnd;~WindowCleanup(){DestroyWindow(hwnd);}}windowCleanup{hwnd};
    CustomSkinCache cache;cache.request(hwnd,root,"fangcun.test",hash,false);CHECK(waitNotification(hwnd),"Real WIC worker must finish");
    auto loaded=cache.takeReady();CHECK(loaded&&!loaded->dark,"Light package loaded on background worker");
    auto pixels=loaded->pixels[size_t(ImageRole::Candidates)];CHECK(pixels&&pixels->width==2&&pixels->height==2&&pixels->bgra.size()==16,"Real PNG decoded at exact size");
    CHECK(pixels->bgra[0]==0&&pixels->bgra[2]==255&&pixels->bgra[3]==255,"WIC converts to BGRA");
    CHECK(pixels->bgra[5]==128&&pixels->bgra[7]==128,"Transparent pixels use premultiplied alpha");
    CHECK(cache.takeReady()==loaded,"A second queued notification cannot erase a newer result");
    loaded.reset();pixels.reset();
    // Rapid requests are superseded without exposing stale light/identity data.
    cache.request(hwnd,root,"fangcun.missing",std::string(64,'b'),false);
    cache.request(hwnd,root,"fangcun.test",hash,true);CHECK(waitNotification(hwnd),"Replacement request must finish");
    loaded=cache.takeReady();
    if(!loaded){CHECK(waitNotification(hwnd),"Latest request notification must arrive");loaded=cache.takeReady();}
    CHECK(loaded&&loaded->dark&&loaded->spec.id=="fangcun.test","Superseded jobs may never apply to the newer request");
    // Missing/bad artwork leaves only the current package's palette, not old pixels.
    writeBytes(pack/"light/paper.png","not PNG",7);drainNotifications(hwnd);cache.request(hwnd,root,"fangcun.test",hash,false);CHECK(waitNotification(hwnd),"Broken image request finishes");
    loaded=cache.takeReady();CHECK(loaded&&!loaded->pixels[size_t(ImageRole::Candidates)]&&loaded->theme().color(ColorRole::Text).r==0x12,"Bad PNG safely uses package color fallback");
    auto unsafe=ini;unsafe.replace(unsafe.find("light/paper.png"),15,"../escape.png");writeBytes(pack/"resolved.ini",unsafe.data(),unsafe.size());
    drainNotifications(hwnd);cache.request(hwnd,root,"fangcun.test",hash,false);CHECK(waitNotification(hwnd)&&!cache.takeReady(),"Traversal rejected before opening external file");
    writeBytes(pack/"resolved.ini",ini.data(),ini.size());drainNotifications(hwnd);cache.request(hwnd,root,"fangcun.test",hash,false,false);CHECK(waitNotification(hwnd),"Palette-only fallback UI load");
    loaded=cache.takeReady();CHECK(loaded&&!loaded->pixels[size_t(ImageRole::Candidates)],"Palette-only mode never decodes artwork");
    // Retired editor data on disk cannot activate a named builtin or replace a
    // neutral/default font, even if an old caller invokes the compatibility API.
    const std::string profileHash(64,'c');
    const auto profileRoot=root/"builtin-styles"/"wood_type"/profileHash;
    std::filesystem::create_directories(profileRoot);
    const auto profileIni="schema_version=1\nbuiltin=wood_type\nhash="+profileHash+"\nfont_family=mono\ndark_candidate_text=#ff0000\n";
    writeBytes(profileRoot/"resolved.ini",profileIni.data(),profileIni.size());
    std::vector<size_t> clickedCandidates;
    std::vector<int> clickedPages;
    CandidateWindow candidate([&](size_t index) { clickedCandidates.push_back(index); }, [] {},
                              [&](int delta) { clickedPages.push_back(delta); });
    CHECK(candidate.create(nullptr),"Real candidate HWND and DirectWrite factory are available");
    candidate.setBuiltinStyle(root,"wood_type",profileHash,true);
    candidate.update("a",{"啊","阿"},0,false,fangcun::InputScheme::Pinyin,fangcun::SkinPreset::WoodType,true,20,true);
    CHECK(CandidateWindowTestAccess::neutral(candidate),"Legacy builtin reference is ignored and no-package candidate remains neutral");
    CHECK(CandidateWindowTestAccess::family(candidate)!=L"Consolas","Retired builtin font never affects default candidates");

    // The existing first-key and color-only font-cache coverage now uses actual
    // local .fcskin-derived INI, rather than the removed builtin editor feature.
    const std::string fontHash(64,'e'),colorOnlyHash(64,'f');
    const auto fontRoot=root/"skins"/fontHash,colorRoot=root/"skins"/colorOnlyHash;
    std::filesystem::create_directories(fontRoot/"light");std::filesystem::create_directories(colorRoot/"light");
    auto fontIni=iniFixture(fontHash);fontIni.replace(fontIni.find("font_family=sans"),16,"font_family=mono");
    auto colorIni=iniFixture(colorOnlyHash);colorIni.replace(colorIni.find("font_family=sans"),16,"font_family=mono");
    const auto colorField=colorIni.find("dark_candidate_text=#123456");
    colorIni.replace(colorField,27,"dark_candidate_text=#654321");
    writeBytes(fontRoot/"resolved.ini",fontIni.data(),fontIni.size());writeBytes(colorRoot/"resolved.ini",colorIni.data(),colorIni.size());
    writeBytes(fontRoot/"light/paper.png",png,sizeof(png));writeBytes(colorRoot/"light/paper.png",png,sizeof(png));
    candidate.setCustomSkin(root,"fangcun.test",fontHash,true);
    CHECK(waitCandidateStyle(candidate,fontHash),"Saved dark local package loads before the first key");
    CHECK(CandidateWindowTestAccess::hasDecodedRole(candidate,ImageRole::Candidates),
          "Custom third-party .fcskin decodes candidate artwork for native rendering");
    candidate.update("a",{"啊","阿"},0,false,fangcun::InputScheme::Pinyin,fangcun::SkinPreset::WoodType,true,20,true);
    CHECK(CandidateWindowTestAccess::family(candidate)==L"Consolas"&&CandidateWindowTestAccess::family(candidate,true)==L"Consolas","First key uses the package's saved monospace font");
    auto* format=CandidateWindowTestAccess::primary(candidate);
    candidate.update("ai",{"爱","矮"},0,false,fangcun::InputScheme::Pinyin,fangcun::SkinPreset::WoodType,true,20,true);
    CHECK(CandidateWindowTestAccess::primary(candidate)==format,"Further typing reuses the measured format");
    candidate.setBuiltinStyle(root,"wood_type",profileHash,true);
    CHECK(CandidateWindowTestAccess::primary(candidate)==format,"Retired builtin activation cannot replace a local format");
    candidate.setCustomSkin(root,"fangcun.test",colorOnlyHash,true);
    CHECK(waitCandidateStyle(candidate,colorOnlyHash),"Color-only local package replacement finishes");
    CHECK(CandidateWindowTestAccess::primary(candidate)==format&&CandidateWindowTestAccess::hasCandidateColor(candidate,0x65),"Only colors changed, so font formats remain cached");
    candidate.setCustomSkin(root,"","",true);
    CHECK(CandidateWindowTestAccess::neutral(candidate)&&CandidateWindowTestAccess::family(candidate)!=L"Consolas","Removing the last selected pack restores neutral type without a new key");

    // Exercise the desktop style in the production WIC/DirectWrite/Direct2D path.
    struct DesktopPack {
        std::string_view id;
        std::string_view base;
        char hashByte;
        bool standalone = false;
        CandidateLayout representativeLayout = CandidateLayout::DoubleRow;
    };
    const DesktopPack desktopPacks[]{
        {"fangcun.grass-mechanical", "mechanical", '1'},
        {"fangcun.geek-mechanical", "brutal", '2'},
        {"fangcun.frosted-glass", "mechanical", '3'},
        {"fangcun.win-silver-mist", "mechanical", '4', true, CandidateLayout::DoubleRow},
        {"fangcun.win-ink-paper", "typewriter", '5', true, CandidateLayout::Vertical},
        {"fangcun.win-graphite", "brutal", '6', true, CandidateLayout::SingleRow},
    };
    const std::vector<std::string> words{
        "搭", "大", "da", "打", "答", "凑", "臻", "cz", "睥", "示", "思路", "所以",
    };
    const std::string longCode = std::string(140, 'x') + "wan'shang";
    candidate.setPageSize(5);
    for (const auto& desktop : desktopPacks) {
        const std::string desktopHash(64, desktop.hashByte);
        const auto desktopRoot = root / "skins" / desktopHash;
        std::filesystem::create_directories(desktopRoot / "light");
        const auto desktopIni = iniFixture(desktopHash, desktop.id, desktop.base);
        writeBytes(desktopRoot / "resolved.ini", desktopIni.data(), desktopIni.size());
        writeBytes(desktopRoot / "light/paper.png", png, sizeof(png));
        for (const bool dark : {false, true}) {
            candidate.setCustomSkin(root, std::string(desktop.id), desktopHash, dark);
            CHECK(waitCandidateStyle(candidate, desktopHash), "Desktop skin fixture loads through the native worker");
            for (const auto layout : {CandidateLayout::DoubleRow, CandidateLayout::SingleRow, CandidateLayout::Vertical}) {
                // All saved legacy layouts migrate to the same approved strip.
                candidate.setLayout(layout);
                const auto update = [&](const std::string& code, int selected, bool pending = false) {
                    candidate.update(code, words, selected, pending, fangcun::InputScheme::Pinyin,
                                     fangcun::SkinPreset::SystemDefault, dark, 30, false);
                };
                update("da", 0);
                auto* desktopPrimary = CandidateWindowTestAccess::primary(candidate);
                auto* desktopIndex = CandidateWindowTestAccess::index(candidate);
                CHECK(desktopPrimary && desktopPrimary->GetFontSize() == fangcun::desktopFirstCandidateSize(30) &&
                      desktopIndex && desktopIndex->GetFontSize() == 14.0f &&
                      desktopIndex->GetFontWeight() == DWRITE_FONT_WEIGHT_MEDIUM &&
                      CandidateWindowTestAccess::secondary(candidate)->GetFontSize() == desktopPrimary->GetFontSize(),
                      "All desktop layouts use the same compact emphasis and number format");
                CHECK(CandidateWindowTestAccess::visibleCode(candidate).empty() &&
                      CandidateWindowTestAccess::singleRow(candidate),
                      "Preedit stays in the TSF host and all saved layouts use the single row");
                CHECK(CandidateWindowTestAccess::roundedPlate(candidate),
                      "Every desktop skin uses the approved rounded native frame");
                const auto shortWidth = CandidateWindowTestAccess::width(candidate);
                const auto shortHeight = CandidateWindowTestAccess::height(candidate);
                update(longCode, 0);
                CHECK(CandidateWindowTestAccess::visibleCode(candidate).empty() &&
                      CandidateWindowTestAccess::width(candidate) == shortWidth &&
                      CandidateWindowTestAccess::height(candidate) == shortHeight,
                      "Long composing text cannot create a header, empty column, or second row");
                update(longCode, 5);

                CandidateWindowTestAccess::paint(candidate);
                const auto previous = CandidateWindowTestAccess::previous(candidate);
                const auto next = CandidateWindowTestAccess::next(candidate);
                const auto& cells = CandidateWindowTestAccess::cells(candidate);
                const auto& indices = CandidateWindowTestAccess::indices(candidate);
                const std::vector<size_t> middleIndices{5, 6, 7, 8, 9};
                CHECK(!IsRectEmpty(&previous) && !IsRectEmpty(&next) && previous.right == next.left &&
                      previous.top == next.top && previous.bottom == next.bottom,
                      "Middle-page navigation supplies two adjacent and equally placed hit targets");
                CHECK(std::abs(CandidateWindowTestAccess::buttonWidth(candidate, next) - fangcun::kDesktopPagerButtonWidth) <= 1.0f,
                      "The native pager uses its compact desktop width after DPI rounding");
                CHECK(indices == middleIndices && cells.size() == middleIndices.size(),
                      "The rendered page exposes only the configured slice and preserves global candidate indices");
                for (const auto& cell : cells) {
                    RECT overlap{};
                    CHECK(!IsRectEmpty(&cell) && cell.top == previous.top && cell.bottom == previous.bottom &&
                          !IntersectRect(&overlap, &cell, &previous) &&
                          !IntersectRect(&overlap, &cell, &next),
                          "Every word and pager shares one row with nonoverlapping hit targets");
                }
                clickedPages.clear();
                clickedCandidates.clear();
                CandidateWindowTestAccess::click(candidate, previous);
                CandidateWindowTestAccess::click(candidate, next);
                CandidateWindowTestAccess::click(candidate, cells[1]);
                const std::vector<int> directions{-1, 1};
                const std::vector<size_t> chosen{6};
                CHECK(clickedPages == directions && clickedCandidates == chosen,
                      "Both arrow hits and the middle page's second word dispatch the correct action");
                const RECT secondCell = cells[1];

                update("da", 5, true);
                CandidateWindowTestAccess::paint(candidate);
                const auto pendingPrev = CandidateWindowTestAccess::previous(candidate);
                const auto pendingNext = CandidateWindowTestAccess::next(candidate);
                CHECK(IsRectEmpty(&pendingPrev) && IsRectEmpty(&pendingNext),
                      "Pending pages expose no enabled arrow targets");
                CandidateWindowTestAccess::click(candidate, next);
                CandidateWindowTestAccess::click(candidate, secondCell);
                CHECK(clickedPages == directions && clickedCandidates == chosen,
                      "Pending windows ignore stale arrow and candidate coordinates");

                for (const int endpoint : {0, 10}) {
                    update("da", endpoint);
                    CandidateWindowTestAccess::paint(candidate);
                    const auto endpointPrev = CandidateWindowTestAccess::previous(candidate);
                    const auto endpointNext = CandidateWindowTestAccess::next(candidate);
                    CHECK((!!IsRectEmpty(&endpointPrev)) == (endpoint == 0) &&
                          (!!IsRectEmpty(&endpointNext)) == (endpoint == 10),
                          "Each page endpoint disables only the arrow with no destination");
                }
            }

            // Use the actual DirectWrite formats and painted HWND hit targets. On
            // narrow screens a word can land on a later page, so find its global index.
            candidate.setPageSize(9);
            for (const int size : {16, 20, 30}) {
                const float expected = size == 16 ? 12.0f : size == 20 ? 12.6f : 14.0f;
                for (const int target : {6, 8}) {
                    candidate.update("da", words, target, false, fangcun::InputScheme::Pinyin,
                                     fangcun::SkinPreset::SystemDefault, dark, size, true);
                    CandidateWindowTestAccess::paint(candidate);
                    auto* number = CandidateWindowTestAccess::index(candidate);
                    CHECK(number && std::abs(number->GetFontSize() - expected) < 0.001f,
                          "Number size follows the text size within the 12 to 14 DIP limits");
                    const auto& indices = CandidateWindowTestAccess::indices(candidate);
                    const auto& cells = CandidateWindowTestAccess::cells(candidate);
                    const auto found = std::find(indices.begin(), indices.end(), static_cast<size_t>(target));
                    CHECK(found != indices.end() && cells.size() == indices.size(),
                          "Seventh and ninth words have painted mouse targets");
                    const RECT cell = cells[static_cast<size_t>(found - indices.begin())];
                    CHECK(!IsRectEmpty(&cell), "The word has a nonempty click area");
                    clickedCandidates.clear();
                    CandidateWindowTestAccess::click(candidate, cell);
                    CHECK(clickedCandidates.size() == 1 && clickedCandidates.front() == static_cast<size_t>(target),
                          "Seventh and ninth clicks dispatch exactly the corresponding word");
                }
            }
            candidate.setPageSize(5);
        }
    }
    candidate.setCustomSkin(root, "fangcun.test", hash, false);
    CHECK(waitCandidateStyle(candidate, hash), "An unrelated same-base package loads after the desktop glass");
    candidate.update("da", words, 0, false, fangcun::InputScheme::Pinyin,
                     fangcun::SkinPreset::SystemDefault, false, 30, false);
    CandidateWindowTestAccess::paint(candidate);
    CHECK(CandidateWindowTestAccess::primary(candidate) &&
          CandidateWindowTestAccess::primary(candidate)->GetFontSize() == fangcun::desktopFirstCandidateSize(30),
          "Other packages retain the same restrained desktop size after switching");
    candidate.destroy();
    cache.stop();std::cout<<"[PASS] Windows WIC, native desktop candidate layout, safe package colors, local font caching and retired builtin isolation checks passed\n";
    return 0;
}
