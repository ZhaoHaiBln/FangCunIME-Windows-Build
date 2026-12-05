// UI-thread helpers for a stock WPF TextBox. Profile selection uses Windows;
// letters only enter the foreground app via normal hardware-style SendInput.
#define NOMINMAX
#include <windows.h>
#include <msctf.h>
#include <wrl/client.h>
#include <filesystem>
#include <cstdio>
#include "../tsf/include/Guid.hpp"
using namespace fangcun::tsf;
using Microsoft::WRL::ComPtr;
extern "C" __declspec(dllexport) int SelectFangCun() {
    ComPtr<ITfInputProcessorProfiles> legacy;
    ComPtr<ITfInputProcessorProfileMgr> mgr;
    HRESULT hr=CoCreateInstance(CLSID_TF_InputProcessorProfiles,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&legacy));
    if (FAILED(hr) || FAILED(hr=legacy.As(&mgr))) return hr;
    const HRESULT lang=legacy->ChangeCurrentLanguage(kLangIdZhCn);
    const HRESULT select=mgr->ActivateProfile(TF_PROFILETYPE_INPUTPROCESSOR,kLangIdZhCn,CLSID_FangCunTextService,
        GUID_FangCunProfile_Flypy,nullptr, TF_IPPMF_FORPROCESS|TF_IPPMF_ENABLEPROFILE|TF_IPPMF_DONTCARECURRENTINPUTLANGUAGE);
    TF_INPUTPROCESSORPROFILE active{};
    hr=mgr->GetActiveProfile(GUID_TFCAT_TIP_KEYBOARD,&active);
    printf("DESKTOP_TSF language=0x%08lx select=0x%08lx active=0x%08lx langid=0x%04x\n",
           (unsigned long)lang,(unsigned long)select,(unsigned long)hr,active.langid);
    fflush(stdout);
    return SUCCEEDED(hr) && active.clsid==CLSID_FangCunTextService && active.guidProfile==GUID_FangCunProfile_Flypy ? 0 : 1;
}
extern "C" __declspec(dllexport) int InstalledTipLoaded(const wchar_t* dir) {
    wchar_t name[32768];
    HMODULE module=GetModuleHandleW(L"FangCunTSF.dll");
    if (!module || !GetModuleFileNameW(module,name,32768)) return 0;
    std::error_code ec;
    return std::filesystem::equivalent(name,std::filesystem::path(dir)/L"FangCunTSF.dll",ec) ? 1 : -1;
}
extern "C" __declspec(dllexport) int VisibleCandidate() {
    bool visible=false;
    EnumThreadWindows(GetCurrentThreadId(), [](HWND h,LPARAM state)->BOOL {
        wchar_t cls[100]{}; GetClassNameW(h,cls,100);
        if (IsWindowVisible(h) && !wcscmp(cls,L"FangCunCandidateWindowClass")) {
            *reinterpret_cast<bool*>(state)=true; return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&visible));
    return visible;
}
extern "C" __declspec(dllexport) int PressForegroundKey(HWND hwnd, WORD vk) {
    if (GetForegroundWindow()!=hwnd || !GetFocus() || GetAncestor(GetFocus(),GA_ROOT)!=hwnd) return 0;
    INPUT press[2]{};
    press[0].type=press[1].type=INPUT_KEYBOARD;
    press[0].ki.wVk=press[1].ki.wVk=vk;
    press[0].ki.wScan=press[1].ki.wScan=static_cast<WORD>(MapVirtualKeyW(vk,MAPVK_VK_TO_VSC));
    press[1].ki.dwFlags=KEYEVENTF_KEYUP;
    return SendInput(2,press,sizeof(INPUT))==2;
}
