using System;
using System.Runtime.InteropServices;
using System.Text;

// Windows: MN1 Relay's window is the app's only window on the PC.
//  - Sony's PortraitSRDManager opens a second Unity window, a preview of the ELF-MN1 (empty in this
//    app), on the PC's main screen whenever the PC has two or more monitors, and opens it again
//    whenever it is hidden or minimised. It is left shown, so the plugin leaves it alone, but small
//    and outside every monitor. (Cloaking it, DWM's way to hide a shown window, made Unity's frame
//    rate unsteady: 43-64 fps in a session instead of 58-62.)
//  - The Unity windows (the one full screen on the ELF-MN1, and the preview) are tool windows: they
//    are not on the taskbar or in Alt+Tab.
// Only once there are two Unity windows, and one of them covers a whole monitor (the ELF-MN1's), is
// the other one moved: before that the plugin is still placing the main window.
static class OneWindow
{
#if UNITY_STANDALONE_WIN && !UNITY_EDITOR
    static int _frame;
    static uint _pid;
    static readonly StringBuilder _class = new StringBuilder(64);
    static readonly EnumWindowsProc _each = Each;   // kept alive: Windows calls it back
    static ITaskbarList _taskbar;
    static readonly System.Collections.Generic.List<IntPtr> _unity = new System.Collections.Generic.List<IntPtr>();

    // Every few frames: cheap (one pass over the top-level windows) and soon after the plugin opens
    // the preview, so it does not stay on the screen.
    public static void Keep()
    {
        if (++_frame % 4 != 0) return;
        if (_pid == 0) _pid = GetCurrentProcessId();
        _unity.Clear();
        EnumWindows(_each, IntPtr.Zero);
        if (_unity.Count < 2) return;
        var full = 0;
        foreach (var h in _unity) if (CoversMonitor(h)) full++;
        if (full != 1) return;
        foreach (var h in _unity)
        {
            if (CoversMonitor(h) || !GetWindowRect(h, out var r)) continue;
            // Left of all the monitors, 64 x 64 pixels (Unity draws the preview at that size).
            var x = GetSystemMetrics(SM_XVIRTUALSCREEN) - 64 - 100;
            var y = GetSystemMetrics(SM_YVIRTUALSCREEN);
            if (r.left != x || r.top != y || r.right - r.left != 64 || r.bottom - r.top != 64)
                SetWindowPos(h, HWND_BOTTOM, x, y, 64, 64, SWP_NOACTIVATE);
        }
    }

    static bool Each(IntPtr h, IntPtr _)
    {
        GetWindowThreadProcessId(h, out var pid);
        if (pid != _pid || !IsWindowVisible(h)) return true;
        _class.Length = 0;
        GetClassName(h, _class, _class.Capacity);
        if (_class.ToString() != "UnityWndClass") return true;

        var ex = GetWindowLongPtr(h, GWL_EXSTYLE).ToInt64();
        if ((ex & WS_EX_TOOLWINDOW) == 0 || (ex & WS_EX_APPWINDOW) != 0)
        {
            SetWindowLongPtr(h, GWL_EXSTYLE, new IntPtr((ex | WS_EX_TOOLWINDOW) & ~WS_EX_APPWINDOW));
            try
            {
                if (_taskbar == null) { _taskbar = (ITaskbarList)new TaskbarList(); _taskbar.HrInit(); }
                _taskbar.DeleteTab(h);   // the taskbar keeps a button it already has
            }
            catch (Exception) { }
        }
        _unity.Add(h);
        return true;
    }

    static bool CoversMonitor(IntPtr h)
    {
        if (!GetWindowRect(h, out var r)) return false;
        var info = new MONITORINFO { cbSize = Marshal.SizeOf<MONITORINFO>() };
        if (!GetMonitorInfo(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), ref info)) return false;
        var m = info.rcMonitor;
        return r.left == m.left && r.top == m.top && r.right == m.right && r.bottom == m.bottom;
    }

    const int GWL_EXSTYLE = -20;
    const long WS_EX_TOOLWINDOW = 0x80, WS_EX_APPWINDOW = 0x40000;
    const int SM_XVIRTUALSCREEN = 76, SM_YVIRTUALSCREEN = 77;
    static readonly IntPtr HWND_BOTTOM = new IntPtr(1);
    const uint SWP_NOACTIVATE = 0x10;
    const uint MONITOR_DEFAULTTONEAREST = 2;

    [StructLayout(LayoutKind.Sequential)] struct RECT { public int left, top, right, bottom; }
    [StructLayout(LayoutKind.Sequential)] struct MONITORINFO { public int cbSize; public RECT rcMonitor, rcWork; public uint dwFlags; }

    delegate bool EnumWindowsProc(IntPtr hWnd, IntPtr lParam);
    [DllImport("user32.dll")] static extern bool EnumWindows(EnumWindowsProc proc, IntPtr lParam);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr hWnd, out uint pid);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr hWnd);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassName(IntPtr hWnd, StringBuilder name, int max);
    [DllImport("user32.dll")] static extern IntPtr GetWindowLongPtr(IntPtr hWnd, int index);
    [DllImport("user32.dll")] static extern IntPtr SetWindowLongPtr(IntPtr hWnd, int index, IntPtr value);
    [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr hWnd, out RECT rect);
    [DllImport("user32.dll")] static extern IntPtr MonitorFromWindow(IntPtr hWnd, uint flags);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern bool GetMonitorInfo(IntPtr monitor, ref MONITORINFO info);
    [DllImport("kernel32.dll")] static extern uint GetCurrentProcessId();
    [DllImport("user32.dll")] static extern int GetSystemMetrics(int index);
    [DllImport("user32.dll")] static extern bool SetWindowPos(IntPtr hWnd, IntPtr after, int x, int y, int w, int h, uint flags);

    [ComImport, Guid("56FDF344-FD6D-11d0-958A-006097C9A090")] class TaskbarList { }
    [ComImport, Guid("56FDF342-FD6D-11d0-958A-006097C9A090"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface ITaskbarList
    {
        void HrInit();
        void AddTab(IntPtr hWnd);
        void DeleteTab(IntPtr hWnd);
        void ActivateTab(IntPtr hWnd);
        void SetActiveAlt(IntPtr hWnd);
    }
#else
    public static void Keep() { }
#endif
}
