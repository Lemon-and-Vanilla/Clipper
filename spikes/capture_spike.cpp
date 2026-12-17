// Milestone 0 test: capture a window or monitor, encode it on the GPU, write an MP4, report what happened.
//
//   capture_spike --foreground 5          capture whatever window is in front after 5 seconds
//   capture_spike --exe mpv.exe           capture the main window of a running program
//   capture_spike --monitor 0             capture a whole monitor
//   options: --seconds 10  --out clip.mp4 (omit to discard the video)  --limit-us 9000 (0 = no limit)

#include <windows.h>
#include <unknwn.h>
#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <timeapi.h>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <winrt/Windows.Security.Authorization.AppCapabilityAccess.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>

#pragma warning(push, 0)
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <libavutil/opt.h>
}
#pragma warning(pop)

#include <algorithm>
#include <cstdio>
#include <deque>
#include <stdexcept>
#include <string>
#include <vector>

namespace wf = winrt::Windows::Foundation;
namespace wgc = winrt::Windows::Graphics::Capture;
namespace wgdx = winrt::Windows::Graphics::DirectX;
using winrt::check_hresult;
using winrt::com_ptr;

static void checkAv(int code, const char* what) {
    if (code >= 0) return;
    char text[AV_ERROR_MAX_STRING_SIZE]{};
    av_strerror(code, text, sizeof text);
    throw std::runtime_error(std::string(what) + ": " + text);
}

static double qpcMs() {
    static const double freq = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return double(f.QuadPart); }();
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return now.QuadPart * 1000.0 / freq;
}

static std::wstring exeName(HWND hwnd) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    std::wstring path(MAX_PATH, 0);
    DWORD len = MAX_PATH;
    // Limited rights only: this is all the real app will ever request from a game process.
    winrt::handle process{OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)};
    if (!process || !QueryFullProcessImageNameW(process.get(), 0, path.data(), &len)) return L"(unknown)";
    path.resize(len);
    return path.substr(path.find_last_of(L'\\') + 1);
}

static HWND findByExe(const std::wstring& exe) {
    struct Search { const std::wstring& exe; HWND best; LONG area; } search{exe, nullptr, 0};
    EnumWindows([](HWND hwnd, LPARAM p) -> BOOL {
        auto& s = *reinterpret_cast<Search*>(p);
        if (!IsWindowVisible(hwnd) || _wcsicmp(exeName(hwnd).c_str(), s.exe.c_str()) != 0) return TRUE;
        RECT r{};
        GetClientRect(hwnd, &r);
        if (r.right * r.bottom > s.area) { s.best = hwnd; s.area = r.right * r.bottom; }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&search));
    return search.best;
}

struct Options {
    std::wstring exe;
    int foregroundDelay = -1, monitor = -1, seconds = 10;
    std::string out;
    bool checkLuma = true, priority = false;
    bool duplication = false;   // --dup: use Desktop Duplication on the main monitor instead of Windows Graphics Capture
    int queue = 2;        // frames allowed to wait in line. 0 = always take the newest, which stutters on 60 fps games.
    std::string stage = "encode", preset = "p4";   // stage: capture, convert or encode
    int bframes = 2, batch = 1;   // batch: how many frames to process per GPU visit
    int limitUs = 9000;   // 0 = no limit. 16000 skips frames on a 200 Hz monitor; 9000 gave no repeats.
};

static Options parse(int argc, wchar_t** argv) {
    Options o;
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        auto next = [&] { if (++i >= argc) throw std::runtime_error("missing option value"); return std::wstring(argv[i]); };
        if (a == L"--exe") o.exe = next();
        else if (a == L"--foreground") o.foregroundDelay = std::stoi(next());
        else if (a == L"--monitor") o.monitor = std::stoi(next());
        else if (a == L"--seconds") o.seconds = std::stoi(next());
        else if (a == L"--out") o.out = winrt::to_string(next());
        else if (a == L"--stage") o.stage = winrt::to_string(next());
        else if (a == L"--preset") o.preset = winrt::to_string(next());
        else if (a == L"--bframes") o.bframes = std::stoi(next());
        else if (a == L"--dup") o.duplication = true;
        else if (a == L"--batch") o.batch = std::stoi(next());
        else if (a == L"--no-luma") o.checkLuma = false;
        else if (a == L"--priority") o.priority = true;
        else if (a == L"--queue") o.queue = std::stoi(next());
        else if (a == L"--limit-us") o.limitUs = std::stoi(next());
        else throw std::runtime_error("unknown option: " + winrt::to_string(a));
    }
    return o;
}

// Converts BGRA capture textures to NV12 on the GPU's fixed-function video hardware.
class Converter {
public:
    Converter(ID3D11Device* device, ID3D11DeviceContext* context, UINT w, UINT h) : width(w), height(h) {
        check_hresult(device->QueryInterface(videoDevice.put()));
        check_hresult(context->QueryInterface(videoContext.put()));
        D3D11_VIDEO_PROCESSOR_CONTENT_DESC desc{D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE, {60, 1}, w, h, {60, 1}, w, h,
                                                D3D11_VIDEO_USAGE_OPTIMAL_SPEED};
        check_hresult(videoDevice->CreateVideoProcessorEnumerator(&desc, enumerator.put()));
        check_hresult(videoDevice->CreateVideoProcessor(enumerator.get(), 0, processor.put()));
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE in{}, out{};
        out.YCbCr_Matrix = 1;                                                  // BT.709
        out.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
        videoContext->VideoProcessorSetStreamColorSpace(processor.get(), 0, &in);
        videoContext->VideoProcessorSetOutputColorSpace(processor.get(), &out);
        videoContext->VideoProcessorSetStreamAutoProcessingMode(processor.get(), 0, FALSE);
    }

    void run(ID3D11Texture2D* source, RECT content, ID3D11Texture2D* target, UINT targetSlice) {
        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC inDesc{};
        inDesc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
        com_ptr<ID3D11VideoProcessorInputView> inView;
        check_hresult(videoDevice->CreateVideoProcessorInputView(source, enumerator.get(), &inDesc, inView.put()));

        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC outDesc{};
        outDesc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2DARRAY;
        outDesc.Texture2DArray = {0, targetSlice, 1};
        com_ptr<ID3D11VideoProcessorOutputView> outView;
        check_hresult(videoDevice->CreateVideoProcessorOutputView(target, enumerator.get(), &outDesc, outView.put()));

        videoContext->VideoProcessorSetStreamSourceRect(processor.get(), 0, TRUE, &content);
        D3D11_VIDEO_PROCESSOR_STREAM stream{};
        stream.Enable = TRUE;
        stream.pInputSurface = inView.get();
        check_hresult(videoContext->VideoProcessorBlt(processor.get(), outView.get(), 0, 1, &stream));
    }

    UINT width, height;

private:
    com_ptr<ID3D11VideoDevice> videoDevice;
    com_ptr<ID3D11VideoContext> videoContext;
    com_ptr<ID3D11VideoProcessorEnumerator> enumerator;
    com_ptr<ID3D11VideoProcessor> processor;
};

// Samples brightness without ever waiting for the GPU: copy now, read the copy on a later frame once it is ready.
struct LumaProbe {
    com_ptr<ID3D11Texture2D> staging;
    bool pending = false;

    void request(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Texture2D* nv12, UINT slice) {
        if (pending) return;
        if (!staging) {
            D3D11_TEXTURE2D_DESC desc{};
            nv12->GetDesc(&desc);
            desc.ArraySize = 1;
            desc.Usage = D3D11_USAGE_STAGING;
            desc.BindFlags = desc.MiscFlags = 0;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            check_hresult(device->CreateTexture2D(&desc, nullptr, staging.put()));
        }
        context->CopySubresourceRegion(staging.get(), 0, 0, 0, 0, nv12, slice, nullptr);
        pending = true;
    }

    bool read(ID3D11DeviceContext* context, double& mean, int& peak) {
        D3D11_MAPPED_SUBRESOURCE map{};
        if (!pending || FAILED(context->Map(staging.get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &map))) return false;
        D3D11_TEXTURE2D_DESC desc{};
        staging->GetDesc(&desc);
        double sum = 0;
        size_t count = 0;
        peak = 0;
        for (UINT y = 0; y < desc.Height; y += 16)
            for (UINT x = 0; x < desc.Width; x += 16, ++count) {
                int v = static_cast<const uint8_t*>(map.pData)[y * map.RowPitch + x];
                sum += v;
                peak = std::max(peak, v);
            }
        context->Unmap(staging.get(), 0);
        pending = false;
        mean = sum / double(count);
        return true;
    }
};
static int run(int argc, wchar_t** argv) {
    const Options opt = parse(argc, argv);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    // --- Pick the target ---
    auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
    wgc::GraphicsCaptureItem item{nullptr};
    if (opt.monitor >= 0) {
        std::vector<HMONITOR> monitors;
        EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR m, HDC, LPRECT, LPARAM p) -> BOOL {
            reinterpret_cast<std::vector<HMONITOR>*>(p)->push_back(m);
            return TRUE;
        }, reinterpret_cast<LPARAM>(&monitors));
        if (opt.monitor >= int(monitors.size())) throw std::runtime_error("no such monitor");
        check_hresult(interop->CreateForMonitor(monitors[opt.monitor], winrt::guid_of<wgc::GraphicsCaptureItem>(), winrt::put_abi(item)));
        printf("target:            monitor %d\n", opt.monitor);
    } else {
        HWND hwnd = nullptr;
        if (opt.foregroundDelay >= 0) {
            printf("Switch to your game now. Capturing in %d seconds...\n", opt.foregroundDelay);
            fflush(stdout);
            Sleep(opt.foregroundDelay * 1000);
            hwnd = GetForegroundWindow();
        } else hwnd = findByExe(opt.exe);
        if (!hwnd) throw std::runtime_error("no matching window");
        QUERY_USER_NOTIFICATION_STATE state{};
        SHQueryUserNotificationState(&state);
        wchar_t cls[128]{};
        GetClassNameW(hwnd, cls, 128);
        printf("target:            %ls (window class %ls)\n", exeName(hwnd).c_str(), cls);
        printf("exclusive screen:  %s\n", state == QUNS_RUNNING_D3D_FULL_SCREEN ? "YES" : "no");
        HRESULT hr = interop->CreateForWindow(hwnd, winrt::guid_of<wgc::GraphicsCaptureItem>(), winrt::put_abi(item));
        if (FAILED(hr)) { printf("RESULT: Windows refused to capture this window (0x%08lX)\n", hr); return 2; }
    }

    // --- GPU device, shared by capture, conversion and encoding ---
    com_ptr<ID3D11Device> device;
    com_ptr<ID3D11DeviceContext> context;
    check_hresult(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                    D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0,
                                    D3D11_SDK_VERSION, device.put(), nullptr, context.put()));
    context.as<ID3D11Multithread>()->SetMultithreadProtected(TRUE);
    if (opt.priority) {
        // Ask Windows to schedule our tiny GPU jobs ahead of the game's. 4 = high. May need admin rights.
        using SetClass = LONG(WINAPI*)(HANDLE, int);
        auto setClass = reinterpret_cast<SetClass>(reinterpret_cast<void*>(GetProcAddress(LoadLibraryW(L"gdi32.dll"), "D3DKMTSetProcessSchedulingPriorityClass")));
        const LONG status = setClass ? setClass(GetCurrentProcess(), 4) : -1;
        const HRESULT thread = device.as<IDXGIDevice>()->SetGPUThreadPriority(7);
        printf("gpu priority:      process 0x%08lX, thread 0x%08lX (0 = accepted)\n", status, thread);
    }
    winrt::com_ptr<::IInspectable> inspectable;
    check_hresult(CreateDirect3D11DeviceFromDXGIDevice(device.as<IDXGIDevice>().get(), inspectable.put()));
    auto winrtDevice = inspectable.as<wgdx::Direct3D11::IDirect3DDevice>();

    // --- Capture session ---
    auto size = item.Size();
    const UINT width = UINT(size.Width) & ~1u, height = UINT(size.Height) & ~1u;
    printf("size:              %ux%u\n", width, height);
    auto pool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(
        winrtDevice, wgdx::DirectXPixelFormat::B8G8R8A8UIntNormalized, 3 + opt.queue + opt.batch * 2, size);
    auto session = pool.CreateCaptureSession(item);

    const wchar_t* sessionType = L"Windows.Graphics.Capture.GraphicsCaptureSession";
    auto has = [&](const wchar_t* name) { return wf::Metadata::ApiInformation::IsPropertyPresent(sessionType, name); };
    if (has(L"IsBorderRequired")) {
        auto status = wgc::GraphicsCaptureAccess::RequestAccessAsync(wgc::GraphicsCaptureAccessKind::Borderless).get();
        session.IsBorderRequired(false);
        printf("border removal:    access status %d (4 = allowed), border required now: %s\n", int(status),
               session.IsBorderRequired() ? "YES" : "no");
    } else printf("border removal:    not supported by this Windows\n");
    if (opt.limitUs > 0 && has(L"MinUpdateInterval")) {
        session.MinUpdateInterval(std::chrono::microseconds(opt.limitUs));
        printf("rate limit:        %d us, accepted by Windows\n", opt.limitUs);
    } else printf("rate limit:        off\n");

    // --- Encoder ---
    AVBufferRef* hwDevice = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
    auto* d3dContext = static_cast<AVD3D11VADeviceContext*>(reinterpret_cast<AVHWDeviceContext*>(hwDevice->data)->hwctx);
    device.copy_to(&d3dContext->device);
    checkAv(av_hwdevice_ctx_init(hwDevice), "GPU device");
    AVBufferRef* hwFrames = av_hwframe_ctx_alloc(hwDevice);
    auto* frames = reinterpret_cast<AVHWFramesContext*>(hwFrames->data);
    frames->format = AV_PIX_FMT_D3D11;
    frames->sw_format = AV_PIX_FMT_NV12;
    frames->width = int(width);
    frames->height = int(height);
    static_cast<AVD3D11VAFramesContext*>(frames->hwctx)->BindFlags = D3D11_BIND_RENDER_TARGET;
    checkAv(av_hwframe_ctx_init(hwFrames), "GPU frame pool");

    const AVCodec* codec = avcodec_find_encoder_by_name("h264_nvenc");
    AVCodecContext* enc = avcodec_alloc_context3(codec);
    enc->width = int(width);
    enc->height = int(height);
    enc->time_base = {1, 60};
    enc->framerate = {60, 1};
    enc->pix_fmt = AV_PIX_FMT_D3D11;
    enc->hw_frames_ctx = av_buffer_ref(hwFrames);
    enc->bit_rate = 30'000'000;
    enc->rc_max_rate = 45'000'000;
    enc->gop_size = 60;
    enc->max_b_frames = opt.bframes;
    enc->color_range = AVCOL_RANGE_MPEG;
    enc->colorspace = AVCOL_SPC_BT709;
    enc->color_primaries = AVCOL_PRI_BT709;
    enc->color_trc = AVCOL_TRC_BT709;
    enc->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    av_opt_set(enc->priv_data, "preset", opt.preset.c_str(), 0);
    av_opt_set(enc->priv_data, "rc", "vbr", 0);
    checkAv(avcodec_open2(enc, codec, nullptr), "NVENC");

    AVFormatContext* mux = nullptr;
    AVStream* stream = nullptr;
    if (!opt.out.empty()) {
        checkAv(avformat_alloc_output_context2(&mux, nullptr, "mp4", opt.out.c_str()), "MP4");
        stream = avformat_new_stream(mux, nullptr);
        checkAv(avcodec_parameters_from_context(stream->codecpar, enc), "stream");
        checkAv(avio_open(&mux->pb, opt.out.c_str(), AVIO_FLAG_WRITE), "output file");
        checkAv(avformat_write_header(mux, nullptr), "MP4 header");
        stream->avg_frame_rate = {60, 1};
    }
    int64_t bytes = 0;
    AVPacket* packet = av_packet_alloc();
    auto drain = [&] {
        while (true) {
            int r = avcodec_receive_packet(enc, packet);
            if (r == AVERROR(EAGAIN) || r == AVERROR_EOF) return;
            checkAv(r, "encode");
            bytes += packet->size;
            if (mux) {
                av_packet_rescale_ts(packet, enc->time_base, stream->time_base);
                checkAv(av_interleaved_write_frame(mux, packet), "write");
            } else av_packet_unref(packet);
        }
    };

    // --- Run: one encoded frame every 1/60 s, taking the newest captured frame ---
    Converter convert(device.get(), context.get(), width, height);
    winrt::handle timer{CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS)};
    com_ptr<IDXGIOutputDuplication> dup;
    if (opt.duplication) {
        com_ptr<IDXGIAdapter> adapter;
        com_ptr<IDXGIOutput> output;
        check_hresult(device.as<IDXGIDevice>()->GetAdapter(adapter.put()));
        check_hresult(adapter->EnumOutputs(0, output.put()));
        check_hresult(output.as<IDXGIOutput1>()->DuplicateOutput(device.get(), dup.put()));
    } else session.StartCapture();
    struct Captured {
        com_ptr<ID3D11Texture2D> texture;
        double stamp;
        winrt::Windows::Graphics::SizeInt32 content;
        wgc::Direct3D11CaptureFrame frame{nullptr};
    };
    std::vector<com_ptr<ID3D11Texture2D>> spare;
    auto release = [&](Captured& c) { if (c.frame) c.frame.Close(); else spare.push_back(c.texture); };
    std::deque<Captured> waiting;
    auto collect = [&](int& arrived) {
        if (!dup) {
            while (auto f = pool.TryGetNextFrame()) {
                com_ptr<ID3D11Texture2D> texture;
                check_hresult(f.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>()
                                  ->GetInterface(winrt::guid_of<ID3D11Texture2D>(), texture.put_void()));
                waiting.push_back({texture, f.SystemRelativeTime().count() / 10000.0, f.ContentSize(), f});
                ++arrived;
            }
            return;
        }
        DXGI_OUTDUPL_FRAME_INFO info{};
        com_ptr<IDXGIResource> resource;
        if (FAILED(dup->AcquireNextFrame(0, &info, resource.put()))) return;
        if (info.LastPresentTime.QuadPart) {
            auto source = resource.as<ID3D11Texture2D>();
            com_ptr<ID3D11Texture2D> copy;
            if (!spare.empty()) { copy = spare.back(); spare.pop_back(); }
            else {
                D3D11_TEXTURE2D_DESC td{};
                source->GetDesc(&td);
                td.MiscFlags = 0;
                td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
                check_hresult(device->CreateTexture2D(&td, nullptr, copy.put()));
            }
            context->CopyResource(copy.get(), source.get());
            context->Flush();
            LARGE_INTEGER f;
            QueryPerformanceFrequency(&f);
            waiting.push_back({copy, info.LastPresentTime.QuadPart * 1000.0 / double(f.QuadPart), size});
            ++arrived;
        }
        dup->ReleaseFrame();
    };
    AVFrame* last = nullptr;
    int fresh = 0, repeated = 0, arrived = 0, resized = 0, waitedForFirst = 0;
    double worstLate = 0, workTotal = 0, workMax = 0, lastStamp = 0, worstGap = 0;
    LumaProbe probe;
    std::vector<double> means;
    int peakAll = 0;
    FILETIME created, exited, kernel0, user0, kernel1, user1;
    GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel0, &user0);
    const double start = qpcMs();
    const int total = opt.seconds * 60;
    for (int i = 0; i < total; ++i) {
        const double due = start + i * 1000.0 / 60;
        if (double wait = due - qpcMs(); wait > 0) {
            LARGE_INTEGER rel;
            rel.QuadPart = -int64_t(wait * 10000);
            SetWaitableTimer(timer.get(), &rel, 0, nullptr, nullptr, FALSE);
            WaitForSingleObject(timer.get(), INFINITE);
        }
        const double begin = qpcMs();
        worstLate = std::max(worstLate, begin - due);
        collect(arrived);
        if (i % opt.batch != opt.batch - 1) continue;

        // One GPU visit: convert everything first, then hand it all to the encoder.
        std::vector<std::pair<AVFrame*, int>> ready;
        for (int tick = i - opt.batch + 1; tick <= i; ++tick) {
        const int remaining = i - tick;

        Captured newest{};
        while (int(waiting.size()) > remaining + std::max(1, opt.queue)) { release(waiting.front()); waiting.pop_front(); }
        if (!waiting.empty()) { newest = waiting.front(); waiting.pop_front(); }
        if (newest.texture) {
            auto content = newest.content;
            if (content != size) { size = content; ++resized; }
            auto texture = newest.texture;
            AVFrame* frame = av_frame_alloc();
            checkAv(av_hwframe_get_buffer(hwFrames, frame, 0), "frame buffer");
            D3D11_TEXTURE2D_DESC td{};
            texture->GetDesc(&td);
            RECT rect{0, 0, std::min<LONG>(content.Width, td.Width), std::min<LONG>(content.Height, td.Height)};
            auto* nv12 = reinterpret_cast<ID3D11Texture2D*>(frame->data[0]);
            const UINT slice = UINT(reinterpret_cast<intptr_t>(frame->data[1]));
            if (opt.stage != "capture") convert.run(texture.get(), rect, nv12, slice);
            const double stamp = newest.stamp;
            if (lastStamp > 0) worstGap = std::max(worstGap, stamp - lastStamp);
            lastStamp = stamp;
            release(newest);
            av_frame_free(&last);
            last = frame;
            ++fresh;
            if (opt.checkLuma && fresh % 60 == 1) probe.request(device.get(), context.get(), nv12, slice);
        } else if (last) ++repeated;
        else { ++waitedForFirst; continue; }

        double mean; int peak;
        if (probe.read(context.get(), mean, peak)) { means.push_back(mean); peakAll = std::max(peakAll, peak); }
        AVFrame* ref = av_frame_clone(last);
        ref->pts = tick;
        ready.emplace_back(ref, tick);
        }
        for (auto& [frame, tick] : ready) {
            if (opt.stage == "encode") {
                checkAv(avcodec_send_frame(enc, frame), "send frame");
                drain();
            }
            av_frame_free(&frame);
        }
        if (opt.stage != "encode") context->Flush();
        const double work = qpcMs() - begin;
        workTotal += work;
        workMax = std::max(workMax, work);
    }
    printf("phase:             %.3f %.3f\n", start, qpcMs());
    GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel1, &user1);
    avcodec_send_frame(enc, nullptr);
    drain();
    waiting.clear();
    session.Close();
    pool.Close();
    if (mux) { av_write_trailer(mux); avio_closep(&mux->pb); avformat_free_context(mux); }

    // --- Report ---
    auto ft = [](FILETIME t) { return (uint64_t(t.dwHighDateTime) << 32 | t.dwLowDateTime) / 10000.0; };
    const double cpuMs = ft(kernel1) - ft(kernel0) + ft(user1) - ft(user0);
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    const int encoded = fresh + repeated;
    printf("frames:            %d of %d encoded (%d new, %d repeats, %d before first picture)\n", encoded, total, fresh, repeated, waitedForFirst);
    printf("windows delivered: %.1f frames per second\n", arrived / double(opt.seconds));
    printf("longest gap:       %.1f ms between new pictures\n", worstGap);
    printf("timer lateness:    %.2f ms worst\n", worstLate);
    printf("work per frame:    %.2f ms average, %.2f ms worst\n", workTotal / std::max(encoded, 1), workMax);
    printf("cpu:               %.2f%% of the whole CPU\n", cpuMs / (opt.seconds * 10.0) / si.dwNumberOfProcessors);
    printf("bitrate:           %.1f Mbps\n", bytes * 8.0 / opt.seconds / 1e6);
    printf("size changes:      %d\n", resized);
    printf("brightness:        average");
    for (double m : means) printf(" %.0f", m);
    printf(", peak %d (16 = black)\n", peakAll);
    if (encoded == 0) { printf("RESULT: no picture at all\n"); return 3; }
    // Judge by average, not peak: a small overlay popup on a black game would fool a peak check.
    if (opt.checkLuma && std::count_if(means.begin(), means.end(), [](double m) { return m < 18; }) * 2 > std::ptrdiff_t(means.size())) { printf("RESULT: captured, but BLACK\n"); return 4; }
    printf("RESULT: OK\n");
    return 0;
}

int wmain(int argc, wchar_t** argv) {
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    try { return run(argc, argv); }
    catch (const winrt::hresult_error& e) { printf("FAILED: 0x%08X %ls\n", unsigned(e.code()), e.message().c_str()); }
    catch (const std::exception& e) { printf("FAILED: %s\n", e.what()); }
    return 1;
}
