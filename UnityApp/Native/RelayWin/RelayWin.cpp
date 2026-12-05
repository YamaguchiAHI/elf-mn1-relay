// RelayWin: MN1 Relay's Windows side, as a Unity native plugin.
//
//  - A window of its own on the PC's screen (the Unity window is on the ELF-MN1) with one WebView2
//    control that shows the app's own page, relay/relay.html: the ELF-MN1's state, the sites
//    connected, the session, and the question before a site gets the viewer's eyes.
//  - Pages in an ordinary browser that include mn1xr.js (from the MN1 Browser repository) talk to it
//    over a WebSocket on this PC's own address (127.0.0.1:48761).
//  - In a session the browser's window that shows the page is captured with
//    Windows.Graphics.Capture on a D3D11 device of the plugin's own, on Unity's GPU. The canvas is
//    found in the captured window by a pattern the page draws; as each frame arrives the canvas
//    (both eyes side by side) is copied into one of three textures shared with Unity's device, and
//    on Unity's render thread the newest is copied into the texture Unity shows on the panel.
//    Capture never uses Unity's device, so it never holds up Unity's frames.
//
// Unity talks to it through the Relay_* functions below (RelayHost.cs).

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <shellapi.h>
#include <dwmapi.h>
#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <wrl.h>
#include <wincrypt.h>

#include <atomic>
#include <cstdio>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>

#include "WebView2.h"
#include "WebView2EnvironmentOptions.h"
#include "IUnityInterface.h"
#include "IUnityGraphics.h"
#include "IUnityGraphicsD3D11.h"

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "crypt32.lib")
#pragma comment(lib, "windowsapp.lib")
#pragma comment(lib, "WebView2LoaderStatic.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "ws2_32.lib")

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;
namespace wgc = winrt::Windows::Graphics::Capture;
namespace wgd = winrt::Windows::Graphics::DirectX;

static const wchar_t* kAppHost = L"appassets.mn1relay.example";
static const std::wstring kAppOrigin = L"https://appassets.mn1relay.example";
static const UINT WM_RUN = WM_APP + 1;

// ---- small helpers ------------------------------------------------------------------------

static std::wstring Widen(const char* s)
{
    if (!s) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s, -1, &w[0], n);
    return w;
}

static std::string Narrow(const std::wstring& w)
{
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

static std::wstring JsonString(const std::wstring& s)
{
    std::wstring o = L"\"";
    for (wchar_t c : s)
    {
        switch (c)
        {
        case L'"': o += L"\\\""; break;
        case L'\\': o += L"\\\\"; break;
        case L'\n': o += L"\\n"; break;
        case L'\r': o += L"\\r"; break;
        case L'\t': o += L"\\t"; break;
        default:
            if (c < 0x20 || c == 0x2028 || c == 0x2029) { wchar_t b[8]; swprintf(b, 8, L"\\u%04x", (unsigned)c); o += b; }
            else o += c;
        }
    }
    return o + L"\"";
}

static std::vector<std::wstring> Split(const std::wstring& s, wchar_t sep)
{
    std::vector<std::wstring> parts;
    size_t start = 0;
    for (;;)
    {
        size_t at = s.find(sep, start);
        parts.push_back(s.substr(start, at == std::wstring::npos ? std::wstring::npos : at - start));
        if (at == std::wstring::npos) break;
        start = at + 1;
    }
    return parts;
}

static std::wstring Lower(std::wstring s)
{
    for (auto& c : s) c = (wchar_t)towlower(c);
    return s;
}

static std::wstring Scheme(const std::wstring& url)
{
    size_t c = url.find(L':');
    return c == std::wstring::npos ? L"" : Lower(url.substr(0, c));
}

// scheme://host[:port] of an http(s) address; empty for anything else.
static std::wstring OriginOf(const std::wstring& url)
{
    std::wstring s = Scheme(url);
    if (s != L"http" && s != L"https") return L"";
    size_t start = url.find(L"//");
    if (start == std::wstring::npos) return L"";
    start += 2;
    size_t end = url.find_first_of(L"/?#", start);
    std::wstring authority = url.substr(start, end == std::wstring::npos ? std::wstring::npos : end - start);
    size_t at = authority.rfind(L'@');
    if (at != std::wstring::npos) authority = authority.substr(at + 1);
    return s + L"://" + Lower(authority);
}

static bool IsApp(const std::wstring& url) { return OriginOf(url) == kAppOrigin; }

static std::wstring ReadFileText(const std::wstring& path)
{
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return L"";
    LARGE_INTEGER size{};
    GetFileSizeEx(f, &size);
    std::string bytes((size_t)size.QuadPart, '\0');
    DWORD got = 0;
    if (size.QuadPart > 0) ReadFile(f, &bytes[0], (DWORD)size.QuadPart, &got, nullptr);
    CloseHandle(f);
    if (bytes.size() >= 3 && (unsigned char)bytes[0] == 0xEF) bytes = bytes.substr(3);
    return Widen(bytes.c_str());
}

static void Log(const std::wstring& s)
{
    OutputDebugStringW((L"[RelayWin] " + s + L"\n").c_str());
}

// ---- state ----------------------------------------------------------------------------------

struct Crop { int x = 0, y = 0, w = 0, h = 0; };

static IUnityInterfaces* s_unity;
static ID3D11Device* s_device;

static std::thread s_thread;
static HWND s_hwnd;
static std::atomic<bool> s_running{false};
static std::mutex s_runLock;
static std::deque<std::function<void()>> s_runQueue;

static std::mutex s_eventLock;
static std::deque<std::string> s_events;

static std::wstring s_webRoot, s_userData;
static bool s_devtools;

// The relay's window: one WebView2 control with relay.html, the whole window.
static ComPtr<ICoreWebView2Environment> s_env;
static ComPtr<ICoreWebView2Controller> s_viewCtl;
static ComPtr<ICoreWebView2> s_view;

// The stereo session: the site that asked, whether it was allowed, whether the canvas is laid out.
static std::wstring s_sessionOrigin;
static bool s_asking, s_granted, s_inSession;

// Capture.
static std::mutex s_frameLock;
static wgc::GraphicsCaptureItem s_item{nullptr};
static wgc::Direct3D11CaptureFramePool s_pool{nullptr};
static wgc::GraphicsCaptureSession s_session{nullptr};
static winrt::Windows::Graphics::SizeInt32 s_poolSize{};
static std::atomic<int> s_frameCount{0};
static Crop s_crop;             // where the canvas is in the captured window (window pixels); none: w = 0

// The capture device (on Unity's adapter) and the three textures it shares with Unity's device.
// A slot's keyed mutex: key 0 = the capture side may write it, key 1 = a picture for Unity.
static ID3D11Device* s_capDevice;
static ID3D11DeviceContext* s_capCtx;
static std::mutex s_capLock;                   // one frame at a time on the capture side
struct Slot
{
    ID3D11Texture2D* tex = nullptr;            // capture device
    IDXGIKeyedMutex* km = nullptr;
    HANDLE handle = nullptr;                   // its shared handle
    UINT w = 0, h = 0;                         // its size (the window's, so any crop fits at 0,0)
    int gen = 0;                               // a new texture, a new generation
    int cw = 0, ch = 0, frame = 0, seq = 0;    // what it holds: the crop's size, frame number, mark
    ID3D11Texture2D* utex = nullptr;           // Unity's device: the same texture, opened there
    IDXGIKeyedMutex* ukm = nullptr;
    int ugen = -1;
};
static Slot s_slots[3];
static std::mutex s_slotLock;                  // slot metadata and s_newest
static int s_newest = -1, s_lastWritten = -1;
static ID3D11Texture2D* s_markStage;           // capture device: the canvas's top-left corner
static ID3D11Texture2D* s_locStage;            // capture device: a whole frame, to search
static UINT s_locStageW, s_locStageH;
static std::atomic<int> s_arrived{0}, s_copied{0};   // frames the capture gave, pictures handed on

// Unity's texture: written on the render thread.
static ID3D11Texture2D* s_out;
static ID3D11ShaderResourceView* s_outSrv;
static int s_outW, s_outH, s_shownFrame = -1;
static std::vector<IUnknown*> s_retired;      // old views Unity may still hold for a frame or two
static int s_renderEvents;      // render events so far (Unity sends one a frame)
static std::mutex s_markLock;
static int s_seq, s_seqEvent;   // the newest mark read, and the render event that copied its picture

// The pages connected over the WebSocket.
struct Client
{
    int id = 0;
    SOCKET s = INVALID_SOCKET;
    std::wstring origin;
    std::mutex sendLock;
};
static const int kRelayPort = 48761;
static const int kLocate = 0x5AC3A5;            // mn1xr.js's pattern while the canvas is looked for
static const UINT_PTR kFindTimer = 1, kLocateTimer = 2;
static std::mutex s_clientsLock;
static std::vector<std::shared_ptr<Client>> s_clients;
static std::string s_lastPanel;                 // the newest panel message, for pages that connect later
static SOCKET s_listen = INVALID_SOCKET;
static std::thread s_acceptThread;
static std::atomic<int> s_nextClient{0};
static int s_sessionClient;                     // the page that asked for or has the session
static std::atomic<int> s_poseClient{0};        // the page allowed to get the eyes
static std::wstring s_word;                     // in the page's window title until the window is found
static HWND s_target;                           // the browser's window that shows the page
static int s_findTries;
static std::atomic<bool> s_locating{false};     // looking for the canvas in the captured window
static int s_locW, s_locH;                      // the canvas's size, as the page gave it
static std::atomic<bool> s_locRestart{false};

static void StartCapture(HWND target);
static void StopCapture();
static void OnCaptured(ID3D11Texture2D* src);
static void SendJson(int id, const std::string& json);
static void ClientList();

// ---- running things on the window's thread ----------------------------------------------------

static void Run(std::function<void()> f)
{
    {
        std::lock_guard<std::mutex> g(s_runLock);
        s_runQueue.push_back(std::move(f));
    }
    if (s_hwnd) PostMessageW(s_hwnd, WM_RUN, 0, 0);
}

static void Event(const std::string& e)
{
    std::lock_guard<std::mutex> g(s_eventLock);
    s_events.push_back(e);
}

// To relay.html: a JSON object.
static void ToWindow(const std::wstring& json)
{
    if (s_view) s_view->PostWebMessageAsJson(json.c_str());
}

// To the page that asked for or has the session: granted, denied, stop.
static void ToSession(const std::wstring& t)
{
    if (s_sessionClient) SendJson(s_sessionClient, "{\"t\":\"" + Narrow(t) + "\"}");
}

static void Layout()
{
    if (!s_hwnd || !s_viewCtl) return;
    RECT all{};
    GetClientRect(s_hwnd, &all);
    s_viewCtl->put_Bounds(all);
}

// ---- the stereo session -----------------------------------------------------------------------

static void EndSession(bool tellPage)
{
    if (tellPage && s_granted) ToSession(L"stop");
    else if (tellPage && s_asking) ToSession(L"denied");
    bool was = s_inSession;
    s_asking = s_granted = s_inSession = false;
    s_sessionOrigin.clear();
    s_sessionClient = 0;
    s_poseClient = 0;
    s_locating = false;
    if (s_hwnd) { KillTimer(s_hwnd, kFindTimer); KillTimer(s_hwnd, kLocateTimer); }
    if (s_target) { StopCapture(); s_target = nullptr; }
    {
        std::lock_guard<std::mutex> g(s_frameLock);
        s_crop = Crop();
    }
    ToWindow(L"{\"t\":\"session\",\"on\":false}");
    ClientList();
    if (was) Event("session\t0");
}

// Messages from relay.html: fields separated by tabs.
static void OnWindow(const std::wstring& text)
{
    auto m = Split(text, L'\t');
    const std::wstring& c = m[0];
    auto arg = [&](size_t i) { return i < m.size() ? m[i] : std::wstring(); };
    if (c == L"stereo")
    {
        if (!s_asking || arg(2) != s_sessionOrigin) return;
        s_asking = false;
        if (arg(1) == L"allow")
        {
            s_granted = true;
            s_poseClient = s_sessionClient;
            ToSession(L"granted");
        }
        else
        {
            s_sessionOrigin.clear();
            ToSession(L"denied");
            s_sessionClient = 0;
        }
        ClientList();
    }
    else if (c == L"endsession") EndSession(true);
}

static void SetUpView()
{
    ComPtr<ICoreWebView2Settings> st;
    s_view->get_Settings(&st);
    st->put_AreDevToolsEnabled(s_devtools);
    st->put_AreDefaultContextMenusEnabled(s_devtools);
    st->put_IsZoomControlEnabled(FALSE);
    st->put_IsStatusBarEnabled(FALSE);
    st->put_AreHostObjectsAllowed(FALSE);
    ComPtr<ICoreWebView2Settings3> st3;
    if (SUCCEEDED(st.As(&st3))) st3->put_AreBrowserAcceleratorKeysEnabled(FALSE);
    ComPtr<ICoreWebView2_3> w3;
    if (SUCCEEDED(s_view.As(&w3))) w3->SetVirtualHostNameToFolderMapping(kAppHost, s_webRoot.c_str(), COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_DENY_CORS);
    ComPtr<ICoreWebView2Controller2> c2;
    if (SUCCEEDED(s_viewCtl.As(&c2))) c2->put_DefaultBackgroundColor({255, 32, 33, 36});

    // The window loads nothing but the app's own page, opens no other windows and gets no
    // permissions (camera, microphone and the like).
    s_view->add_NavigationStarting(Callback<ICoreWebView2NavigationStartingEventHandler>(
        [](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* a) -> HRESULT {
            LPWSTR u = nullptr;
            a->get_Uri(&u);
            if (!u || !IsApp(u)) a->put_Cancel(TRUE);
            CoTaskMemFree(u);
            return S_OK;
        }).Get(), nullptr);
    s_view->add_NewWindowRequested(Callback<ICoreWebView2NewWindowRequestedEventHandler>(
        [](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* a) -> HRESULT { a->put_Handled(TRUE); return S_OK; }).Get(), nullptr);
    s_view->add_PermissionRequested(Callback<ICoreWebView2PermissionRequestedEventHandler>(
        [](ICoreWebView2*, ICoreWebView2PermissionRequestedEventArgs* a) -> HRESULT {
            a->put_State(COREWEBVIEW2_PERMISSION_STATE_DENY);
            return S_OK;
        }).Get(), nullptr);
    s_view->add_WebMessageReceived(Callback<ICoreWebView2WebMessageReceivedEventHandler>(
        [](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* a) -> HRESULT {
            LPWSTR src = nullptr, msg = nullptr;
            a->get_Source(&src);
            bool app = src && IsApp(src);
            CoTaskMemFree(src);
            if (app && SUCCEEDED(a->TryGetWebMessageAsString(&msg)) && msg) OnWindow(msg);
            CoTaskMemFree(msg);
            return S_OK;
        }).Get(), nullptr);
    s_view->Navigate((kAppOrigin + L"/relay/relay.html" + (s_devtools ? L"?dev=1" : L"")).c_str());
}

static void MakeWebView()
{
    auto options = Microsoft::WRL::Make<CoreWebView2EnvironmentOptions>();
    options->put_AllowSingleSignOnUsingOSPrimaryAccount(FALSE);
    HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(nullptr, s_userData.c_str(), options.Get(),
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>([](HRESULT hr, ICoreWebView2Environment* env) -> HRESULT {
            if (FAILED(hr) || !env)
            {
                Log(L"no WebView2 environment");
                Event("error\tWebView2 Runtime が見つかりません。Microsoft Edge WebView2 ランタイムをインストールしてください。");
                return S_OK;
            }
            s_env = env;
            env->CreateCoreWebView2Controller(s_hwnd, Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                [](HRESULT hr, ICoreWebView2Controller* ctl) -> HRESULT {
                    if (FAILED(hr) || !ctl) return S_OK;
                    s_viewCtl = ctl;
                    ctl->get_CoreWebView2(&s_view);
                    SetUpView();
                    Layout();
                    return S_OK;
                }).Get());
            return S_OK;
        }).Get());
    if (FAILED(hr)) Event("error\tWebView2 を起動できませんでした。");
}

// ---- capture ---------------------------------------------------------------------------------------

// The capture's own device, on the GPU Unity renders with (textures are shared only on one GPU).
static bool MakeCaptureDevice()
{
    if (s_capDevice) return true;
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    if (!s_device || FAILED(s_device->QueryInterface(IID_PPV_ARGS(&dxgi))) || FAILED(dxgi->GetAdapter(&adapter))) return false;
    D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    if (FAILED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                 levels, 2, D3D11_SDK_VERSION, &s_capDevice, nullptr, &s_capCtx))) return false;
    // Windows.Graphics.Capture uses it from its own threads too.
    ComPtr<ID3D10Multithread> mt;
    if (SUCCEEDED(s_capDevice->QueryInterface(IID_PPV_ARGS(&mt)))) mt->SetMultithreadProtected(TRUE);
    return true;
}

static void StartCapture(HWND target)
{
    try
    {
        ComPtr<IDXGIDevice> dxgi;
        if (!MakeCaptureDevice() || FAILED(s_capDevice->QueryInterface(IID_PPV_ARGS(&dxgi)))) return;
        winrt::com_ptr<::IInspectable> inspectable;
        if (FAILED(CreateDirect3D11DeviceFromDXGIDevice(dxgi.Get(), inspectable.put()))) return;
        auto device = inspectable.as<wgd::Direct3D11::IDirect3DDevice>();
        auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
        wgc::GraphicsCaptureItem item{nullptr};
        winrt::check_hresult(interop->CreateForWindow(target, winrt::guid_of<wgc::GraphicsCaptureItem>(), winrt::put_abi(item)));
        auto size = item.Size();
        auto pool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(device, wgd::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, size);
        pool.FrameArrived([device](wgc::Direct3D11CaptureFramePool const& p, winrt::Windows::Foundation::IInspectable const&) {
            auto frame = p.TryGetNextFrame();
            if (!frame) return;
            s_arrived++;
            auto size = frame.ContentSize();
            {
                ComPtr<ID3D11Texture2D> src;
                auto access = frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
                access->GetInterface(IID_PPV_ARGS(&src));
                if (src) OnCaptured(src.Get());
            }
            frame.Close();   // back to the pool at once: the picture is copied
            std::lock_guard<std::mutex> g(s_frameLock);
            if (size.Width != s_poolSize.Width || size.Height != s_poolSize.Height)
            {
                s_poolSize = size;
                p.Recreate(device, wgd::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, size);
            }
        });
        auto session = pool.CreateCaptureSession(item);
        try { session.IsCursorCaptureEnabled(false); } catch (...) {}
        try { session.IsBorderRequired(false); } catch (...) {}
        session.StartCapture();
        std::lock_guard<std::mutex> g(s_frameLock);
        s_item = item;
        s_pool = pool;
        s_session = session;
        s_poolSize = size;
    }
    catch (winrt::hresult_error const& e)
    {
        Log(L"capture failed: " + std::wstring(e.message().c_str()));
        Event("error\tウィンドウの画像を取得できませんでした。");
    }
}

static void StopCapture()
{
    std::lock_guard<std::mutex> g(s_frameLock);
    if (s_session) { s_session.Close(); s_session = nullptr; }
    if (s_pool) { s_pool.Close(); s_pool = nullptr; }
    s_item = nullptr;
}

// ---- pages in an ordinary browser, over a WebSocket --------------------------------------------
//
// A page connects to ws://127.0.0.1:48761 (only pages of web sites, whose Origin the browser sets;
// the Host must be this PC's own address, against DNS rebinding). Its messages are tab-separated
// (request, begin x y w h, end); ours are JSON. A session: the page asks (request), the user allows
// it in relay.html, the page lays out its canvas (begin) and gets a word to put in its window's
// title (find), and once the window is found and captured, the canvas is looked for in the
// picture by the pattern the page draws until we say it was found (located). The eyes go only to
// the page allowed (Relay_Send).

static std::shared_ptr<Client> FindClient(int id)
{
    std::lock_guard<std::mutex> g(s_clientsLock);
    for (auto& c : s_clients) if (c->id == id) return c;
    return nullptr;
}

static bool SendRaw(SOCKET s, const char* p, int n)
{
    while (n > 0)
    {
        int r = send(s, p, n, 0);
        if (r <= 0) return false;
        p += r;
        n -= r;
    }
    return true;
}

static bool RecvAll(SOCKET s, char* p, size_t n)
{
    while (n > 0)
    {
        int r = recv(s, p, (int)std::min<size_t>(n, 65536), 0);
        if (r <= 0) return false;
        p += r;
        n -= r;
    }
    return true;
}

// A frame from us: never masked.
static void SendFrame(Client& c, const std::string& data, unsigned char op = 0x1)
{
    std::string f;
    f.push_back((char)(0x80 | op));
    size_t n = data.size();
    if (n < 126) f.push_back((char)n);
    else if (n < 65536) { f.push_back((char)126); f.push_back((char)(n >> 8)); f.push_back((char)(n & 0xff)); }
    else { f.push_back((char)127); for (int i = 7; i >= 0; i--) f.push_back((char)((n >> (i * 8)) & 0xff)); }
    f += data;
    std::lock_guard<std::mutex> g(c.sendLock);
    SendRaw(c.s, f.data(), (int)f.size());
}

static void SendJson(int id, const std::string& json)
{
    if (auto c = FindClient(id)) SendFrame(*c, json);
}

static std::string LowerA(std::string s)
{
    for (auto& ch : s) ch = (char)tolower((unsigned char)ch);
    return s;
}

static std::string WsAccept(const std::string& key)
{
    std::string s = key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    BYTE hash[20]{};
    DWORD size = sizeof hash;
    HCRYPTPROV prov = 0;
    HCRYPTHASH h = 0;
    if (CryptAcquireContextW(&prov, nullptr, nullptr, PROV_RSA_AES, CRYPT_VERIFYCONTEXT))
    {
        if (CryptCreateHash(prov, CALG_SHA1, 0, 0, &h))
        {
            CryptHashData(h, (const BYTE*)s.data(), (DWORD)s.size(), 0);
            CryptGetHashParam(h, HP_HASHVAL, hash, &size, 0);
            CryptDestroyHash(h);
        }
        CryptReleaseContext(prov, 0);
    }
    char out[64]{};
    DWORD chars = sizeof out;
    CryptBinaryToStringA(hash, sizeof hash, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, out, &chars);
    return std::string(out, chars);
}

static void OnClientOpen(int id);
static void OnClientClosed(int id);
static void OnRelay(int id, const std::string& text);

static void ClientThread(std::shared_ptr<Client> c)
{
    std::string req;
    char buf[2048];
    while (req.find("\r\n\r\n") == std::string::npos && req.size() < 16384)
    {
        int r = recv(c->s, buf, sizeof buf, 0);
        if (r <= 0) break;
        req.append(buf, r);
    }
    std::string key, origin, host, upgrade;
    bool get = req.compare(0, 4, "GET ") == 0;
    for (size_t at = req.find("\r\n"); at != std::string::npos;)
    {
        size_t next = req.find("\r\n", at + 2);
        if (next == std::string::npos) break;
        std::string line = req.substr(at + 2, next - at - 2);
        at = next;
        if (line.empty()) break;
        size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        std::string name = LowerA(line.substr(0, colon)), value = line.substr(colon + 1);
        while (!value.empty() && (value[0] == ' ' || value[0] == '\t')) value.erase(0, 1);
        while (!value.empty() && (value.back() == ' ' || value.back() == '\t')) value.pop_back();
        if (name == "sec-websocket-key") key = value;
        else if (name == "origin") origin = value;
        else if (name == "host") host = LowerA(value);
        else if (name == "upgrade") upgrade = LowerA(value);
    }
    const std::string port = ":" + std::to_string(kRelayPort);
    bool ok = get && !key.empty() && upgrade == "websocket"
        && (host == "127.0.0.1" + port || host == "localhost" + port)
        && (origin.compare(0, 8, "https://") == 0 || origin.compare(0, 7, "http://") == 0);
    if (!ok)
    {
        const char* no = "HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        SendRaw(c->s, no, (int)strlen(no));
        closesocket(c->s);
        return;
    }
    DWORD forever = 0;
    setsockopt(c->s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&forever, sizeof forever);
    std::string yes = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " + WsAccept(key) + "\r\n\r\n";
    SendRaw(c->s, yes.data(), (int)yes.size());
    c->origin = Lower(Widen(origin.c_str()));
    {
        std::lock_guard<std::mutex> g(s_clientsLock);
        s_clients.push_back(c);
    }
    int id = c->id;
    Run([id] { OnClientOpen(id); });
    for (;;)
    {
        unsigned char h[2];
        if (!RecvAll(c->s, (char*)h, 2)) break;
        bool fin = (h[0] & 0x80) != 0, masked = (h[1] & 0x80) != 0;
        int op = h[0] & 0x0f;
        uint64_t n = h[1] & 0x7f;
        if (n == 126)
        {
            unsigned char e[2];
            if (!RecvAll(c->s, (char*)e, 2)) break;
            n = ((uint64_t)e[0] << 8) | e[1];
        }
        else if (n == 127)
        {
            unsigned char e[8];
            if (!RecvAll(c->s, (char*)e, 8)) break;
            n = 0;
            for (int i = 0; i < 8; i++) n = (n << 8) | e[i];
        }
        if (!masked || n > 65536) break;   // (a page's messages are masked and short)
        unsigned char mask[4];
        if (!RecvAll(c->s, (char*)mask, 4)) break;
        std::string data((size_t)n, '\0');
        if (n && !RecvAll(c->s, &data[0], (size_t)n)) break;
        for (size_t i = 0; i < data.size(); i++) data[i] = (char)(data[i] ^ mask[i & 3]);
        if (op == 0x8) { SendFrame(*c, data.substr(0, 2), 0x8); break; }
        if (op == 0x9) { SendFrame(*c, data, 0xA); continue; }
        if (op == 0xA) continue;
        if (op != 0x1 || !fin) break;      // no binary or fragmented messages
        Run([id, data] { OnRelay(id, data); });
    }
    {
        std::lock_guard<std::mutex> g(s_clientsLock);
        for (size_t i = 0; i < s_clients.size(); i++)
            if (s_clients[i] == c) { s_clients.erase(s_clients.begin() + i); break; }
    }
    {
        std::lock_guard<std::mutex> g(c->sendLock);
        closesocket(c->s);
        c->s = INVALID_SOCKET;
    }
    Run([id] { OnClientClosed(id); });
}

static void AcceptThread()
{
    for (;;)
    {
        SOCKET s = accept(s_listen, nullptr, nullptr);
        if (s == INVALID_SOCKET) return;
        {
            std::lock_guard<std::mutex> g(s_clientsLock);
            if (s_clients.size() >= 16) { closesocket(s); continue; }
        }
        BOOL one = TRUE;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof one);
        // A page that stops reading must not hold Unity up (the eyes are sent from Unity's thread).
        DWORD sendMs = 200, handshakeMs = 5000;
        setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char*)&sendMs, sizeof sendMs);
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&handshakeMs, sizeof handshakeMs);
        auto c = std::make_shared<Client>();
        c->id = ++s_nextClient;
        c->s = s;
        std::thread(ClientThread, c).detach();
    }
}

static bool StartServer()
{
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return false;
    s_listen = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s_listen == INVALID_SOCKET) return false;
    BOOL one = TRUE;
    setsockopt(s_listen, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char*)&one, sizeof one);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons((u_short)kRelayPort);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);   // this PC only
    if (bind(s_listen, (sockaddr*)&a, sizeof a) != 0 || listen(s_listen, 8) != 0)
    {
        closesocket(s_listen);
        s_listen = INVALID_SOCKET;
        return false;
    }
    s_acceptThread = std::thread(AcceptThread);
    return true;
}

static void StopServer()
{
    if (s_listen != INVALID_SOCKET) { closesocket(s_listen); s_listen = INVALID_SOCKET; }
    if (s_acceptThread.joinable()) s_acceptThread.join();
    std::lock_guard<std::mutex> g(s_clientsLock);
    for (auto& c : s_clients) shutdown(c->s, SD_BOTH);
}

// relay.html: the sites connected and the one in a session.
static void ClientList()
{
    std::wstring j = L"{\"t\":\"clients\",\"items\":[";
    std::set<std::wstring> seen;
    {
        std::lock_guard<std::mutex> g(s_clientsLock);
        for (auto& c : s_clients)
        {
            if (!seen.insert(c->origin).second) continue;
            if (seen.size() > 1) j += L",";
            j += JsonString(c->origin);
        }
    }
    j += L"],\"session\":" + JsonString(s_granted ? s_sessionOrigin : L"") + L"}";
    ToWindow(j);
}

static void OnClientOpen(int id)
{
    std::string panel;
    {
        std::lock_guard<std::mutex> g(s_clientsLock);
        panel = s_lastPanel;
    }
    if (!panel.empty()) SendJson(id, panel);
    ClientList();
}

static void OnClientClosed(int id)
{
    if (id == s_sessionClient) EndSession(false);
    ClientList();
}

// MN1 Relay's window to the front, to ask (the user is in the browser).
static void ShowRelay()
{
    if (IsIconic(s_hwnd)) ShowWindow(s_hwnd, SW_RESTORE);
    SetWindowPos(s_hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    SetWindowPos(s_hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    SetForegroundWindow(s_hwnd);
    FLASHWINFO fi{sizeof fi, s_hwnd, FLASHW_ALL | FLASHW_TIMERNOFG, 3, 0};
    FlashWindowEx(&fi);
}

static void Lost(const std::wstring& why)
{
    if (s_sessionClient) SendJson(s_sessionClient, "{\"t\":\"lost\"}");
    ToWindow(L"{\"t\":\"error\",\"text\":" + JsonString(why) + L"}");
    EndSession(false);
}

static void StartLocate()
{
    s_locRestart = true;
    s_locating = true;
    SetTimer(s_hwnd, kLocateTimer, 6000, nullptr);
}

// The browser's window whose title has the word (not one of ours).
static void FindTarget()
{
    struct Find { std::wstring word; HWND found; } f{L"[" + s_word + L"]", nullptr};
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        auto* f = (Find*)lp;
        if (!IsWindowVisible(h)) return TRUE;
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid == GetCurrentProcessId()) return TRUE;
        wchar_t title[512];
        if (GetWindowTextW(h, title, 512) <= 0) return TRUE;
        if (wcsstr(title, f->word.c_str())) { f->found = h; return FALSE; }
        return TRUE;
    }, (LPARAM)&f);
    if (f.found)
    {
        KillTimer(s_hwnd, kFindTimer);
        s_target = f.found;
        StartCapture(s_target);
        StartLocate();
    }
    else if (++s_findTries > 60)
    {
        KillTimer(s_hwnd, kFindTimer);
        Lost(L"ブラウザのウィンドウが見つかりませんでした。");
    }
}

static void OnLocated()
{
    KillTimer(s_hwnd, kLocateTimer);
    if (s_sessionClient) SendJson(s_sessionClient, "{\"t\":\"located\"}");
}

static std::wstring NewWord()
{
    std::random_device rd;
    wchar_t w[16];
    swprintf_s(w, L"MN1-%08x", (unsigned)rd());
    return w;
}

static void OnRelay(int id, const std::string& text)
{
    auto c = FindClient(id);
    if (!c) return;
    auto m = Split(Widen(text.c_str()), L'\t');
    const std::wstring& t = m[0];
    if (t == L"request")
    {
        // The newest page to ask takes the display.
        if (s_sessionClient && s_sessionClient != id) EndSession(true);
        s_sessionClient = id;
        s_sessionOrigin = c->origin;
        s_asking = true;
        s_granted = false;
        ToWindow(L"{\"t\":\"ask\",\"origin\":" + JsonString(c->origin) + L"}");
        ShowRelay();
    }
    else if (t == L"begin" && m.size() >= 5)
    {
        if (id != s_sessionClient || !s_granted) return;
        s_locW = _wtoi(m[3].c_str());
        s_locH = _wtoi(m[4].c_str());
        if (s_locW < 96 || s_locH < 8) return;
        if (!s_inSession)
        {
            s_inSession = true;
            Event("session\t1");
            ToWindow(L"{\"t\":\"session\",\"on\":true,\"origin\":" + JsonString(s_sessionOrigin) + L"}");
            ClientList();
        }
        if (s_target && IsWindow(s_target)) StartLocate();   // (laid out again: the same window)
        else
        {
            s_word = NewWord();
            s_findTries = 0;
            SendJson(id, "{\"t\":\"find\",\"word\":\"" + Narrow(s_word) + "\"}");
            SetTimer(s_hwnd, kFindTimer, 50, nullptr);
        }
    }
    else if (t == L"end")
    {
        if (id == s_sessionClient) EndSession(false);
    }
}

// ---- the window --------------------------------------------------------------------------------

static LRESULT CALLBACK WndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_RUN:
    {
        std::deque<std::function<void()>> q;
        {
            std::lock_guard<std::mutex> g(s_runLock);
            q.swap(s_runQueue);
        }
        for (auto& f : q) f();
        return 0;
    }
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED) Layout();
        return 0;
    case WM_TIMER:
        if (wp == kFindTimer) FindTarget();
        else if (wp == kLocateTimer)
        {
            KillTimer(h, kLocateTimer);
            if (s_locating) Lost(L"ブラウザのウィンドウの中に、ページの立体表示の画像が見つかりませんでした。立体表示のあいだは、ブラウザのウィンドウを最小化したり、ほかのウィンドウで覆ったりしないでください。");
        }
        return 0;
    case WM_DPICHANGED:
    {
        RECT* r = (RECT*)lp;
        SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_GETMINMAXINFO:
    {
        auto* mm = (MINMAXINFO*)lp;
        int dpi = GetDpiForWindow(h);
        mm->ptMinTrackSize.x = MulDiv(360, dpi, 96);
        mm->ptMinTrackSize.y = MulDiv(480, dpi, 96);
        return 0;
    }
    case WM_CLOSE:
        Event("quit");
        return 0;     // Unity quits, then Relay_Stop closes the window
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static void Thread(int width, int height)
{
    winrt::init_apartment(winrt::apartment_type::single_threaded);
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSEXW wc{sizeof wc};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(RGB(32, 33, 36));
    wc.lpszClassName = L"MN1RelayWindow";
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    ExtractIconExW(exe, 0, &wc.hIcon, &wc.hIconSm, 1);
    RegisterClassExW(&wc);

    // On the main screen (the Unity window is on the ELF-MN1), as tall as fits.
    HMONITOR mon = MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{sizeof mi};
    GetMonitorInfoW(mon, &mi);
    UINT dpiX = 96, dpiY = 96;
    using GetDpiForMonitorFn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
    if (HMODULE shcore = LoadLibraryW(L"shcore.dll"))
        if (auto f = (GetDpiForMonitorFn)GetProcAddress(shcore, "GetDpiForMonitor")) f(mon, 0, &dpiX, &dpiY);
    RECT work = mi.rcWork;
    int w = MulDiv(width, dpiX, 96);
    int h = std::min<int>(MulDiv(height, dpiX, 96), (work.bottom - work.top) * 92 / 100);
    int y = work.top + (work.bottom - work.top - h) / 2;
    int x = work.right - w - MulDiv(24, dpiX, 96);   // at the right, out of the way of the browser
    s_hwnd = CreateWindowExW(0, wc.lpszClassName, L"MN1 Relay", WS_OVERLAPPEDWINDOW, x, y, w, h, nullptr, nullptr, wc.hInstance, nullptr);
    BOOL dark = TRUE;
    DwmSetWindowAttribute(s_hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
    COLORREF caption = RGB(32, 33, 36);
    DwmSetWindowAttribute(s_hwnd, 35 /* DWMWA_CAPTION_COLOR */, &caption, sizeof caption);
    ShowWindow(s_hwnd, SW_SHOWNORMAL);
    SetForegroundWindow(s_hwnd);
    UpdateWindow(s_hwnd);
    MakeWebView();
    if (!StartServer())
        Event("error\tポート " + std::to_string(kRelayPort) + " を使えません。MN1 Relay がほかにも動いていないか確かめてください。");
    s_running = true;

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0)
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    StopCapture();
    StopServer();
    s_viewCtl.Reset(); s_view.Reset(); s_env.Reset();
    s_running = false;
}

// ---- Unity's render thread ---------------------------------------------------------------------

static void Retire(IUnknown* p) { if (p) s_retired.push_back(p); }

// (Unity's render thread) Unity's texture, with mipmaps (the panel shows the page small).
static void MakeOut(int w, int h)
{
    // Views Unity used are let go a while later (RelayHost moves to the new one first).
    while (s_retired.size() > 8) { s_retired.front()->Release(); s_retired.erase(s_retired.begin()); }
    Retire(s_outSrv);
    Retire(s_out);
    s_out = nullptr;
    s_outSrv = nullptr;
    D3D11_TEXTURE2D_DESC d{};
    d.Width = w;
    d.Height = h;
    d.MipLevels = 0;
    d.ArraySize = 1;
    d.Format = DXGI_FORMAT_B8G8R8A8_TYPELESS;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    d.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
    if (FAILED(s_device->CreateTexture2D(&d, nullptr, &s_out))) return;
    D3D11_SHADER_RESOURCE_VIEW_DESC v{};
    v.Format = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;   // the picture is sRGB; the project is linear
    v.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    v.Texture2D.MipLevels = (UINT)-1;
    s_device->CreateShaderResourceView(s_out, &v, &s_outSrv);
    s_outW = w;
    s_outH = h;
}

// Where the canvas is in a captured frame of the browser's window. The page draws, in
// its canvas's top-left corner, 24 cells of 4x4 pixels with the pattern kLocate (white = 1) and
// below them 4 rows with the opposite; found by the cells' centres, then exactly by the edge
// between the first two cells (white, black) and between the two rows of the first cell.
static bool FindCanvas(const BYTE* p, UINT pitch, int W, int H, int cw, int ch, int& ox, int& oy)
{
    auto g = [&](int x, int y) -> int { return p[(size_t)y * pitch + (size_t)x * 4 + 1]; };   // green
    const int A = kLocate, B = ~kLocate;
    for (int y = 0; y + 9 <= H; y++)
        for (int x = 0; x + 100 <= W; x++)
        {
            int i = 0;
            for (; i < 24; i++)
            {
                int cx = x + i * 4 + 2;
                int a = g(cx, y + 2), b = g(cx, y + 6);
                if ((A >> i) & 1 ? a < 160 : a > 95) break;
                if ((B >> i) & 1 ? b < 160 : b > 95) break;
            }
            if (i < 24) continue;
            int x0 = -1, y0 = -1;
            for (int cx = x; cx <= x + 6; cx++)
                if (g(cx, y + 2) >= 160 && g(cx + 1, y + 2) <= 95) { x0 = cx - 3; break; }
            if (x0 < 0) continue;
            for (int r = y; r <= y + 7 && r + 1 < H; r++)
                if (g(x0 + 1, r) >= 160 && g(x0 + 1, r + 1) <= 95) { y0 = r - 3; break; }
            if (y0 < 0 || x0 + cw > W || y0 + ch > H) continue;
            ox = x0;
            oy = y0;
            return true;
        }
    return false;
}

static ID3D11Texture2D* Staging(UINT w, UINT h, DXGI_FORMAT f)
{
    D3D11_TEXTURE2D_DESC s{};
    s.Width = w;
    s.Height = h;
    s.MipLevels = 1;
    s.ArraySize = 1;
    s.Format = f;
    s.SampleDesc.Count = 1;
    s.Usage = D3D11_USAGE_STAGING;
    s.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D* t = nullptr;
    s_capDevice->CreateTexture2D(&s, nullptr, &t);
    return t;
}

// (capture side) Looks for the canvas in a whole frame of the browser's window.
static void Locate(ID3D11Texture2D* src)
{
    s_locRestart = false;
    D3D11_TEXTURE2D_DESC d;
    src->GetDesc(&d);
    if (!s_locStage || s_locStageW != d.Width || s_locStageH != d.Height)
    {
        if (s_locStage) s_locStage->Release();
        s_locStage = Staging(d.Width, d.Height, d.Format);
        if (!s_locStage) return;
        s_locStageW = d.Width;
        s_locStageH = d.Height;
    }
    s_capCtx->CopyResource(s_locStage, src);
    D3D11_MAPPED_SUBRESOURCE map{};
    if (FAILED(s_capCtx->Map(s_locStage, 0, D3D11_MAP_READ, 0, &map))) return;   // (waits: not Unity's thread)
    int x = 0, y = 0;
    bool found = FindCanvas((const BYTE*)map.pData, map.RowPitch, (int)d.Width, (int)d.Height, s_locW, s_locH, x, y);
    s_capCtx->Unmap(s_locStage, 0);
    if (!found || s_locRestart) return;
    {
        std::lock_guard<std::mutex> g(s_frameLock);
        Crop c;
        c.x = x;
        c.y = y;
        c.w = s_locW;
        c.h = s_locH;
        s_crop = c;
    }
    s_locating = false;
    Run([] { OnLocated(); });
}

// (capture side) A slot to write: never the newest picture (Unity may be about to take it), never
// one Unity holds; a free one (key 0) or an older picture no one took (key 1).
static int TakeSlot(UINT w, UINT h)
{
    int newest;
    {
        std::lock_guard<std::mutex> g(s_slotLock);
        newest = s_newest;
    }
    for (int k = 1; k <= 3; k++)
    {
        int i = (s_lastWritten + k) % 3;
        if (i == newest) continue;
        Slot& s = s_slots[i];
        if (s.tex && (s.w < w || s.h < h))
        {
            // Too small for the window now: a new texture (Unity opens it again by its generation).
            if (s.km->AcquireSync(0, 0) != S_OK && s.km->AcquireSync(1, 0) != S_OK) continue;
            s.km->ReleaseSync(0);
            std::lock_guard<std::mutex> g(s_slotLock);
            s.km->Release();
            s.tex->Release();
            s.km = nullptr;
            s.tex = nullptr;
            s.handle = nullptr;
        }
        if (!s.tex)
        {
            D3D11_TEXTURE2D_DESC d{};
            d.Width = std::max(w, s.w);
            d.Height = std::max(h, s.h);
            d.MipLevels = 1;
            d.ArraySize = 1;
            d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            d.SampleDesc.Count = 1;
            d.Usage = D3D11_USAGE_DEFAULT;
            d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
            d.MiscFlags = D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
            ID3D11Texture2D* t = nullptr;
            if (FAILED(s_capDevice->CreateTexture2D(&d, nullptr, &t))) return -1;
            ComPtr<IDXGIResource> r;
            HANDLE handle = nullptr;
            IDXGIKeyedMutex* km = nullptr;
            if (FAILED(t->QueryInterface(IID_PPV_ARGS(&r))) || FAILED(r->GetSharedHandle(&handle)) ||
                FAILED(t->QueryInterface(IID_PPV_ARGS(&km))))
            {
                t->Release();
                return -1;
            }
            std::lock_guard<std::mutex> g(s_slotLock);
            s.tex = t;
            s.km = km;
            s.handle = handle;
            s.w = d.Width;
            s.h = d.Height;
            s.gen++;
        }
        if (s.km->AcquireSync(0, 0) == S_OK || s.km->AcquireSync(1, 0) == S_OK) return i;
    }
    return -1;
}

// (capture side, a thread of Windows.Graphics.Capture) A new frame of the window.
static void OnCaptured(ID3D11Texture2D* src)
{
    std::lock_guard<std::mutex> capture(s_capLock);
    if (!s_capCtx) return;
    if (s_locating)
    {
        // A search takes a few ms: every third frame is plenty.
        static int n;
        if (n++ % 3 == 0) Locate(src);
        return;
    }
    Crop c;
    {
        std::lock_guard<std::mutex> g(s_frameLock);
        c = s_crop;
    }
    D3D11_TEXTURE2D_DESC d;
    src->GetDesc(&d);
    c.x = std::max(0, c.x);
    c.y = std::max(0, c.y);
    c.w = std::min<int>(c.w, (int)d.Width - c.x);
    c.h = std::min<int>(c.h, (int)d.Height - c.y);
    if (c.w <= 0 || c.h <= 0) return;
    int i = TakeSlot(d.Width, d.Height);
    if (i < 0) return;   // (Unity holds them all: this frame is left out)
    Slot& s = s_slots[i];
    D3D11_BOX box{(UINT)c.x, (UINT)c.y, 0, (UINT)(c.x + c.w), (UINT)(c.y + c.h), 1};
    s_capCtx->CopySubresourceRegion(s.tex, 0, 0, 0, 0, src, 0, &box);
    // The page's mark in its canvas's top row: 24 cells of 4x4 pixels, white = 1, lowest bit first.
    int seq = 0;
    if (c.w >= 96 && c.h >= 4)
    {
        if (!s_markStage) s_markStage = Staging(96, 4, DXGI_FORMAT_B8G8R8A8_UNORM);
        D3D11_BOX mbox{(UINT)c.x, (UINT)c.y, 0, (UINT)(c.x + 96), (UINT)(c.y + 4), 1};
        D3D11_MAPPED_SUBRESOURCE map{};
        if (s_markStage)
        {
            s_capCtx->CopySubresourceRegion(s_markStage, 0, 0, 0, 0, src, 0, &mbox);
            if (SUCCEEDED(s_capCtx->Map(s_markStage, 0, D3D11_MAP_READ, 0, &map)))
            {
                const BYTE* row = (const BYTE*)map.pData + map.RowPitch * 1;
                for (int b = 0; b < 24; b++) if (row[(b * 4 + 2) * 4 + 1] > 127) seq |= 1 << b;
                s_capCtx->Unmap(s_markStage, 0);
            }
        }
    }
    s_capCtx->Flush();
    {
        std::lock_guard<std::mutex> g(s_slotLock);
        s.cw = c.w;
        s.ch = c.h;
        s.seq = seq;
        s.frame = ++s_frameCount;
        s.km->ReleaseSync(1);
        s_newest = i;
        s_lastWritten = i;
    }
    s_copied++;
}

static void UNITY_INTERFACE_API OnRenderEvent(int)
{
    if (!s_device) return;
    s_renderEvents++;
    int i;
    HANDLE handle;
    int gen;
    {
        std::lock_guard<std::mutex> g(s_slotLock);
        i = s_newest;
        if (i < 0 || s_slots[i].frame == s_shownFrame) return;
        handle = s_slots[i].handle;
        gen = s_slots[i].gen;
    }
    Slot& s = s_slots[i];
    if (s.ugen != gen)
    {
        Retire(s.ukm);
        Retire(s.utex);
        s.ukm = nullptr;
        s.utex = nullptr;
        s.ugen = -1;
        if (!handle || FAILED(s_device->OpenSharedResource(handle, IID_PPV_ARGS(&s.utex)))) return;
        if (FAILED(s.utex->QueryInterface(IID_PPV_ARGS(&s.ukm)))) return;
        s.ugen = gen;
    }
    if (s.ukm->AcquireSync(1, 0) != S_OK) return;   // (taken back for a newer frame meanwhile)
    int cw, ch, frame, seq;
    {
        std::lock_guard<std::mutex> g(s_slotLock);
        cw = s.cw;
        ch = s.ch;
        frame = s.frame;
        seq = s.seq;
    }
    ComPtr<ID3D11DeviceContext> ctx;
    s_device->GetImmediateContext(&ctx);
    std::lock_guard<std::mutex> g(s_frameLock);
    if (!s_out || s_outW != cw || s_outH != ch) MakeOut(cw, ch);
    if (s_out)
    {
        D3D11_BOX box{0, 0, 0, (UINT)cw, (UINT)ch, 1};
        ctx->CopySubresourceRegion(s_out, 0, 0, 0, 0, s.utex, 0, &box);
        // The page's mark (the lag counter, 4 rows of black and white cells) is in the top rows:
        // covered with the 8 rows below it, so that no smaller mip level (the ELF-MN1 shows the
        // picture smaller than it is) blends the cells into the page's top edge.
        if (ch > 32)
        {
            D3D11_BOX below{0, 8, 0, (UINT)cw, 16, 1};
            ctx->CopySubresourceRegion(s_out, 0, 0, 0, 0, s.utex, 0, &below);
        }
    }
    s.ukm->ReleaseSync(0);
    if (!s_out) return;
    ctx->GenerateMips(s_outSrv);
    s_shownFrame = frame;
    if (seq)
    {
        std::lock_guard<std::mutex> m(s_markLock);
        s_seq = seq;
        s_seqEvent = s_renderEvents;
    }
}

static void UNITY_INTERFACE_API OnGraphicsDeviceEvent(UnityGfxDeviceEventType type)
{
    if (type == kUnityGfxDeviceEventInitialize)
    {
        auto* d3d = s_unity->Get<IUnityGraphicsD3D11>();
        s_device = d3d ? d3d->GetDevice() : nullptr;   // (only Unity's render thread uses it)
    }
    else if (type == kUnityGfxDeviceEventShutdown)
    {
        s_device = nullptr;
    }
}

// ---- what Unity calls ------------------------------------------------------------------------------

extern "C" {

void UNITY_INTERFACE_EXPORT UNITY_INTERFACE_API UnityPluginLoad(IUnityInterfaces* unity)
{
    s_unity = unity;
    auto* g = unity->Get<IUnityGraphics>();
    g->RegisterDeviceEventCallback(OnGraphicsDeviceEvent);
    OnGraphicsDeviceEvent(kUnityGfxDeviceEventInitialize);
}

void UNITY_INTERFACE_EXPORT UNITY_INTERFACE_API UnityPluginUnload()
{
    if (s_unity) s_unity->Get<IUnityGraphics>()->UnregisterDeviceEventCallback(OnGraphicsDeviceEvent);
}

// webRoot: StreamingAssets (relay/relay.html, served as the app's origin); userData: WebView2's
// profile folder; devtools: development builds only.
UNITY_INTERFACE_EXPORT bool Relay_Start(const char* webRoot, const char* userData, bool devtools)
{
    if (s_thread.joinable()) return true;
    s_webRoot = Widen(webRoot);
    s_userData = Widen(userData);
    s_devtools = devtools;
    if (ReadFileText(s_webRoot + L"\\relay\\relay.html").empty()) return false;
    s_thread = std::thread(Thread, 400, 640);
    return true;
}

// A JSON message for the page allowed a session (all = false: the eyes), or for every page
// (all = true: the panel; the newest is also kept for pages that connect later).
UNITY_INTERFACE_EXPORT void Relay_Send(const char* json, bool all)
{
    std::string j = json;
    std::vector<std::shared_ptr<Client>> to;
    {
        std::lock_guard<std::mutex> g(s_clientsLock);
        if (all) s_lastPanel = j;
        int id = s_poseClient;
        for (auto& c : s_clients) if (all || (id && c->id == id)) to.push_back(c);
    }
    for (auto& c : to) SendFrame(*c, j);
}

UNITY_INTERFACE_EXPORT void Relay_Stop()
{
    if (!s_thread.joinable()) return;
    if (s_hwnd) Run([] { DestroyWindow(s_hwnd); });
    s_thread.join();
    s_hwnd = nullptr;
}

// For relay.html's ELF-MN1 card: a JSON object.
UNITY_INTERFACE_EXPORT void Relay_Status(const char* json)
{
    std::wstring s = Widen(json);
    Run([s] { ToWindow(s); });
}

// The next event for Unity (quit, session\t0|1, error\t...): its length, 0 if none.
UNITY_INTERFACE_EXPORT int Relay_Poll(char* buffer, int size)
{
    std::lock_guard<std::mutex> g(s_eventLock);
    if (s_events.empty()) return 0;
    std::string e = s_events.front();
    s_events.pop_front();
    int n = std::min<int>((int)e.size(), size - 1);
    memcpy(buffer, e.data(), n);
    buffer[n] = 0;
    return n;
}

UNITY_INTERFACE_EXPORT UnityRenderingEvent Relay_RenderEvent() { return OnRenderEvent; }

// The picture Unity shows (the canvas, both eyes side by side): its view, size, and how many
// pictures have been shown. Nothing outside a session, or before the canvas is found.
UNITY_INTERFACE_EXPORT void* Relay_Picture(int* w, int* h, int* frames)
{
    std::lock_guard<std::mutex> g(s_frameLock);
    *w = s_outW;
    *h = s_outH;
    *frames = s_shownFrame;
    if (s_crop.w == 0) return nullptr;
    return s_outSrv;
}

// Window frames captured and pictures handed on, counted from the start.
UNITY_INTERFACE_EXPORT void Relay_Stats(int* arrived, int* copied)
{
    *arrived = s_arrived;
    *copied = s_copied;
}

// The newest mark read (0: none since the last call) and the render event (counted from 1) whose
// picture carried it.
UNITY_INTERFACE_EXPORT int Relay_Mark(int* event)
{
    std::lock_guard<std::mutex> g(s_markLock);
    *event = s_seqEvent;
    int s = s_seq;
    s_seq = 0;
    return s;
}

}  // extern "C"
