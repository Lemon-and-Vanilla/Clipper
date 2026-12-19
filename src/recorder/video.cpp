#include "video.h"

#include <algorithm>

#include <dwmapi.h>
#include <dxgi1_2.h>

#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Security.Authorization.AppCapabilityAccess.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>

namespace wf = winrt::Windows::Foundation;
namespace wg = winrt::Windows::Graphics;
namespace wgc = wg::Capture;
namespace wgdx = wg::DirectX;

namespace {

constexpr double kStep = 1000.0 / 60;
constexpr double kDelay = 40;               // wait this long past a step so late frames can still be lined up
constexpr int kMaxWidth = 4096;             // H.264 hardware limit

com_ptr<ID3D11Texture2D> textureOf(const wgc::Direct3D11CaptureFrame& frame) {
    com_ptr<ID3D11Texture2D> texture;
    check_hresult(frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>()
                      ->GetInterface(winrt::guid_of<ID3D11Texture2D>(), texture.put_void()));
    return texture;
}

wgc::GraphicsCaptureItem itemFor(const Target& target) {
    auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
    wgc::GraphicsCaptureItem item{nullptr};
    check_hresult(target.window
        ? interop->CreateForWindow(target.window, winrt::guid_of<wgc::GraphicsCaptureItem>(), winrt::put_abi(item))
        : interop->CreateForMonitor(target.monitor, winrt::guid_of<wgc::GraphicsCaptureItem>(), winrt::put_abi(item)));
    return item;
}

struct Device {
    com_ptr<ID3D11Device> d3d;
    com_ptr<ID3D11DeviceContext> context;
    wgdx::Direct3D11::IDirect3DDevice winrt{nullptr};
    UINT vendor = 0;

    // No adapter: Windows' own pick. Some laptops pick the Intel chip even when an NVIDIA or AMD one has the encoder.
    explicit Device(IDXGIAdapter* chosen = nullptr, bool software = false) {
        check_hresult(D3D11CreateDevice(chosen, chosen ? D3D_DRIVER_TYPE_UNKNOWN : software ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                        D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0,
                                        D3D11_SDK_VERSION, d3d.put(), nullptr, context.put()));
        context.as<ID3D11Multithread>()->SetMultithreadProtected(TRUE);
        com_ptr<::IInspectable> inspectable;
        check_hresult(CreateDirect3D11DeviceFromDXGIDevice(d3d.as<IDXGIDevice>().get(), inspectable.put()));
        winrt = inspectable.as<wgdx::Direct3D11::IDirect3DDevice>();
        com_ptr<IDXGIAdapter> adapter;
        DXGI_ADAPTER_DESC desc{};
        check_hresult(d3d.as<IDXGIDevice>()->GetAdapter(adapter.put()));
        check_hresult(adapter->GetDesc(&desc));
        vendor = desc.VendorId;
        logLine("gpu: %ls", desc.Description);
    }
};

// One running capture of a window or monitor.
class Capture {
public:
    Capture(Device& device, const Target& target, int buffers) : buffers(buffers), winrtDevice(device.winrt), item(itemFor(target)) {
        size = item.Size();
        if (size.Width < 2 || size.Height < 2) throw std::runtime_error("the window has no size yet");
        pool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(winrtDevice, wgdx::DirectXPixelFormat::B8G8R8A8UIntNormalized, buffers, size);
        session = pool.CreateCaptureSession(item);
        const wchar_t* type = L"Windows.Graphics.Capture.GraphicsCaptureSession";
        auto has = [&](const wchar_t* name) { return wf::Metadata::ApiInformation::IsPropertyPresent(type, name); };
        if (has(L"IsBorderRequired")) {
            wgc::GraphicsCaptureAccess::RequestAccessAsync(wgc::GraphicsCaptureAccessKind::Borderless).get();
            session.IsBorderRequired(false);
        }
        // 12 ms keeps every frame of a 60 fps game while skipping most of what a 200 fps game draws.
        if (has(L"MinUpdateInterval")) session.MinUpdateInterval(std::chrono::milliseconds(12));
        closedToken = item.Closed([this](auto&&, auto&&) { closed = true; });
        session.StartCapture();
    }
    ~Capture() {
        item.Closed(closedToken);
        session.Close();
        pool.Close();
    }
    wgc::Direct3D11CaptureFrame next() { return pool.TryGetNextFrame(); }
    void resize(wg::SizeInt32 to) {
        size = to;
        pool.Recreate(winrtDevice, wgdx::DirectXPixelFormat::B8G8R8A8UIntNormalized, buffers, size);
    }
    wg::SizeInt32 size{};
    std::atomic<bool> closed{false};

private:
    int buffers;
    wgdx::Direct3D11::IDirect3DDevice winrtDevice{nullptr};
    wgc::GraphicsCaptureItem item{nullptr};
    wgc::Direct3D11CaptureFramePool pool{nullptr};
    wgc::GraphicsCaptureSession session{nullptr};
    winrt::event_token closedToken;
};

// BGRA screen picture -> NV12 for the encoder, on the GPU. Keeps the picture's shape if the window changes size.
class Converter {
public:
    Converter(Device& device, UINT inW, UINT inH, UINT outW, UINT outH) : outW(outW), outH(outH) {
        videoDevice = device.d3d.as<ID3D11VideoDevice>();
        videoContext = device.context.as<ID3D11VideoContext>();
        D3D11_VIDEO_PROCESSOR_CONTENT_DESC desc{D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE, {60, 1}, inW, inH, {60, 1}, outW, outH,
                                                D3D11_VIDEO_USAGE_OPTIMAL_SPEED};
        check_hresult(videoDevice->CreateVideoProcessorEnumerator(&desc, enumerator.put()));
        check_hresult(videoDevice->CreateVideoProcessor(enumerator.get(), 0, processor.put()));
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE in{}, out{};
        out.YCbCr_Matrix = 1;                                                  // BT.709
        out.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
        videoContext->VideoProcessorSetStreamColorSpace(processor.get(), 0, &in);
        videoContext->VideoProcessorSetOutputColorSpace(processor.get(), &out);
        videoContext->VideoProcessorSetStreamAutoProcessingMode(processor.get(), 0, FALSE);
        D3D11_VIDEO_COLOR black{};
        black.RGBA = {0, 0, 0, 1};
        videoContext->VideoProcessorSetOutputBackgroundColor(processor.get(), FALSE, &black);
    }

    void run(ID3D11Texture2D* source, RECT from, ID3D11Texture2D* target, UINT slice) {
        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC inDesc{};
        inDesc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
        com_ptr<ID3D11VideoProcessorInputView> inView;
        check_hresult(videoDevice->CreateVideoProcessorInputView(source, enumerator.get(), &inDesc, inView.put()));
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC outDesc{};
        outDesc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2DARRAY;
        outDesc.Texture2DArray = {0, slice, 1};
        com_ptr<ID3D11VideoProcessorOutputView> outView;
        check_hresult(videoDevice->CreateVideoProcessorOutputView(target, enumerator.get(), &outDesc, outView.put()));

        const double w = from.right - from.left, h = from.bottom - from.top;
        const double scale = std::min(outW / w, outH / h);
        LONG dw = LONG(w * scale + 0.5), dh = LONG(h * scale + 0.5);
        if (std::abs(dw - LONG(outW)) <= 2) dw = LONG(outW);                   // rounding to even sizes isn't a shape change
        if (std::abs(dh - LONG(outH)) <= 2) dh = LONG(outH);
        const LONG x = (LONG(outW) - dw) / 2, y = (LONG(outH) - dh) / 2;
        const RECT to{x, y, x + dw, y + dh};
        videoContext->VideoProcessorSetStreamSourceRect(processor.get(), 0, TRUE, &from);
        videoContext->VideoProcessorSetStreamDestRect(processor.get(), 0, TRUE, &to);
        D3D11_VIDEO_PROCESSOR_STREAM stream{};
        stream.Enable = TRUE;
        stream.pInputSurface = inView.get();
        check_hresult(videoContext->VideoProcessorBlt(processor.get(), outView.get(), 0, 1, &stream));
    }

private:
    UINT outW, outH;
    com_ptr<ID3D11VideoDevice> videoDevice;
    com_ptr<ID3D11VideoContext> videoContext;
    com_ptr<ID3D11VideoProcessorEnumerator> enumerator;
    com_ptr<ID3D11VideoProcessor> processor;
};

// The graphics card's own video encoder.
// The graphics chips, those that usually have an encoder first.
std::vector<com_ptr<IDXGIAdapter1>> hardwareAdapters() {
    std::vector<com_ptr<IDXGIAdapter1>> found;
    com_ptr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(factory.put())))) return found;
    com_ptr<IDXGIAdapter1> adapter;
    for (UINT i = 0; factory->EnumAdapters1(i, adapter.put()) == S_OK; ++i, adapter = nullptr) {
        DXGI_ADAPTER_DESC1 desc{};
        adapter->GetDesc1(&desc);
        if (!(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) found.push_back(adapter);
    }
    auto rank = [](const com_ptr<IDXGIAdapter1>& a) { DXGI_ADAPTER_DESC1 d{}; a->GetDesc1(&d); return d.VendorId == 0x10DE || d.VendorId == 0x1002 ? 0 : 1; };
    std::stable_sort(found.begin(), found.end(), [&](auto& a, auto& b) { return rank(a) < rank(b); });
    return found;
}

class Encoder {
public:
    Encoder(Device& device, int width, int height, const VideoOptions& options) {
        BufferRef hw(av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA));
        auto* ctx = static_cast<AVD3D11VADeviceContext*>(reinterpret_cast<AVHWDeviceContext*>(hw->data)->hwctx);
        device.d3d.copy_to(&ctx->device);
        checkAv(av_hwdevice_ctx_init(hw.get()), "GPU device");
        frames.reset(av_hwframe_ctx_alloc(hw.get()));
        auto* fc = reinterpret_cast<AVHWFramesContext*>(frames->data);
        fc->format = AV_PIX_FMT_D3D11;
        fc->sw_format = AV_PIX_FMT_NV12;
        fc->width = width;
        fc->height = height;
        static_cast<AVD3D11VAFramesContext*>(fc->hwctx)->BindFlags = D3D11_BIND_RENDER_TARGET;
        checkAv(av_hwframe_ctx_init(frames.get()), "GPU frame pool");

        // About 30 Mbps at 2560x1080, in proportion for other sizes.
        const double mbps = options.megabitsPerSecond > 0 ? options.megabitsPerSecond
                                                         : std::clamp(width * height * 10.85 / 1e6, 10.0, 60.0);
        // Version 1 is tested on NVIDIA. The others share the path but stay experimental.
        std::vector<const char*> order{"h264_nvenc", "h264_amf", "h264_mf"};
        if (device.vendor == 0x1002) std::swap(order[0], order[1]);
        if (const char* only = getenv("CLIPPER_TEST_ENCODER")) order = {only};   // tests: try another encoder on this PC
        std::string problems;
        for (const char* name : order) {
            const AVCodec* encoder = avcodec_find_encoder_by_name(name);
            if (!encoder) continue;
            Codec c(avcodec_alloc_context3(encoder));
            c->width = width;
            c->height = height;
            c->time_base = {1, 60};
            c->framerate = {60, 1};
            c->pix_fmt = AV_PIX_FMT_D3D11;
            c->hw_frames_ctx = av_buffer_ref(frames.get());
            c->bit_rate = int64_t(mbps * 1e6);
            c->rc_max_rate = int64_t(mbps * 1.5e6);
            c->rc_buffer_size = int(mbps * 1.5e6);
            c->gop_size = 60;               // one keyframe a second: trimming without quality loss
            c->max_b_frames = 0;            // measured: B-frames don't change the FPS cost, and trimming is simpler without
            c->color_range = AVCOL_RANGE_MPEG;
            c->colorspace = AVCOL_SPC_BT709;
            c->color_primaries = AVCOL_PRI_BT709;
            c->color_trc = AVCOL_TRC_BT709;
            c->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
            if (std::string(name) == "h264_nvenc") {
                av_opt_set(c->priv_data, "preset", options.preset.c_str(), 0);
                av_opt_set(c->priv_data, "rc", "vbr", 0);
                av_opt_set(c->priv_data, "delay", "8", 0);
            }
            const int result = avcodec_open2(c.get(), encoder, nullptr);
            if (result >= 0) {
                logLine("encoder: %s %dx%d at %.0f Mbps", name, width, height, mbps);
                codec = std::move(c);
                break;
            }
            char text[AV_ERROR_MAX_STRING_SIZE]{};
            av_strerror(result, text, sizeof text);
            problems += std::string(name) + ": " + text + "  ";
        }
        if (!codec) throw std::runtime_error("No video encoder started. Clipper needs an NVIDIA or AMD graphics card, and this PC's isn't usable for it (" + problems + ")");
        Params params(avcodec_parameters_alloc(), AvDelete{});
        checkAv(avcodec_parameters_from_context(params.get(), codec.get()), "video format");
        format = {params, codec->time_base};
    }

    Frame newFrame() {
        Frame f(av_frame_alloc());
        checkAv(av_hwframe_get_buffer(frames.get(), f.get(), 0), "GPU frame");
        return f;
    }

    template <class Sink>
    void send(const AVFrame* frame, Sink&& sink) {
        checkAv(avcodec_send_frame(codec.get(), frame), "sending to the encoder");
        while (true) {
            Packet p(av_packet_alloc());
            const int r = avcodec_receive_packet(codec.get(), p.get());
            if (r == AVERROR(EAGAIN) || r == AVERROR_EOF) return;
            checkAv(r, "encoding");
            sink(std::move(p));
        }
    }

    StreamFormat format;

private:
    BufferRef frames;
    Codec codec;
};

// Samples brightness about once a second without ever waiting for the GPU.
class BrightnessProbe {
public:
    void request(Device& device, ID3D11Texture2D* nv12, UINT slice) {
        if (pending) return;
        D3D11_TEXTURE2D_DESC desc{};
        nv12->GetDesc(&desc);
        if (!staging || desc.Width != width || desc.Height != height) {
            width = desc.Width;
            height = desc.Height;
            desc.ArraySize = 1;
            desc.Usage = D3D11_USAGE_STAGING;
            desc.BindFlags = desc.MiscFlags = 0;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            staging = nullptr;
            check_hresult(device.d3d->CreateTexture2D(&desc, nullptr, staging.put()));
        }
        device.context->CopySubresourceRegion(staging.get(), 0, 0, 0, 0, nv12, slice, nullptr);
        pending = true;
    }
    bool read(Device& device, double& mean) {
        D3D11_MAPPED_SUBRESOURCE map{};
        if (!pending || FAILED(device.context->Map(staging.get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &map))) return false;
        // An average, not a peak: one bright overlay popup on a black game must still count as black.
        double sum = 0, count = 0;
        for (UINT y = 0; y < height; y += 16)
            for (UINT x = 0; x < width; x += 16, ++count) sum += static_cast<const uint8_t*>(map.pData)[y * map.RowPitch + x];
        device.context->Unmap(staging.get(), 0);
        pending = false;
        mean = sum / count;
        return true;
    }

private:
    com_ptr<ID3D11Texture2D> staging;
    UINT width = 0, height = 0;
    bool pending = false;
};

// The part of a captured window that holds the game itself, without title bar and borders.
RECT clientArea(HWND window, wg::SizeInt32 captured) {
    RECT all{0, 0, captured.Width, captured.Height}, frame{}, client{};
    POINT origin{};
    if (!GetClientRect(window, &client) || client.right < 2 || client.bottom < 2 || !ClientToScreen(window, &origin) ||
        FAILED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &frame, sizeof frame))) return all;
    RECT area{origin.x - frame.left, origin.y - frame.top, origin.x - frame.left + client.right, origin.y - frame.top + client.bottom};
    RECT result;
    if (!IntersectRect(&result, &area, &all) || result.right - result.left < 2 || result.bottom - result.top < 2) return all;
    return result;
}

void outputSize(const RECT& area, int& width, int& height) {
    double w = area.right - area.left, h = area.bottom - area.top;
    const double scale = std::min({1.0, kMaxWidth / w, kMaxWidth / h});
    width = std::max(160, int(w * scale) & ~1);
    height = std::max(90, int(h * scale) & ~1);
}

}  // namespace

struct VideoRecorder::Impl {
    Impl(VideoRecorder& owner, Target target, VideoOptions options, ReplayBuffer& buffer, double clockStart)
        : owner(owner), target(target), options(options), buffer(buffer), clockStart(clockStart) {}

    VideoRecorder& owner;
    Target target;
    VideoOptions options;
    ReplayBuffer& buffer;
    double clockStart;
    std::unique_ptr<Device> device;
    std::unique_ptr<Capture> capture;
    std::unique_ptr<Converter> converter;
    std::unique_ptr<Encoder> encoder;
    std::thread thread;
    std::atomic<bool> stopping{false}, wantMonitor{false};

    int width = 0, height = 0;
    RECT area{};
    double areaChanged = 0;
    bool reopenPending = false;   // switch the encoder to the new size with the next fresh picture
    Pacer<wgc::Direct3D11CaptureFrame> pacer;
    BrightnessProbe probe;
    bool probeFailed = false;                      // some drivers refuse its small copy: the picture-is-black check just stops
    Frame last;
    int64_t offset = 0;        // encoder frame number of its first frame, on the shared 60 fps grid

    RECT areaFor(wg::SizeInt32 size) const {
        return target.window && !owner.stats.usingMonitor ? clientArea(target.window, size) : RECT{0, 0, size.Width, size.Height};
    }

    void open() {
        const int buffers = int(std::ceil((options.batch * kStep + kDelay) / 12)) + 2;
        capture = std::make_unique<Capture>(*device, target, buffers);
        area = areaFor(capture->size);
        openEncoder();
    }

    void openEncoder() {
        outputSize(area, width, height);
        reopenPending = false;
        last.reset();
        encoder.reset();
        encoder = std::make_unique<Encoder>(*device, width, height, options);
        converter = std::make_unique<Converter>(*device, UINT(area.right - area.left), UINT(area.bottom - area.top), UINT(width), UINT(height));
        buffer.setFormat(kVideo, encoder->format);
        owner.stats.width = width;
        owner.stats.height = height;
    }

    void run() {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
        winrt::handle timer{CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS)};
        int64_t step = int64_t(std::ceil((nowMs() - clockStart) / kStep));
        double lastProbe = 0;
        std::vector<Frame> ready;
        auto close = [](wgc::Direct3D11CaptureFrame& f) { f.Close(); };

        while (!stopping) {
            const int64_t end = step + options.batch;
            const double wake = clockStart + double(end - 1) * kStep + kDelay;
            if (double wait = wake - nowMs(); wait > 0) {
                LARGE_INTEGER rel;
                rel.QuadPart = -int64_t(wait * 10000);
                SetWaitableTimer(timer.get(), &rel, 0, nullptr, nullptr, FALSE);
                WaitForSingleObject(timer.get(), 500);
            } else if (wait < -1000) {
                // The PC slept or froze. Skip the lost time instead of encoding it all at once.
                logLine("clock jumped %.0f ms", -wait);
                pacer.clear(close);
                step = int64_t(std::ceil((nowMs() - clockStart) / kStep));
                continue;
            }

            if (wantMonitor.exchange(false)) {
                pacer.clear(close);
                owner.stats.usingMonitor = true;
                capture = std::make_unique<Capture>(*device, Target{nullptr, MonitorFromWindow(target.window, MONITOR_DEFAULTTONEAREST)},
                                                    int(std::ceil((options.batch * kStep + kDelay) / 12)) + 2);
                area = areaFor(capture->size);
                openEncoder();
            }
            if (capture->closed || (target.window && !IsWindow(target.window))) { owner.stats.targetGone = true; break; }

            // During monitor fallback, freeze the picture whenever the game isn't in front, so other windows stay private.
            const bool hide = owner.stats.usingMonitor && target.window && GetForegroundWindow() != target.window;
            while (auto f = capture->next()) {
                ++owner.stats.delivered;
                const auto content = f.ContentSize();
                if (content.Width < 2 || content.Height < 2 || hide) { f.Close(); continue; }
                pacer.add(f.SystemRelativeTime().count() / 10000.0, f);
                if (content != capture->size) {                 // old frames stay valid; new ones come at the new size
                    capture->resize(content);
                    break;
                }
            }

            // One visit to the GPU: convert the whole batch, then hand it to the encoder.
            for (; step < end; ++step) {
                auto next = pacer.pick(clockStart + double(step) * kStep, close);
                if (next && reopenPending) {
                    // Only now, with a new picture to show at the new size. Switching earlier would leave nothing to
                    // repeat while the window stays still, and the recorder would stop as if it were stuck.
                    for (auto& frame : ready)
                        encoder->send(frame.get(), [&](Packet p) { const double t = clockStart + double(p->pts) * kStep; buffer.push(kVideo, t, std::move(p)); });
                    ready.clear();
                    area = areaFor(next->frame.ContentSize());   // the size it has now, in case it changed again
                    openEncoder();
                }
                if (next) {
                    const RECT now = areaFor(next->frame.ContentSize());
                    if (!EqualRect(&now, &area)) { area = now; areaChanged = nowMs(); }
                    auto texture = textureOf(next->frame);
                    D3D11_TEXTURE2D_DESC td{};
                    texture->GetDesc(&td);
                    RECT whole{0, 0, LONG(td.Width), LONG(td.Height)}, from;
                    if (IntersectRect(&from, &now, &whole)) {
                        Frame frame = encoder->newFrame();
                        auto* nv12 = reinterpret_cast<ID3D11Texture2D*>(frame->data[0]);
                        const UINT slice = UINT(reinterpret_cast<intptr_t>(frame->data[1]));
                        converter->run(texture.get(), from, nv12, slice);
                        if (!probeFailed && nowMs() - lastProbe > 1000) {
                            try { probe.request(*device, nv12, slice); } catch (const winrt::hresult_error& e) { probeFailed = true; logLine("brightness check off: %ls", e.message().c_str()); }
                            lastProbe = nowMs();
                        }
                        last = std::move(frame);
                        ++owner.stats.shown;
                        owner.stats.lastPicture = nowMs();
                    }
                    next->frame.Close();
                } else if (last) ++owner.stats.repeated;
                if (!last) continue;
                Frame ref(av_frame_clone(last.get()));
                ref->pts = step;
                ready.push_back(std::move(ref));
            }
            for (auto& frame : ready)
                encoder->send(frame.get(), [&](Packet p) { const double t = clockStart + double(p->pts) * kStep; buffer.push(kVideo, t, std::move(p)); });
            ready.clear();
            if (double mean; !probeFailed && probe.read(*device, mean)) owner.stats.brightness = mean;

            // A new window size is shown scaled at first. Once it has settled, switch to encoding at that size.
            if (areaChanged > 0 && nowMs() - areaChanged > 1500) {
                areaChanged = 0;
                int w, h;
                outputSize(area, w, h);
                if (w != width || h != height) {
                    logLine("new size %dx%d", w, h);
                    reopenPending = true;
                } else {
                    reopenPending = false;
                }
                if (!reopenPending) converter = std::make_unique<Converter>(*device, UINT(area.right - area.left), UINT(area.bottom - area.top), UINT(width), UINT(height));
            }
        }
        pacer.clear(close);
        // Flush what the encoder still holds, so the very last moments can be saved too.
        if (encoder) encoder->send(nullptr, [&](Packet p) { const double t = clockStart + double(p->pts) * kStep; buffer.push(kVideo, t, std::move(p)); });
    }
};

VideoRecorder::VideoRecorder(Target target, VideoOptions options, ReplayBuffer& buffer, double clockStart)
    : impl(std::make_unique<Impl>(*this, target, options, buffer, clockStart)) {}

VideoRecorder::~VideoRecorder() { stop(); }

void VideoRecorder::start() {
    // Windows' pick first. If no encoder opens on it, try the other graphics chips (a laptop's NVIDIA next to its Intel).
    std::string firstProblem, problem;
    auto attempt = [&](IDXGIAdapter* adapter, bool software) {
        try { impl->device = std::make_unique<Device>(adapter, software); impl->open(); return true; }
        catch (const winrt::hresult_error& e) { problem = utf8(e.message()); if (firstProblem.empty()) firstProblem = problem; }
        catch (const std::exception& e) { problem = e.what(); if (firstProblem.empty()) firstProblem = problem; }
        logLine("that graphics chip didn't work: %s", problem.c_str());
        impl->converter.reset(); impl->encoder.reset(); impl->capture.reset(); impl->device.reset();
        return false;
    };
    // Tests: start on a software device, which has no encoder, to play a laptop whose first chip is the wrong one.
    bool started = attempt(nullptr, getenv("CLIPPER_TEST_FIRST_SOFTWARE") != nullptr);
    if (!started) for (auto& adapter : hardwareAdapters()) if ((started = attempt(adapter.get(), false))) break;
    if (!started) throw std::runtime_error(firstProblem);
    impl->thread = std::thread([this] {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        try { impl->run(); }
        catch (const winrt::hresult_error& e) { failure = utf8(e.message()); failed = true; }
        catch (const std::exception& e) { failure = e.what(); failed = true; }
        if (failed) logLine("video stopped: %s", failure.c_str());
        stats.targetGone = stats.targetGone || failed;
    });
}

void VideoRecorder::stop() {
    impl->stopping = true;
    if (impl->thread.joinable()) impl->thread.join();
}

void VideoRecorder::switchToMonitor() { impl->wantMonitor = true; }

double monitorBrightness(HWND window) try {
    Device device;
    Capture capture(device, Target{nullptr, MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST)}, 2);
    for (int i = 0; i < 50; ++i) {
        if (auto f = capture.next()) {
            auto texture = textureOf(f);
            D3D11_TEXTURE2D_DESC desc{};
            texture->GetDesc(&desc);
            desc.Usage = D3D11_USAGE_STAGING;
            desc.BindFlags = desc.MiscFlags = 0;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            com_ptr<ID3D11Texture2D> staging;
            check_hresult(device.d3d->CreateTexture2D(&desc, nullptr, staging.put()));
            device.context->CopyResource(staging.get(), texture.get());
            D3D11_MAPPED_SUBRESOURCE map{};
            check_hresult(device.context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &map));
            double sum = 0, count = 0;
            for (UINT y = 0; y < desc.Height; y += 16)
                for (UINT x = 0; x < desc.Width; x += 16, ++count) {
                    const uint8_t* p = static_cast<const uint8_t*>(map.pData) + y * map.RowPitch + x * 4;
                    sum += 16 + (p[0] * 0.0722 + p[1] * 0.7152 + p[2] * 0.2126) * 219 / 255;   // same scale as video
                }
            device.context->Unmap(staging.get(), 0);
            return sum / count;
        }
        Sleep(20);
    }
    return -1;
} catch (...) { return -1; }
