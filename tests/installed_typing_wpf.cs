// An ordinary stock WPF editor with no custom text store or TIP event handlers.
// The only document modification comes from the window's normal OS input path.
using System;
using System.Globalization;
using System.Runtime.InteropServices;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Interop;
using System.Windows.Threading;

internal static class InstalledEditorTest {
    [DllImport("desktop-input.dll")] static extern int SelectFangCun();
    [DllImport("desktop-input.dll",CharSet=CharSet.Unicode,ExactSpelling=true)] static extern int InstalledTipLoaded(string dir);
    [DllImport("desktop-input.dll")] static extern int VisibleCandidate();
    [DllImport("desktop-input.dll")] static extern int PressForegroundKey(IntPtr hwnd, ushort key);
    [DllImport("user32.dll")] static extern bool SetForegroundWindow(IntPtr h);
    [DllImport("user32.dll")] static extern IntPtr GetForegroundWindow();

    [STAThread] static int Main(string[] args) {
        if(args.Length!=1) return 1;
        var app=new Application();
        var editor=new TextBox {FontSize=24, AcceptsReturn=true};
        var window=new Window {Content=editor, Title="FangCun keyboard acceptance", Width=530,Height=170};
        InputMethod.SetIsInputMethodEnabled(editor,true);
        var timer=new DispatcherTimer {Interval=TimeSpan.FromMilliseconds(350)};
        var phase=0; var ticks=0; bool active=false, sawCandidate=false; int rc=77;
        Action<int,string> finish=(code,reason)=>{
            rc=code; timer.Stop();
            Console.WriteLine("DESKTOP_TYPING={0} editor=WPF-TextBox reason={1}",code==0?"PASS":code==77?"UNVERIFIED":"FAIL",reason);
            app.Shutdown();
        };
        window.ContentRendered+=(s,e)=>{
            window.Activate(); editor.Focus(); Keyboard.Focus(editor);
            SetForegroundWindow(new WindowInteropHelper(window).Handle);
            timer.Start();
        };
        timer.Tick+=(s,e)=>{
            try {
                var hwnd=new WindowInteropHelper(window).Handle;
                if(++ticks>45) { finish(77,"desktop-or-input-service-did-not-become-ready"); return; }
                if(phase==0) {
                    if(GetForegroundWindow()!=hwnd || !editor.IsKeyboardFocused) { window.Activate(); SetForegroundWindow(hwnd); editor.Focus(); return; }
                    try { InputLanguageManager.Current.CurrentInputLanguage=CultureInfo.GetCultureInfo("zh-CN"); }
                    catch(ArgumentException) { Console.WriteLine("WPF input language not in user language list"); }
                    phase++; return;
                }
                if(phase==1) { active=SelectFangCun()==0; phase++; return; }
                if(GetForegroundWindow()!=hwnd || !editor.IsKeyboardFocused) { finish(77,"lost-focused-test-editor"); return; }
                if(phase==2 && ticks<8) return;
                if(phase==2 || phase==3) {
                    if(PressForegroundKey(hwnd,(ushort)(phase==2?'N':'I'))!=1) { finish(77,"SendInput-unavailable"); return; }
                    phase++; return;
                }
                int loaded=InstalledTipLoaded(args[0]);
                if(loaded<0) { finish(1,"different-DLL-loaded"); return; }
                if(phase==4) {
                    if(VisibleCandidate()==0 && ticks<32) return;
                    sawCandidate=VisibleCandidate()!=0;
                    Console.WriteLine("DESKTOP_BEFORE_SELECT activeProfile={0} installedDll={1} candidateVisible={2}",active,loaded,sawCandidate);
                    if(!sawCandidate) { finish(active && loaded==1?1:77,"no-FangCun-candidate-after-OS-keystrokes"); return; }
                    if(loaded!=1) { finish(1,"candidate-without-installed-DLL"); return; }
                    if(PressForegroundKey(hwnd,(ushort)'1')!=1) { finish(77,"number-key-SendInput-unavailable"); return; }
                    phase++; return;
                }
                if(phase==5 && ticks<42 && (editor.Text!="\u4f60" || VisibleCandidate()!=0)) return;
                bool ok=editor.Text=="\u4f60" && VisibleCandidate()==0 && loaded==1;
                if(ok) Console.WriteLine("DESKTOP_COMMITTED=U+4F60 keys=N,I,1 via=Win32-SendInput");
                finish(ok?0:1,ok?"installed-TIP-committed-numbered-candidate-in-stock-editor":"incorrect-or-uncommitted-editor-text");
            } catch(Exception ex) { Console.WriteLine(ex.ToString()); finish(1,"exception-in-editor-test"); }
        };
        app.Run(window);
        return rc;
    }
}
