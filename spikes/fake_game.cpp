// Milestone 0 test: a stand-in game with a known frame rate and adjustable GPU load.
// Logs its own frame times, so running it with and without the recorder shows the real cost.
//
//   fake_game --mode window|borderless|exclusive|side|second  --load 0..n  --cap 0|fps  --seconds 20  --log times.txt
//              --beep 1 (white flash plus quiet beep together every 2 s)  --resize-at 10  --hang-at 10
//              --blocked 1 (black to window capture, but bright on the monitor)
//   side = small window, second = fullscreen, both on the second monitor without taking focus

#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_5.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <timeapi.h>
#include <winrt/base.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

using winrt::check_hresult;
using winrt::com_ptr;

static const char* kShader = R"(
cbuffer C : register(b0) { float time; int load; float2 size; float flash; float3 pad; };
float4 vs(uint id : SV_VertexID) : SV_Position { return float4(id == 2 ? 3 : -1, id == 1 ? 3 : -1, 0, 1); }
float4 ps(float4 p : SV_Position) : SV_Target {
    float2 uv = p.xy / size;
    if (flash != 0) return flash > 0 ? float4(1, 1, 1, 1) : float4(0, 0, 0, 1);
    float v = 0;
    for (int i = 0; i < load; ++i) v += sin(uv.x * i + time) * cos(uv.y * i - time);
    float bar = abs(uv.x - frac(time * 0.25)) < 0.01;   // moves every frame, so every frame is unique
    return float4(uv * 0.6 + bar, 0.3 + 0.1 * sin(v * 0.01 + time), 1);
})";

static double nowMs() {
    static const double freq = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return double(f.QuadPart); }();
    LARGE_INTEGER n;
    QueryPerformanceCounter(&n);
    return n.QuadPart * 1000.0 / freq;
}

static std::atomic<bool> g_tone{false}, g_quit{false};

// Plays silence, or a quiet tone while g_tone is set, the way a game's own sound engine would.
static void audioThread(int output) {
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    auto devices = winrt::create_instance<IMMDeviceEnumerator>(__uuidof(MMDeviceEnumerator));
    com_ptr<IMMDevice> device;
    com_ptr<IAudioClient> client;
    com_ptr<IAudioRenderClient> render;
    com_ptr<IMMDeviceCollection> all;
    devices->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, all.put());
    if (FAILED(output >= 0 ? all->Item(UINT(output), device.put()) : devices->GetDefaultAudioEndpoint(eRender, eConsole, device.put())) ||
        FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, client.put_void()))) return;
    WAVEFORMATEX fmt{WAVE_FORMAT_IEEE_FLOAT, 2, 48000, 48000 * 8, 8, 32, 0};
    winrt::handle ready{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    if (FAILED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                  0, 0, &fmt, nullptr))) return;
    WAVEFORMATEX* own = nullptr;
    client->GetMixFormat(&own);
    printf("sound output has %d channels at %lu Hz\n", own->nChannels, own->nSamplesPerSec);
    CoTaskMemFree(own);
    client->SetEventHandle(ready.get());
    client->GetService(__uuidof(IAudioRenderClient), render.put_void());
    UINT32 size = 0;
    client->GetBufferSize(&size);
    client->Start();
    double phase = 0;
    while (!g_quit) {
        WaitForSingleObject(ready.get(), 100);
        UINT32 padding = 0;
        client->GetCurrentPadding(&padding);
        const UINT32 count = size - padding;
        BYTE* data = nullptr;
        if (!count || FAILED(render->GetBuffer(count, &data))) continue;
        for (UINT32 i = 0; i < count; ++i) {
            const float v = g_tone ? float(0.02 * std::sin(phase)) : 0;
            phase += 2 * 3.14159265 * 1000 / 48000;
            reinterpret_cast<float*>(data)[i * 2] = reinterpret_cast<float*>(data)[i * 2 + 1] = v;
        }
        render->ReleaseBuffer(count, 0);
    }
    client->Stop();
}

static int run(int argc, wchar_t** argv) {
    std::wstring mode = L"borderless", log;
    int load = 0, seconds = 20;
    double cap = 0, resizeAt = 0, hangAt = 0;
    bool beep = false, blocked = false;
    int output = -1;
    for (int i = 1; i + 1 < argc; i += 2) {
        std::wstring a = argv[i];
        if (a == L"--mode") mode = argv[i + 1];
        else if (a == L"--load") load = std::stoi(argv[i + 1]);
        else if (a == L"--cap") cap = std::stod(argv[i + 1]);
        else if (a == L"--seconds") seconds = std::stoi(argv[i + 1]);
        else if (a == L"--beep") beep = argv[i + 1][0] == '1';
        else if (a == L"--output") output = std::stoi(argv[i + 1]);   // sound device number
        else if (a == L"--blocked") blocked = argv[i + 1][0] == '1';
        else if (a == L"--resize-at") resizeAt = std::stod(argv[i + 1]);
        else if (a == L"--hang-at") hangAt = std::stod(argv[i + 1]);
        else if (a == L"--log") log = argv[i + 1];
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    timeBeginPeriod(1);
    int w = GetSystemMetrics(SM_CXSCREEN), h = GetSystemMetrics(SM_CYSCREEN);
    WNDCLASSW wc{};
    wc.lpfnWndProc = [](HWND wnd, UINT m, WPARAM wp, LPARAM lp) -> LRESULT {
        if (m == WM_CLOSE || (m == WM_KEYDOWN && wp == VK_ESCAPE)) { PostQuitMessage(0); return 0; }
        return DefWindowProcW(wnd, m, wp, lp);
    };
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"FakeGame";
    RegisterClassW(&wc);
    const bool second = mode == L"second";
    const bool side = mode == L"side" || second;
    const bool windowed = mode == L"window" || mode == L"side";
    RECT other{0, 0, w, h};
    if (second)
        EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR m, HDC, LPRECT, LPARAM p) -> BOOL {
            MONITORINFO info{sizeof info};
            GetMonitorInfoW(m, &info);
            if (!(info.dwFlags & MONITORINFOF_PRIMARY)) *reinterpret_cast<RECT*>(p) = info.rcMonitor;
            return TRUE;
        }, reinterpret_cast<LPARAM>(&other));
    if (second) { w = other.right - other.left; h = other.bottom - other.top; }
    HWND hwnd = CreateWindowExW(side ? WS_EX_NOACTIVATE | WS_EX_TOPMOST : 0, L"FakeGame", L"Fake game", windowed ? WS_OVERLAPPEDWINDOW : WS_POPUP, second ? other.left : side ? -1700 : 0, second ? other.top : side ? 80 : 0,
                                windowed ? 1600 : w, windowed ? 900 : h, nullptr, nullptr, wc.hInstance, nullptr);
    ShowWindow(hwnd, side ? SW_SHOWNOACTIVATE : SW_SHOW);
    if (!side) SetForegroundWindow(hwnd);
    if (blocked) {      // a bright window on top that never takes focus: the monitor is bright, the game window itself is black
        WNDCLASSW cover = wc;
        cover.lpfnWndProc = DefWindowProcW;
        cover.lpszClassName = L"FakeGameCover";
        cover.hbrBackground = HBRUSH(GetStockObject(LTGRAY_BRUSH));
        RegisterClassW(&cover);
        ShowWindow(CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"FakeGameCover", L"", WS_POPUP, 0, 0, w, h, nullptr, nullptr, wc.hInstance, nullptr), SW_SHOWNOACTIVATE);
    }
    std::thread sound;
    if (beep) sound = std::thread(audioThread, output);
    RECT rc;
    GetClientRect(hwnd, &rc);
    w = rc.right; h = rc.bottom;

    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferDesc = {UINT(w), UINT(h), {0, 0}, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_MODE_SCANLINE_ORDER_UNSPECIFIED, DXGI_MODE_SCALING_UNSPECIFIED};
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 3;
    sd.OutputWindow = hwnd;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING | DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    com_ptr<ID3D11Device> device;
    com_ptr<ID3D11DeviceContext> context;
    com_ptr<IDXGISwapChain> chain;
    check_hresult(D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                                &sd, chain.put(), device.put(), nullptr, context.put()));
    const bool exclusive = mode == L"exclusive";
    if (exclusive) {
        HRESULT hr = chain->SetFullscreenState(TRUE, nullptr);
        printf("exclusive fullscreen: %s\n", SUCCEEDED(hr) ? "entered" : "refused");
        check_hresult(chain->ResizeBuffers(0, 0, 0, DXGI_FORMAT_UNKNOWN, sd.Flags));
    }
    com_ptr<ID3DBlob> vsb, psb, err;
    check_hresult(D3DCompile(kShader, strlen(kShader), nullptr, nullptr, nullptr, "vs", "vs_5_0", 0, 0, vsb.put(), err.put()));
    check_hresult(D3DCompile(kShader, strlen(kShader), nullptr, nullptr, nullptr, "ps", "ps_5_0", 0, 0, psb.put(), nullptr));
    com_ptr<ID3D11VertexShader> vs;
    com_ptr<ID3D11PixelShader> ps;
    check_hresult(device->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, vs.put()));
    check_hresult(device->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, ps.put()));
    struct Constants { float time; int load; float w, h, flash, pad[3]; } constants{0, load, float(w), float(h), 0, {}};
    D3D11_BUFFER_DESC bd{sizeof constants, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    com_ptr<ID3D11Buffer> cb;
    check_hresult(device->CreateBuffer(&bd, nullptr, cb.put()));

    std::vector<double> times, stamps;
    stamps.reserve(200000);
    times.reserve(200000);
    const double start = nowMs();
    double last = start, next = start;
    bool running = true;
    while (running && nowMs() - start < seconds * 1000.0) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) running = false;
            DispatchMessageW(&msg);
        }
        if (cap > 0) {
            next += 1000.0 / cap;
            if (next < nowMs()) next = nowMs();
            if (next - nowMs() > 2) Sleep(DWORD(next - nowMs() - 1.5));
            while (nowMs() < next) YieldProcessor();
        }
        const double t0 = (nowMs() - start) / 1000;
        constants.time = float(t0);
        constants.flash = blocked ? -1.f : 0.f;
        if (beep) {
            const bool on = std::fmod(t0, 2.0) < 0.1;
            constants.flash = on ? 1.f : 0.f;
            g_tone = on;
        }
        if (resizeAt > 0 && t0 > resizeAt) {
            resizeAt = 0;
            SetWindowPos(hwnd, nullptr, 0, 0, 1280, 800, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            GetClientRect(hwnd, &rc);
            w = rc.right; h = rc.bottom;
            constants.w = float(w); constants.h = float(h);
            context->OMSetRenderTargets(0, nullptr, nullptr);
            check_hresult(chain->ResizeBuffers(0, UINT(w), UINT(h), DXGI_FORMAT_UNKNOWN, sd.Flags));
        }
        if (hangAt > 0 && t0 > hangAt) { hangAt = 0; Sleep(10000); }
        context->UpdateSubresource(cb.get(), 0, nullptr, &constants, 0, 0);
        com_ptr<ID3D11Texture2D> back;
        com_ptr<ID3D11RenderTargetView> rtv;
        check_hresult(chain->GetBuffer(0, IID_PPV_ARGS(back.put())));
        check_hresult(device->CreateRenderTargetView(back.get(), nullptr, rtv.put()));
        auto* target = rtv.get();
        auto* buffer = cb.get();
        D3D11_VIEWPORT vp{0, 0, float(w), float(h), 0, 1};
        context->OMSetRenderTargets(1, &target, nullptr);
        context->RSSetViewports(1, &vp);
        context->VSSetShader(vs.get(), nullptr, 0);
        context->PSSetShader(ps.get(), nullptr, 0);
        context->PSSetConstantBuffers(0, 1, &buffer);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->Draw(3, 0);
        chain->Present(0, exclusive ? 0 : DXGI_PRESENT_ALLOW_TEARING);
        const double t = nowMs();
        stamps.push_back(t);
        if (t - start > 2000) times.push_back(t - last);      // ignore the first 2 seconds
        last = t;
    }
    g_quit = true;
    if (sound.joinable()) sound.join();
    if (exclusive) chain->SetFullscreenState(FALSE, nullptr);

    if (!log.empty()) {
        FILE* f = nullptr;
        if (_wfopen_s(&f, log.c_str(), L"w") == 0 && f) {
            for (double t : stamps) fprintf(f, "%.3f\n", t);
            fclose(f);
        }
    }
    double sum = 0;
    for (double t : times) sum += t;
    std::sort(times.begin(), times.end(), std::greater<>());
    const size_t worst = std::max<size_t>(1, times.size() / 100);
    double worstSum = 0;
    for (size_t i = 0; i < worst; ++i) worstSum += times[i];
    printf("%.1f avg fps, %.1f fps 1%% low, longest frame %.1f ms, %zu frames\n", 1000.0 * times.size() / sum,
           1000.0 * worst / worstSum, times.front(), times.size());
    return 0;
}

int wmain(int argc, wchar_t** argv) {
    try { return run(argc, argv); }
    catch (const winrt::hresult_error& e) { printf("FAILED: 0x%08X %ls\n", unsigned(e.code()), e.message().c_str()); }
    return 1;
}
