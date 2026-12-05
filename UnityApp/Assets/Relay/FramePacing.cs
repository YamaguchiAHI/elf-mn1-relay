using System;
using System.Diagnostics;
using System.Runtime.InteropServices;
using UnityEngine;
using Debug = UnityEngine.Debug;

// A steady 60 fps cap for MN1 Relay. Unity's own cap
// (targetFrameRate) sleeps between frames and overshoots: with the ELF-MN1 such apps ran at 45-55
// fps although each frame did far less than 16 ms of work. This waits instead for a deadline every
// 1/60 s (sleeping in 1 ms steps, then spinning the last moment); the next deadline follows from
// that one, so a late frame is made up by the next and the average stays 60. It also asks for a
// 1 ms timer for this process only and tells Windows 11 not to throttle it in the background (the
// browser window, not this one, usually has the focus); Windows drops both at exit.
[DefaultExecutionOrder(-32000)]
public class FramePacing : MonoBehaviour
{
#if UNITY_STANDALONE_WIN && !UNITY_EDITOR
    [DllImport("winmm.dll")] static extern uint timeBeginPeriod(uint ms);

    [StructLayout(LayoutKind.Sequential)]
    struct PowerThrottlingState { public uint Version, ControlMask, StateMask; }

    [DllImport("kernel32.dll")] static extern IntPtr GetCurrentProcess();
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool SetProcessInformation(IntPtr process, int infoClass, ref PowerThrottlingState info, int size);

    const int ProcessPowerThrottling = 4;
    const uint ExecutionSpeed = 0x1, IgnoreTimerResolution = 0x4;
#endif

    public const double Rate = 60.0;
    static FramePacing _instance;
    readonly Stopwatch _clock = Stopwatch.StartNew();
    double _deadline;

    /// <summary>Starts the 60 fps pacing (once per run; it stays across scene loads).</summary>
    public static void Apply()
    {
        if (_instance != null) return;
#if UNITY_STANDALONE_WIN && !UNITY_EDITOR
        try
        {
            timeBeginPeriod(1);
            var s = new PowerThrottlingState { Version = 1, ControlMask = ExecutionSpeed | IgnoreTimerResolution, StateMask = 0 };
            SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, ref s, Marshal.SizeOf<PowerThrottlingState>());
        }
        catch (Exception e)
        {
            Debug.Log("[FramePacing] timer setup not available: " + e.Message);
        }
        var go = new GameObject("Frame Pacing");
        DontDestroyOnLoad(go);
        _instance = go.AddComponent<FramePacing>();
        Debug.Log("[FramePacing] own 60 fps deadline pacing");
#endif
    }

    void Update()
    {
        // Unity's cap off while this one runs (an app may set it again in its Awake).
        if (Application.targetFrameRate != -1) Application.targetFrameRate = -1;
        if (QualitySettings.vSyncCount != 0) QualitySettings.vSyncCount = 0;
        var period = 1000.0 / Rate;
        var now = _clock.Elapsed.TotalMilliseconds;
        // First frame, or far behind after a real stall (a load): start afresh. Short slips (the SRD
        // now and then holds a frame 30-45 ms) are made up by the next frames not waiting at all;
        // starting afresh after each of those threw that time away (measured: 50 fps).
        if (_deadline <= 0.0 || now - _deadline > period * 8.0) _deadline = now;
        var waitFrom = now;
        while (true)
        {
            now = _clock.Elapsed.TotalMilliseconds;
            var left = _deadline - now;
            if (left <= 0.0) break;
            if (left > 2.0) System.Threading.Thread.Sleep(1);
            else System.Threading.Thread.SpinWait(200);
        }
        WaitMs = (float)(now - waitFrom);
        _deadline += period;
    }

    /// <summary>How long the last frame waited for its deadline (ms).</summary>
    public static float WaitMs { get; private set; }

    void OnDestroy()
    {
        if (_instance == this)
        {
            _instance = null;
            Application.targetFrameRate = 60;
        }
    }
}
