using System;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using SRD.Core;
using UnityEngine;

// MN1 Relay: shows on the ELF-MN1 the pages that a web browser on this Windows PC opened (Chrome and
// others), for sites made for the ELF-MN1. Only Sony's public Unity plugin and public platform APIs
// are used.
//  - The sites include mn1xr.js (from the MN1 Browser repository, elf-mn1-webxr-sample), which gives
//    them a WebXR API and talks to this app over a WebSocket on this PC's own address
//    (Plugins/x86_64/RelayWin.dll; source in Native/RelayWin). The app's own window on the PC's
//    screen (StreamingAssets/relay/relay.html) shows the state and asks the user before a site gets
//    the eyes; this Unity window is on the ELF-MN1.
//  - In a stereo session the browser's window that shows the page is captured
//    (Windows.Graphics.Capture), the page's canvas (both eyes side by side) is found in it, and every
//    frame this script lays the newest picture on quads exactly over the panel, seen only by one eye's
//    camera each (layers 30 / 31): the left half for the left eye, the right half for the right eye.
//    Outside a session the ELF-MN1 shows nothing.
//  - In a session it sends the page, every frame, where Sony's plugin tracks the eyes and where the
//    panel's corners are; outside one, every page connected gets only the panel.
// For development (-measure-lag) the page writes, in its canvas's top pixel rows, the number of the
// eye places it drew from; the lag is read back from there (frames from sending the places to
// having the picture).
public class RelayHost : MonoBehaviour
{
    const int LeftLayer = 30, RightLayer = 31;

    SRDManagerBase _manager;
    bool _running;                        // the relay's window and server run
    bool _hasPicture;
    Texture2D _tex;
    Material _mat;
    MeshFilter _left, _right;
    Camera _leftCam, _rightCam;
    int _seq, _frames;
    readonly int[] _sentFrame = new int[4096];
    bool _xr;
    int _picW, _picH;

    int _pictures, _picturesLastSecond, _framesLastSecond, _lagCount;
    float _secondStart, _pageFps, _unityFps, _lag, _lagSum;
    // Steadiness: the longest frame and the frames that ran long (over 1.5 frames at 60 fps).
    float _frameMax, _frameMaxShown;
    int _longFrames, _longFramesShown;
    int _arrivedLast, _copiedLast;                // window frames captured, pictures handed on
    float _capFps, _copyFps;

    static readonly bool _keepPreview = HasArg("-mn1-preview");   // for development: Sony's preview window stays
    // For development (-measure-lag): the page marks its canvas with the number of the eye places
    // it drew from, and the lag is read back from there. Otherwise the page draws no mark.
    static readonly bool _measureLag = HasArg("-measure-lag");

    void Start()
    {
        Application.targetFrameRate = 60;
        QualitySettings.vSyncCount = 0;
        FramePacing.Apply();   // its own 60 fps pacing (Unity's cap overshoots on Windows)
        _manager = Mn1Host.Manager;
        Mn1Host.Upright();
        var shots = CommandLine("-relay-shots");
        if (shots != null) StartCoroutine(Shots(shots));
        _mat = new Material(Shader.Find("Relay/Quad"));
        _left = MakeQuad("RelayLeft", LeftLayer);
        _right = MakeQuad("RelayRight", RightLayer);
#if UNITY_STANDALONE_WIN || UNITY_EDITOR_WIN
        var profile = Path.Combine(Application.persistentDataPath, "WebView2");
        _running = Win.Relay_Start(Application.streamingAssetsPath.Replace('/', '\\'), profile.Replace('/', '\\'), Debug.isDebugBuild);
        if (!_running) Debug.LogError("[Relay] MN1 Relay did not start (StreamingAssets/relay/relay.html missing?)");
#else
        Debug.LogError("[Relay] MN1 Relay runs on Windows only");
#endif
    }

    void OnApplicationQuit()
    {
#if UNITY_STANDALONE_WIN || UNITY_EDITOR_WIN
        if (_running) Win.Relay_Stop();
        _running = false;
#endif
    }

    void OnSession(string on)
    {
        _xr = on == "1";
        Debug.Log("[Relay] session " + (_xr ? "started" : "ended"));
    }

    MeshFilter MakeQuad(string name, int layer)
    {
        var go = new GameObject(name);
        go.layer = layer;
        var mf = go.AddComponent<MeshFilter>();
        var mesh = new Mesh();
        mesh.MarkDynamic();
        mesh.vertices = new Vector3[4];
        mesh.uv = new Vector2[4];
        mesh.triangles = new[] { 0, 1, 2, 0, 2, 3 };
        mf.sharedMesh = mesh;
        var mr = go.AddComponent<MeshRenderer>();
        mr.sharedMaterial = _mat;
        mr.shadowCastingMode = UnityEngine.Rendering.ShadowCastingMode.Off;
        mr.receiveShadows = false;
        return mf;
    }

    bool Corners(out Vector3 lb, out Vector3 rb, out Vector3 ru, out Vector3 lu)
    {
        lb = rb = ru = lu = Vector3.zero;
        var e = _manager != null ? _manager.DisplayEdges : null;
        if (e == null || e.LeftBottom == null) return false;
        lb = e.LeftBottom.position;
        rb = e.RightBottom.position;
        ru = e.RightUp.position;
        lu = e.LeftUp.position;
        return (rb - lb).sqrMagnitude > 0;
    }

    void FindEyeCameras()
    {
        if (_leftCam != null && _rightCam != null) return;
        foreach (var cam in Camera.allCameras)
        {
            if (cam.name.StartsWith("LeftEyeCamera")) _leftCam = cam;
            else if (cam.name.StartsWith("RightEyeCamera")) _rightCam = cam;
        }
    }

    void LateUpdate()
    {
        _frames++;
        var dt = Time.unscaledDeltaTime;
        if (dt > _frameMax) _frameMax = dt;
        if (dt > 1.5f / 60f) _longFrames++;
        Poll();
        Measure();
        if (_running) TakePicture();
        if (!_running || !Corners(out var lb, out var rb, out var ru, out var lu)) return;
        FindEyeCameras();
        if (_leftCam != null && _rightCam != null)
        {
            _leftCam.cullingMask = (_leftCam.cullingMask | (1 << LeftLayer)) & ~(1 << RightLayer);
            _rightCam.cullingMask = (_rightCam.cullingMask | (1 << RightLayer)) & ~(1 << LeftLayer);
            // The eyes only in a session; outside one, now and then, the panel (for MN1.panel).
            if (_xr) SendPose(lb, rb, lu);
            else if (_frames % 15 == 0) Send($"{{\"t\":\"panel\",\"lb\":{V(lb)},\"rb\":{V(rb)},\"lu\":{V(lu)}}}", true);
        }
        PlaceQuads(lb, rb, ru, lu);
    }

    // A JSON message for the page in the session, or (all) for every page.
    void Send(string json, bool all)
    {
#if UNITY_STANDALONE_WIN || UNITY_EDITOR_WIN
        if (_running) Win.Relay_Send(json, all);
#endif
    }

    void Measure()
    {
        if (Time.unscaledTime - _secondStart < 1f) return;
        var dt = Time.unscaledTime - _secondStart;
        _pageFps = (_pictures - _picturesLastSecond) / dt;
        _unityFps = (_frames - _framesLastSecond) / dt;
        _picturesLastSecond = _pictures;
        _framesLastSecond = _frames;
        _secondStart = Time.unscaledTime;
        _lag = _lagCount > 0 ? _lagSum / _lagCount : 0;
        _lagSum = 0;
        _lagCount = 0;
        _frameMaxShown = _frameMax;
        _longFramesShown = _longFrames;
        _frameMax = 0;
        _longFrames = 0;
#if UNITY_STANDALONE_WIN || UNITY_EDITOR_WIN
        if (_running)
        {
            Win.Relay_Stats(out var arrived, out var copied);
            _capFps = (arrived - _arrivedLast) / dt;
            _copyFps = (copied - _copiedLast) / dt;
            _arrivedLast = arrived;
            _copiedLast = copied;
        }
#endif
        var mode = _xr ? $"立体 {_picW}x{_picH}" : "待機中";
        var state = Mn1Connect.Busy ? 1 : Mn1Connect.Connected ? 2 : 0;
        var title = state == 1 ? "ELF-MN1 に接続しています…" : state == 2 ? "ELF-MN1 に接続しています" : "ELF-MN1 は接続されていません";
        var note = state == 2 ? "" : Mn1Connect.Note;
        var stats = $"{mode}　ページ {_pageFps:0} fps　Unity {_unityFps:0} fps（最長 {_frameMaxShown * 1000:0} ms）" + (_xr && _measureLag ? $"　遅れ {_lag:0.0} フレーム" : "");
#if UNITY_STANDALONE_WIN || UNITY_EDITOR_WIN
        // (no connect button: the SDK connects as the app starts)
        if (_running) Win.Relay_Status($"{{\"t\":\"mn1\",\"state\":{state},\"title\":{J(title)},\"note\":{J(_note ?? note)},\"stats\":{J(stats)}}}");
#endif
        Debug.Log($"[Relay] unity {_unityFps:0.0} fps (longest {_frameMaxShown * 1000:0} ms, {_longFramesShown} long), pictures {_pageFps:0.0} fps" +
                  $" (captured {_capFps:0.0}, handed on {_copyFps:0.0}), {mode}, lag {_lag:0.0} frames, connected {Mn1Connect.Connected}");
    }

    static string J(string s)
    {
        var b = new StringBuilder("\"");
        foreach (var c in s ?? "")
        {
            if (c == '"' || c == '\\') b.Append('\\').Append(c);
            else if (c < 0x20) b.Append($"\\u{(int)c:x4}");
            else b.Append(c);
        }
        return b.Append('"').ToString();
    }

    // Unity is left-handed (z forward); the page is right-handed (WebGL): z is turned around.
    static string V(Vector3 v) => FormattableString.Invariant($"[{v.x:0.######},{v.y:0.######},{-v.z:0.######}]");

    void SendPose(Vector3 lb, Vector3 rb, Vector3 lu)
    {
        _seq = (_seq + 1) & 0xFFFFFF;
        _sentFrame[_seq & 4095] = _frames;
        var l = _leftCam.transform.position;
        var r = _rightCam.transform.position;
        Send($"{{\"t\":\"pose\",\"seq\":{_seq},\"l\":{V(l)},\"r\":{V(r)},\"lb\":{V(lb)},\"rb\":{V(rb)},\"lu\":{V(lu)}" + (_measureLag ? ",\"lag\":1}" : "}"), false);
    }

    // shownFrame: the frame that took the picture carrying the mark seq.
    void CountLag(int seq, int shownFrame)
    {
        if (seq == 0 || seq > _seq) return;
        var lag = shownFrame - _sentFrame[seq & 4095];
        if (lag < 0 || lag > 120) return;
        _lagSum += lag;
        _lagCount++;
    }

    readonly byte[] _pollBuffer = new byte[1024];
    IntPtr _view;
    int _shownFrames = -1;
    int _events;                                     // render events sent to the plugin
    readonly int[] _eventFrame = new int[4096];      // the frame that sent each
    string _note;

    void Poll()
    {
#if UNITY_STANDALONE_WIN || UNITY_EDITOR_WIN
        if (!_running) return;
        var buffer = _pollBuffer;
        for (var n = Win.Relay_Poll(buffer, buffer.Length); n > 0; n = Win.Relay_Poll(buffer, buffer.Length))
        {
            var e = Encoding.UTF8.GetString(buffer, 0, n).Split('\t');
            switch (e[0])
            {
                case "session":
                    OnSession(e.Length > 1 ? e[1] : "0");
                    break;
                case "error":
                    _note = e.Length > 1 ? e[1] : null;
                    Debug.LogError("[Relay] " + _note);
                    break;
                case "quit":
                    Debug.Log("[Relay] the relay's window was closed");
#if UNITY_EDITOR
                    UnityEditor.EditorApplication.isPlaying = false;
#else
                    Application.Quit();
#endif
                    break;
            }
        }
        // The page's picture is copied into the texture on the render thread, before this frame draws.
        _events++;
        _eventFrame[_events & 4095] = _frames;
        GL.IssuePluginEvent(Win.Relay_RenderEvent(), 0);
#endif
    }

    void TakePicture()
    {
#if UNITY_STANDALONE_WIN || UNITY_EDITOR_WIN
        var view = Win.Relay_Picture(out var w, out var h, out var frames);
        // (none outside a session, or before the canvas is found)
        _hasPicture = view != IntPtr.Zero && w > 0 && h > 0;
        if (!_hasPicture) return;
        if (_tex == null || _tex.width != w || _tex.height != h)
        {
            if (_tex != null) Destroy(_tex);
            _tex = Texture2D.CreateExternalTexture(w, h, TextureFormat.BGRA32, true, false, view);
            _tex.wrapMode = TextureWrapMode.Clamp;
            _tex.filterMode = FilterMode.Trilinear;
            _tex.anisoLevel = 4;
            _mat.mainTexture = _tex;
            _view = view;
            Debug.Log($"[Relay] picture {w}x{h}");
        }
        else if (view != _view)
        {
            _tex.UpdateExternalTexture(view);
            _view = view;
        }
        _picW = w;
        _picH = h;
        if (frames != _shownFrames)
        {
            _shownFrames = frames;
            _pictures++;
        }
        if (!_measureLag) return;
        var seq = Win.Relay_Mark(out var ev);
        if (seq != 0 && _events - ev < 4096) CountLag(seq, _eventFrame[ev & 4095]);
#endif
    }

#if UNITY_STANDALONE_WIN || UNITY_EDITOR_WIN
    static class Win
    {
        const string Dll = "RelayWin";
        [DllImport(Dll)] [return: MarshalAs(UnmanagedType.I1)]
        public static extern bool Relay_Start([MarshalAs(UnmanagedType.LPUTF8Str)] string webRoot, [MarshalAs(UnmanagedType.LPUTF8Str)] string userData, [MarshalAs(UnmanagedType.I1)] bool devtools);
        [DllImport(Dll)] public static extern void Relay_Stop();
        [DllImport(Dll)] public static extern void Relay_Send([MarshalAs(UnmanagedType.LPUTF8Str)] string json, [MarshalAs(UnmanagedType.I1)] bool all);
        [DllImport(Dll)] public static extern void Relay_Status([MarshalAs(UnmanagedType.LPUTF8Str)] string json);
        [DllImport(Dll)] public static extern int Relay_Poll(byte[] buffer, int size);
        [DllImport(Dll)] public static extern IntPtr Relay_RenderEvent();
        [DllImport(Dll)] public static extern IntPtr Relay_Picture(out int w, out int h, out int frames);
        [DllImport(Dll)] public static extern int Relay_Mark(out int ev);
        [DllImport(Dll)] public static extern void Relay_Stats(out int arrived, out int copied);
    }
#endif

    void PlaceQuads(Vector3 lb, Vector3 rb, Vector3 ru, Vector3 lu)
    {
        var show = _tex != null && _hasPicture;
        _left.GetComponent<MeshRenderer>().enabled = show;
        _right.GetComponent<MeshRenderer>().enabled = show;
        if (show)
        {
            // Rows arrive from the top, so v = 0 is the picture's top edge. The top rows carry the
            // page's mark (for the lag): left out, with a pixel or two to spare, not to blink there.
            var skip = Mathf.Min(6f / Mathf.Max(_picH, 1), 0.1f);
            Set(_left.sharedMesh, lb, rb, ru, lu, 0f, 0.5f, skip);
            Set(_right.sharedMesh, lb, rb, ru, lu, 0.5f, 1f, skip);
        }
        _lastLb = lb; _lastRb = rb; _lastLu = lu;
    }

    readonly Vector3[] _verts = new Vector3[4];
    readonly Vector2[] _uvs = new Vector2[4];
    readonly System.Collections.Generic.Dictionary<Mesh, Vector4> _quadKey = new System.Collections.Generic.Dictionary<Mesh, Vector4>();
    Vector3 _lastLb, _lastRb, _lastLu;

    // The quads change only when the panel or the picture's shape does: then they are set again
    // (no new arrays every frame).
    void Set(Mesh mesh, Vector3 lb, Vector3 rb, Vector3 ru, Vector3 lu, float u0, float u1, float vTop = 0, float vBottom = 1)
    {
        var key = new Vector4(u0, u1, vTop, vBottom);
        if (lb == _lastLb && rb == _lastRb && lu == _lastLu && _quadKey.TryGetValue(mesh, out var had) && had == key) return;
        _quadKey[mesh] = key;
        _verts[0] = lb; _verts[1] = lu; _verts[2] = ru; _verts[3] = rb;
        _uvs[0] = new Vector2(u0, vBottom); _uvs[1] = new Vector2(u0, vTop); _uvs[2] = new Vector2(u1, vTop); _uvs[3] = new Vector2(u1, vBottom);
        mesh.SetVertices(_verts);
        mesh.SetUVs(0, _uvs);
        mesh.RecalculateBounds();
    }

    static bool HasArg(string name) => Array.IndexOf(Environment.GetCommandLineArgs(), name) >= 0;

    static string CommandLine(string name)
    {
        var args = Environment.GetCommandLineArgs();
        for (var i = 0; i + 1 < args.Length; i++) if (args[i] == name) return args[i + 1];
        return null;
    }

    // For development (-relay-shots <folder>): every 2 s, what the eye cameras draw for the
    // ELF-MN1 (left.png, right.png) and the page's picture as Unity has it (picture.png).
    System.Collections.IEnumerator Shots(string dir)
    {
        Directory.CreateDirectory(dir);
        while (true)
        {
            yield return new WaitForSecondsRealtime(2);
            yield return new WaitForEndOfFrame();
            if (_leftCam != null && _leftCam.targetTexture != null) Save(_leftCam.targetTexture, Path.Combine(dir, "left.png"));
            if (_rightCam != null && _rightCam.targetTexture != null) Save(_rightCam.targetTexture, Path.Combine(dir, "right.png"));
            if (_tex != null && _hasPicture) Save(_tex, Path.Combine(dir, "picture.png"), true);
        }
    }

    // topFirst: the texture's rows start at the top (the page's picture).
    static void Save(Texture tex, string path, bool topFirst = false)
    {
        var rt = RenderTexture.GetTemporary(tex.width, tex.height, 0, RenderTextureFormat.ARGB32, RenderTextureReadWrite.sRGB);
        if (topFirst) Graphics.Blit(tex, rt, new Vector2(1, -1), new Vector2(0, 1));
        else Graphics.Blit(tex, rt);
        var was = RenderTexture.active;
        RenderTexture.active = rt;
        var pic = new Texture2D(rt.width, rt.height, TextureFormat.RGBA32, false);
        pic.ReadPixels(new Rect(0, 0, rt.width, rt.height), 0, 0);
        pic.Apply(false);
        RenderTexture.active = was;
        RenderTexture.ReleaseTemporary(rt);
        File.WriteAllBytes(path, pic.EncodeToPNG());
        Destroy(pic);
    }

    void Update()
    {
        Mn1Connect.Watch(this);
        ApplyBrightness();
        if (_running && !_keepPreview) OneWindow.Keep();   // the relay's window is the only one on the PC
    }

    // For development: started with -mn1-brightness 0, the ELF-MN1's backlight is set to that level
    // once it is connected (Sony's public PortraitSRDManager API). The level it had is logged, to put
    // it back.
    int _brightness = -2;
    void ApplyBrightness()
    {
        if (_brightness == -2) _brightness = int.TryParse(CommandLine("-mn1-brightness"), out var b) ? b : -1;
        if (_brightness < 0 || !Mn1Connect.Connected) return;
        if (_manager is PortraitSRDManager m)
        {
            var had = m.GetDisplayBrightness(out var before);
            var set = m.SetDisplayBrightness((uint)_brightness);
            var now = m.GetDisplayBrightness(out var after);
            Debug.Log($"[Relay] ELF-MN1 brightness: was {(had ? before.ToString() : "?")}, set {_brightness} {(set ? "ok" : "failed")}, now {(now ? after.ToString() : "?")}");
        }
        _brightness = -1;
    }
}
