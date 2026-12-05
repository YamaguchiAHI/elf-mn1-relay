using System;
using SRD.Utils;
using UnityEngine;

// Connecting to the ELF-MN1 from an Android phone or handheld (the app's 「ELF-MN1 に接続」).
// The SDK tries once, as the app starts; on a phone that first try usually fails: the camera
// permission is still being asked, the USB permission dialog is not answered in time, or the
// display is plugged in after the app opened. The SDK then switches its manager off and does not
// try again, so the app only shows on the display as a plain mirrored picture. Connect switches the
// manager back on and asks the SDK to connect again (the app open now carries on with the device).
// Once the USB permission is granted (accepting Android's prompt when the display is plugged in),
// the SDK's own start connects by itself. Windows keeps the SDK's own start (no button there).
//
// Without re-plugging the cable (on the AYANEO Pocket DMG the display must be plugged in while the
// handheld is off for it to take power from the display, so it cannot be re-plugged later):
//  - once the display was lost, the SDK cannot connect again in the same run, so Connect restarts
//    the app (it connects as it starts); so does a second Connect after a failed one;
//  - the DMG sometimes brings the display up turned 270 degrees (a shrunk, double picture);
//    Watch (every frame from the PC screen) finds that and turns the app's own screen landscape and
//    back, which makes the system set the display's rotation again (it then comes back at 0).
public static class Mn1Connect
{
    /// <summary>The button belongs on this platform (Android / iOS).</summary>
    public static bool Needed => Application.platform == RuntimePlatform.Android || Application.platform == RuntimePlatform.IPhonePlayer;

    /// <summary>
    /// The AYANEO Pocket DMG (held landscape, buttons of its own, its own display quirks). Started
    /// with the intent extra mn1_phone (adb shell am start ... --ez mn1_phone true) it acts as any
    /// other phone, to try the phone layout on it.
    /// </summary>
    public static bool Dmg
    {
        get
        {
            if (_dmg == null) _dmg = SystemInfo.deviceModel.IndexOf("Pocket DMG", StringComparison.OrdinalIgnoreCase) >= 0 && !AskedForPhone();
            return _dmg.Value;
        }
    }
    static bool? _dmg;

    static bool AskedForPhone()
    {
#if UNITY_ANDROID && !UNITY_EDITOR
        try
        {
            using (var player = new AndroidJavaClass("com.unity3d.player.UnityPlayer"))
            using (var activity = player.GetStatic<AndroidJavaObject>("currentActivity"))
            using (var intent = activity.Call<AndroidJavaObject>("getIntent"))
            {
                return intent != null && intent.Call<bool>("getBooleanExtra", "mn1_phone", false);
            }
        }
        catch (Exception)
        {
        }
#endif
        return false;
    }

    public static bool Busy { get; private set; }

    public static bool Connected
    {
        get
        {
            var m = Mn1Host.Manager;
            return m != null && m.isActiveAndEnabled && m.IsConnectionActive;
        }
    }

    static string _note = "";

    /// <summary>What went wrong last (empty when nothing did).</summary>
    public static string Note
    {
        get
        {
            Hook();
            return _note;
        }
    }
    static bool _hooked, _lost, _failed;
    static float _nextWatch, _nextNudge;

    static void Hook()
    {
        if (_hooked) return;
        _hooked = true;
        SRDApplicationContext.AddSRDErrorOccurredEventListener(e =>
        {
            _note = e switch
            {
                SRDApplicationContext.SRDErrorType.ERROR_DEVICE_NOT_FOUND => "ELF-MN1 が映像の出力先に見つかりません。USB-C の接続を確認してください。",
                SRDApplicationContext.SRDErrorType.ERROR_NOT_ALLOW_USB_CONNECTION => "USB の接続が許可されていません。ELF-MN1 を接続したときに表示される確認で、このアプリを許可してください。",
                SRDApplicationContext.SRDErrorType.ERROR_NOT_ALLOW_CAMERA => "カメラの使用が許可されていません。Android の設定の「アプリ」で、このアプリにカメラを許可してください。",
                SRDApplicationContext.SRDErrorType.ERROR_DEVICE_LOST => "ELF-MN1 が外れました。「再起動して接続」で接続し直します。",
                SRDApplicationContext.SRDErrorType.ERROR_CONNECTION_LOST => "ELF-MN1 との接続が切れました。「再起動して接続」で接続し直します。",
                _ => e.ToString(),
            };
            if (e == SRDApplicationContext.SRDErrorType.ERROR_DEVICE_LOST || e == SRDApplicationContext.SRDErrorType.ERROR_CONNECTION_LOST) _lost = true;
            Debug.Log("[Mn1Connect] SDK error: " + e);
        });
    }

    public static async void Connect()
    {
        Hook();
        if (Busy || Connected) return;
        if (_lost || _failed)
        {
            RestartApp();
            return;
        }
        Busy = true;
        _note = "";
        var ok = false;
        try
        {
            var m = Mn1Host.Manager;
            if (!m.gameObject.activeSelf) m.gameObject.SetActive(true);
            if (!m.enabled) m.enabled = true;
            ok = await m.ConnectAsync() && m.IsConnectionActive;
        }
        catch (Exception e)
        {
            _note = "エラー：" + e.Message;
            Debug.LogException(e);
        }
        Busy = false;
        Debug.Log("[Mn1Connect] connect " + (ok ? "ok" : "failed " + _note));
        // No scene reload after connecting: reloading right after the display starts crashed the
        // render thread on the AYANEO Pocket DMG (Vulkan); the apps follow the manager by themselves.
        if (ok) _note = "";
        else
        {
            _failed = true;
            _note = "接続できませんでした。もう一度押すと、アプリを再起動して接続します。";
        }
    }

    /// <summary>The label for the PC screen's button.</summary>
    public static string ButtonLabel => Busy ? "接続中…" : (_lost || _failed) ? "再起動して接続" : "ELF-MN1 に接続";

    // The app started again from scratch (the SDK connects as it starts): a fresh task for the
    // launch activity, then this process ends.
    public static void RestartApp()
    {
        Debug.Log("[Mn1Connect] restarting the app to connect again");
#if UNITY_ANDROID && !UNITY_EDITOR
        try
        {
            using (var player = new AndroidJavaClass("com.unity3d.player.UnityPlayer"))
            using (var activity = player.GetStatic<AndroidJavaObject>("currentActivity"))
            using (var pm = activity.Call<AndroidJavaObject>("getPackageManager"))
            using (var launch = pm.Call<AndroidJavaObject>("getLaunchIntentForPackage", activity.Call<string>("getPackageName")))
            using (var component = launch.Call<AndroidJavaObject>("getComponent"))
            using (var intentClass = new AndroidJavaClass("android.content.Intent"))
            using (var restart = intentClass.CallStatic<AndroidJavaObject>("makeRestartActivityTask", component))
            using (var runtime = new AndroidJavaClass("java.lang.Runtime"))
            using (var rt = runtime.CallStatic<AndroidJavaObject>("getRuntime"))
            {
                activity.Call("startActivity", restart);
                rt.Call("exit", 0);
            }
        }
        catch (Exception e)
        {
            _note = "アプリを再起動できませんでした：" + e.Message;
            Debug.LogException(e);
        }
#endif
    }

    /// <summary>Called every frame by the PC screen on a phone: keeps the display unturned.</summary>
    public static void Watch(MonoBehaviour host)
    {
        if (!Needed || Time.unscaledTime < _nextWatch) return;
        _nextWatch = Time.unscaledTime + 2f;
        var rotation = DisplayRotation();
        if (rotation <= 0 || Time.unscaledTime < _nextNudge) return;
        _nextNudge = Time.unscaledTime + 10f;
        Debug.Log($"[Mn1Connect] the display came up turned (rotation {rotation}): asking for the rotation again");
        host.StartCoroutine(Nudge());
    }

    static System.Collections.IEnumerator Nudge()
    {
        Screen.orientation = ScreenOrientation.LandscapeLeft;
        yield return new WaitForSecondsRealtime(0.6f);
        Screen.orientation = ScreenOrientation.Portrait;
    }

    // The ELF-MN1's display rotation as Android has it (0..3), -1 where it is not found.
    static int DisplayRotation()
    {
#if UNITY_ANDROID && !UNITY_EDITOR
        try
        {
            using (var player = new AndroidJavaClass("com.unity3d.player.UnityPlayer"))
            using (var activity = player.GetStatic<AndroidJavaObject>("currentActivity"))
            using (var dm = activity.Call<AndroidJavaObject>("getSystemService", "display"))
            {
                foreach (var d in dm.Call<AndroidJavaObject[]>("getDisplays"))
                {
                    using (d)
                    {
                        if (d.Call<int>("getDisplayId") == 0) continue;
                        using (var info = d.Call<AndroidJavaObject>("getDeviceProductInfo"))
                        {
                            var name = info != null ? info.Call<string>("getName") : null;
                            if (name == "SR Display MN" || name == "ELF-MN1") return d.Call<int>("getRotation");
                        }
                    }
                }
            }
        }
        catch (Exception e)
        {
            Debug.LogWarning("[Mn1Connect] display rotation: " + e.Message);
        }
#endif
        return -1;
    }
}
