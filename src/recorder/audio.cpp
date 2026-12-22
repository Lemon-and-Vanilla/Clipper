#include "audio.h"
#include "resampler.h"
#include "../common/process.h"

#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <audiopolicy.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <ks.h>
#include <ksmedia.h>
#include <initguid.h>
#include <propsys.h>
#include <functiondiscoverykeys_devpkey.h>

#include <algorithm>
#include <map>
#include <mutex>
#include <set>
#include <thread>

namespace {

constexpr int kRate = 48000;
constexpr double kPerMs = kRate / 1000.0;
constexpr double kLatency = 300;                        // how long to wait for late audio before a moment is final
constexpr int64_t kRing = kRate * 2;

std::wstring deviceName(IMMDevice* device) {
    com_ptr<IPropertyStore> props;
    if (FAILED(device->OpenPropertyStore(STGM_READ, props.put()))) return {};
    PROPVARIANT v;
    PropVariantInit(&v);
    std::wstring name;
    if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR) name = v.pwszVal;
    PropVariantClear(&v);
    return name;
}

// Two seconds of one track's sound, addressed by position on the shared timeline. Several apps can add to it at once.
class TrackRing {
public:
    void add(int64_t pos, const float* s, size_t frames) {
        std::lock_guard lock(mutex);
        for (size_t i = 0; i < frames; ++i, ++pos) {
            if (pos < readPos || pos >= readPos + kRing) continue;      // too late, or impossibly early
            const size_t at = size_t(pos % kRing) * 2;
            data[at] += s[i * 2];
            data[at + 1] += s[i * 2 + 1];
        }
    }
    void take(int64_t pos, float* out, size_t frames) {
        std::lock_guard lock(mutex);
        for (size_t i = 0; i < frames; ++i, ++pos) {
            const size_t at = size_t(pos % kRing) * 2;
            out[i * 2] = data[at];
            out[i * 2 + 1] = data[at + 1];
            data[at] = data[at + 1] = 0;
        }
        readPos = pos;
    }
    void startAt(int64_t pos) {
        std::lock_guard lock(mutex);
        std::fill(data.begin(), data.end(), 0.f);
        readPos = pos;
    }

private:
    std::mutex mutex;
    int64_t readPos = 0;
    std::vector<float> data = std::vector<float>(size_t(kRing) * 2, 0.f);
};

struct Activated : winrt::implements<Activated, IActivateAudioInterfaceCompletionHandler, IAgileObject> {
    winrt::handle done{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    HRESULT __stdcall ActivateCompleted(IActivateAudioInterfaceAsyncOperation*) noexcept override { SetEvent(done.get()); return S_OK; }
};

com_ptr<IAudioClient> openProcessAudio(DWORD pid) {
    AUDIOCLIENT_ACTIVATION_PARAMS params{};
    params.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
    params.ProcessLoopbackParams.TargetProcessId = pid;
    params.ProcessLoopbackParams.ProcessLoopbackMode = PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE;
    PROPVARIANT prop{};
    prop.vt = VT_BLOB;
    prop.blob.cbSize = sizeof params;
    prop.blob.pBlobData = reinterpret_cast<BYTE*>(&params);
    auto handler = winrt::make_self<Activated>();
    com_ptr<IActivateAudioInterfaceAsyncOperation> op;
    check_hresult(ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK, __uuidof(IAudioClient), &prop, handler.get(), op.put()));
    if (WaitForSingleObject(handler->done.get(), 5000) != WAIT_OBJECT_0) throw std::runtime_error("app audio timed out");
    HRESULT result = E_FAIL;
    com_ptr<::IUnknown> unknown;
    check_hresult(op->GetActivateResult(&result, unknown.put()));
    check_hresult(result);
    return unknown.as<IAudioClient>();
}

// Tells us when devices come, go or change, so nothing needs constant polling.
struct DeviceWatcher : winrt::implements<DeviceWatcher, IMMNotificationClient> {
    HANDLE changed;
    explicit DeviceWatcher(HANDLE e) : changed(e) {}
    HRESULT __stdcall OnDeviceStateChanged(LPCWSTR, DWORD) noexcept override { SetEvent(changed); return S_OK; }
    HRESULT __stdcall OnDeviceAdded(LPCWSTR) noexcept override { SetEvent(changed); return S_OK; }
    HRESULT __stdcall OnDeviceRemoved(LPCWSTR) noexcept override { SetEvent(changed); return S_OK; }
    HRESULT __stdcall OnDefaultDeviceChanged(EDataFlow, ERole, LPCWSTR) noexcept override { SetEvent(changed); return S_OK; }
    HRESULT __stdcall OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) noexcept override { return S_OK; }
};
struct SessionWatcher : winrt::implements<SessionWatcher, IAudioSessionNotification> {
    HANDLE changed;
    explicit SessionWatcher(HANDLE e) : changed(e) {}
    HRESULT __stdcall OnSessionCreated(IAudioSessionControl*) noexcept override { SetEvent(changed); return S_OK; }
};

class Source {
public:
    Source(com_ptr<IAudioClient> audioClient, bool loopback, TrackRing& ring, double clockStart, AudioStats& stats, bool isMic)
        : client(std::move(audioClient)), ring(ring), clockStart(clockStart), stats(stats), isMic(isMic) {
        // Apps are captured in 7.1 and folded to stereo here. Letting Windows fold it makes everything on a surround
        // device (SteelSeries Sonar's Gaming output is one) 10.5 dB too quiet, even plain stereo sound.
        WAVEFORMATEXTENSIBLE fmt{};
        fmt.Format = {WAVE_FORMAT_EXTENSIBLE, WORD(loopback ? 8 : 2), kRate, 0, 0, 32, sizeof fmt - sizeof fmt.Format};
        fmt.Format.nBlockAlign = fmt.Format.nChannels * 4;
        fmt.Format.nAvgBytesPerSec = kRate * fmt.Format.nBlockAlign;
        fmt.Samples.wValidBitsPerSample = 32;
        fmt.dwChannelMask = loopback ? KSAUDIO_SPEAKER_7POINT1_SURROUND : KSAUDIO_SPEAKER_STEREO;
        fmt.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
        surround = loopback;
        const DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY |
                            (loopback ? AUDCLNT_STREAMFLAGS_LOOPBACK : 0);
        check_hresult(client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 1000000, 0, &fmt.Format, nullptr));
        check_hresult(client->SetEventHandle(ready.get()));
        check_hresult(client->GetService(__uuidof(IAudioCaptureClient), capture.put_void()));
        check_hresult(client->Start());
        thread = std::thread([this] { run(); });
    }
    ~Source() {
        stopping = true;
        SetEvent(ready.get());
        if (thread.joinable()) thread.join();
        client->Stop();
    }
    std::atomic<bool> broken{false};

private:
    void run() {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        DWORD task = 0;
        HANDLE boost = AvSetMmThreadCharacteristicsW(L"Audio", &task);
        std::vector<float> silence;
        int resyncs = 0;
        while (!stopping && !broken) {
            WaitForSingleObject(ready.get(), 200);
            UINT32 next = 0;
            while (!stopping) {
                if (FAILED(capture->GetNextPacketSize(&next))) { broken = true; break; }
                if (!next) break;
                BYTE* data = nullptr;
                UINT32 count = 0;
                DWORD flags = 0;
                UINT64 stamp = 0;
                const HRESULT hr = capture->GetBuffer(&data, &count, &flags, nullptr, &stamp);
                if (FAILED(hr)) { broken = true; break; }
                if (hr == AUDCLNT_S_BUFFER_EMPTY) break;
                const float* samples = reinterpret_cast<const float*>(data);
                if (flags & AUDCLNT_BUFFERFLAGS_SILENT) { silence.assign(size_t(count) * 2, 0.f); samples = silence.data(); }
                else if (surround) samples = fold(samples, count);
                if (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) ++stats.glitches;
                const double ms = packetStart(stamp, (flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR) != 0, nowMs(), count / kPerMs);
                if (isMic) {
                    float peak = 0;
                    for (size_t i = 0; i < size_t(count) * 2; ++i) peak = std::max(peak, std::abs(samples[i]));
                    if (peak > stats.micPeak) stats.micPeak = peak;
                    if (peak > 0.0003f) stats.micLastSound = nowMs();       // about -70 dB: below that the mic is muted or dead
                }
                resampler.feed(samples, count, (ms - clockStart) * kPerMs, [&](int64_t pos, const float* s, size_t n) { ring.add(pos, s, n); });
                if (resampler.resyncs != resyncs) { stats.resyncs += resampler.resyncs - resyncs; resyncs = resampler.resyncs; }
                capture->ReleaseBuffer(count);
            }
        }
        if (boost) AvRevertMmThreadCharacteristics(boost);
    }

    // Order: front left, front right, center, bass, back left, back right, side left, side right.
    const float* fold(const float* in, size_t frames) {
        constexpr float k = 0.7071f;
        stereo.resize(frames * 2);
        for (size_t i = 0; i < frames; ++i, in += 8) {
            stereo[i * 2] = in[0] + k * (in[2] + in[4] + in[6]);
            stereo[i * 2 + 1] = in[1] + k * (in[2] + in[5] + in[7]);
        }
        return stereo.data();
    }

    bool surround = false;
    std::vector<float> stereo;
    com_ptr<IAudioClient> client;
    com_ptr<IAudioCaptureClient> capture;
    winrt::handle ready{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    TrackRing& ring;
    double clockStart;
    AudioStats& stats;
    bool isMic;
    DriftResampler resampler;
    std::atomic<bool> stopping{false};
    std::thread thread;
};

class AacEncoder {
public:
    AacEncoder() {
        codec.reset(avcodec_alloc_context3(avcodec_find_encoder(AV_CODEC_ID_AAC)));
        codec->sample_rate = kRate;
        codec->sample_fmt = AV_SAMPLE_FMT_FLTP;
        av_channel_layout_default(&codec->ch_layout, 2);
        codec->bit_rate = 160000;
        codec->time_base = {1, kRate};
        codec->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        checkAv(avcodec_open2(codec.get(), nullptr, nullptr), "AAC");
        Params params(avcodec_parameters_alloc(), AvDelete{});
        checkAv(avcodec_parameters_from_context(params.get(), codec.get()), "audio format");
        params->initial_padding = 0;                        // clips are cut from the middle of a running stream
        format = {params, {1, kRate}};
        frame.reset(av_frame_alloc());
        frame->nb_samples = codec->frame_size;
        frame->format = AV_SAMPLE_FMT_FLTP;
        frame->sample_rate = kRate;
        av_channel_layout_copy(&frame->ch_layout, &codec->ch_layout);
        checkAv(av_frame_get_buffer(frame.get(), 0), "audio frame");
    }
    template <class Sink>
    void send(const float* stereo, int64_t pos, Sink&& sink) {
        checkAv(av_frame_make_writable(frame.get()), "audio frame");
        auto* l = reinterpret_cast<float*>(frame->data[0]);
        auto* r = reinterpret_cast<float*>(frame->data[1]);
        for (int i = 0; i < frame->nb_samples; ++i) { l[i] = stereo[i * 2]; r[i] = stereo[i * 2 + 1]; }
        frame->pts = pos;
        checkAv(avcodec_send_frame(codec.get(), frame.get()), "audio");
        while (true) {
            Packet p(av_packet_alloc());
            const int result = avcodec_receive_packet(codec.get(), p.get());
            if (result == AVERROR(EAGAIN) || result == AVERROR_EOF) return;
            checkAv(result, "audio");
            sink(std::move(p));
        }
    }
    StreamFormat format;

private:
    Codec codec;
    Frame frame;
};

// Leaves normal levels untouched and rounds off peaks, so several loud tracks together don't crackle.
float softLimit(float x) {
    const float a = std::abs(x);
    if (a <= 0.8f) return x;
    return std::copysign(0.8f + 0.2f * std::tanh((a - 0.8f) / 0.2f), x);
}

}  // namespace

struct AudioRecorder::Impl {
    Impl(AudioRecorder& owner, const Settings& settings, DWORD game, ReplayBuffer& buffer, double clockStart)
        : owner(owner), settings(settings), game(game), buffer(buffer), clockStart(clockStart) { setVolumes(settings); }

    AudioRecorder& owner;
    Settings settings;                                     // used by the watching thread only
    std::mutex newLock;
    std::unique_ptr<Settings> newSettings;                 // waiting for the watching thread to pick it up
    std::array<std::atomic<float>, kStreams> volume{};
    DWORD game;
    ReplayBuffer& buffer;
    double clockStart;
    std::array<TrackRing, kStreams> rings;
    std::array<std::unique_ptr<AacEncoder>, kStreams> encoders;
    std::atomic<bool> stopping{false};
    winrt::handle changed{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    std::thread mixThread, watchThread;

    void setVolumes(const Settings& s) {
        volume[kGame] = float(s.volumeGame); volume[kMic] = float(s.volumeMic);
        volume[kVoice] = float(s.volumeVoice); volume[kOther] = float(s.volumeOther);
    }

    // CLIPPER_TEST_SOUND_FAILS=N: mixing breaks from 4 s after the start until N seconds later.
    void failForTests() {
        static const double seconds = [] { wchar_t t[16]{}; GetEnvironmentVariableW(L"CLIPPER_TEST_SOUND_FAILS", t, 16); return _wtof(t); }();
        const double at = nowMs() - clockStart - 4000;
        if (seconds > 0 && at > 0 && at < seconds * 1000) throw std::runtime_error("made to fail by a test");
    }

    void mix() {
        constexpr int kBlock = 1024;
        int64_t pos = std::max<int64_t>(0, int64_t((nowMs() - clockStart - kLatency) * kPerMs));
        for (auto& r : rings) r.startAt(pos);
        std::vector<float> full(kBlock * 2), one(kBlock * 2);
        for (bool last = false; !last;) {
            last = stopping;                                // one final round, up to this very moment
            failForTests();
            const int64_t ready = int64_t((nowMs() - clockStart - (last ? 0 : kLatency)) * kPerMs);
            if (ready - pos > kRing) {                      // slept or froze: skip the gap
                pos = ready;
                for (auto& r : rings) r.startAt(pos);
            }
            for (; pos + kBlock <= ready; pos += kBlock) {
                std::fill(full.begin(), full.end(), 0.f);
                for (int t = kGame; t < kStreams; ++t) {
                    const float level = volume[t];
                    rings[t].take(pos, one.data(), kBlock);
                    float peak = 0;
                    for (size_t i = 0; i < one.size(); ++i) {
                        peak = std::max(peak, std::abs(one[i]));
                        full[i] += one[i] * level;
                        one[i] = std::clamp(one[i], -1.f, 1.f);
                    }
                    if (peak > owner.stats.peak[t]) owner.stats.peak[t] = peak;
                    encode(t, one, pos);
                }
                for (auto& x : full) x = softLimit(x);
                encode(kMix, full, pos);
            }
            if (!last) Sleep(40);
        }
    }

    void encode(int track, const std::vector<float>& samples, int64_t pos) {
        encoders[track]->send(samples.data(), pos, [&](Packet p) {
            const double time = clockStart + double(p->pts) / kPerMs;
            buffer.push(track, time, std::move(p));
        });
    }

    struct Watched {
        std::map<std::wstring, com_ptr<IAudioSessionManager2>> managers;
        std::map<DWORD, std::unique_ptr<Source>> sources;
        std::map<DWORD, double> retryAfter;
        std::map<DWORD, int> trackOf;
        std::set<DWORD> skipped;
        std::unique_ptr<Source> mic;
        std::wstring micName;
    };

    // Keeps the set of recorded apps and the mic matched to what is running right now.
    void watch() {
        auto devices = winrt::create_instance<IMMDeviceEnumerator>(__uuidof(MMDeviceEnumerator));
        auto deviceWatcher = winrt::make<DeviceWatcher>(changed.get());
        auto sessionWatcher = winrt::make<SessionWatcher>(changed.get());
        devices->RegisterEndpointNotificationCallback(deviceWatcher.get());
        Watched w;
        while (!stopping) {
            {
                std::lock_guard lock(newLock);
                if (newSettings) { settings = *newSettings; newSettings.reset(); w.retryAfter.clear(); }
            }
            // Kept apart, so a problem with an app's sound can't stop the mic from being opened.
            try {
                scan(w, devices.get(), sessionWatcher.get());
            } catch (const winrt::hresult_error& e) {
                logLine("audio scan failed: 0x%08X", unsigned(e.code()));
            } catch (const std::exception& e) {
                logLine("audio scan failed: %s", e.what());
            }
            try {
                chooseMic(devices.get(), w.mic, w.micName);
            } catch (const winrt::hresult_error& e) {
                logLine("mic: failed 0x%08X", unsigned(e.code()));
            } catch (const std::exception& e) {
                logLine("mic: failed %s", e.what());
            }
            WaitForSingleObject(changed.get(), 5000);       // woken by Windows; the timeout is only a safety net
            if (!stopping) Sleep(50);                       // changes come in bursts
        }
        for (auto& [id, manager] : w.managers) if (manager) manager->UnregisterSessionNotification(sessionWatcher.get());
        devices->UnregisterEndpointNotificationCallback(deviceWatcher.get());
    }

    void scan(Watched& w, IMMDeviceEnumerator* devices, IAudioSessionNotification* sessionWatcher) {
        const auto all = listProcesses();
        std::map<DWORD, int> wanted;
        std::set<DWORD> playing;
        const DWORD gameRoot = game ? rootProcess(game, all) : 0;
        if (gameRoot && all.count(gameRoot)) wanted[gameRoot] = kGame;             // open before it makes any sound

        // Voice chat apps count as soon as they run; everything else once it opens an audio session.
        for (auto& [pid, info] : all)
            if (listHas(settings.voiceApps, info.name) && rootProcess(pid, all) == pid && !wanted.count(pid)) wanted[pid] = kVoice;

        com_ptr<IMMDeviceCollection> outputs;
        check_hresult(devices->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, outputs.put()));
        UINT count = 0;
        outputs->GetCount(&count);
        std::set<std::wstring> present;
        for (UINT i = 0; i < count; ++i) {
            com_ptr<IMMDevice> device;
            wchar_t* id = nullptr;
            if (FAILED(outputs->Item(i, device.put())) || FAILED(device->GetId(&id))) continue;
            const std::wstring key = id;
            CoTaskMemFree(id);
            present.insert(key);
            auto& manager = w.managers[key];
            if (!manager) {
                if (FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, manager.put_void()))) continue;
                manager->RegisterSessionNotification(sessionWatcher);
            }
            com_ptr<IAudioSessionEnumerator> sessions;
            if (FAILED(manager->GetSessionEnumerator(sessions.put()))) { manager = nullptr; continue; }
            int n = 0;
            sessions->GetCount(&n);
            for (int s = 0; s < n; ++s) {
                com_ptr<IAudioSessionControl> control;
                if (FAILED(sessions->GetSession(s, control.put()))) continue;
                auto control2 = control.try_as<IAudioSessionControl2>();
                DWORD pid = 0;
                AudioSessionState state = AudioSessionStateExpired;
                if (!control2 || control2->IsSystemSoundsSession() == S_OK || FAILED(control2->GetProcessId(&pid)) || !pid) continue;
                control->GetState(&state);
                if (state == AudioSessionStateExpired) continue;
                if (all.count(pid)) playing.insert(pid);
                const DWORD root = rootProcess(pid, all);
                auto it = all.find(root);
                if (it == all.end() || wanted.count(root) || root == GetCurrentProcessId() || _wcsicmp(it->second.name.c_str(), L"agent.exe") == 0 || listHas(settings.ignoreApps, it->second.name)) continue;
                wanted[root] = kOther;
            }
        }
        for (auto it = w.managers.begin(); it != w.managers.end();) it = present.count(it->first) ? std::next(it) : w.managers.erase(it);

        const auto chosen = withoutOverlaps(wanted, playing, all);
        for (auto& [pid, track] : wanted)
            if (!chosen.count(pid) && w.skipped.insert(pid).second) logLine("audio: not recording all of %ls, it overlaps another app", all.at(pid).name.c_str());
        wanted = chosen;

        for (auto it = w.sources.begin(); it != w.sources.end();)
            it = wanted.count(it->first) && wanted[it->first] == w.trackOf[it->first] && !it->second->broken ? std::next(it) : w.sources.erase(it);
        for (auto& [pid, track] : wanted) {
            if (w.sources.count(pid) || w.retryAfter[pid] > nowMs()) continue;
            const auto& name = all.at(pid).name;
            try {
                auto source = std::make_unique<Source>(openProcessAudio(pid), true, rings[track], clockStart, owner.stats, false);
                w.sources[pid] = std::move(source);
                w.trackOf[pid] = track;
                logLine("audio: recording %ls as %s", name.c_str(), streamTitle(track));
            } catch (const winrt::hresult_error& e) {
                w.retryAfter[pid] = nowMs() + 30000;
                logLine("audio: can't record %ls (0x%08X)", name.c_str(), unsigned(e.code()));
            } catch (const std::exception& e) {                // such as an app whose sound never opens
                w.retryAfter[pid] = nowMs() + 30000;
                logLine("audio: can't record %ls (%s)", name.c_str(), e.what());
            }
        }
        owner.stats.apps = int(w.sources.size());
    }

    void chooseMic(IMMDeviceEnumerator* devices, std::unique_ptr<Source>& mic, std::wstring& current) {
        com_ptr<IMMDeviceCollection> list;
        check_hresult(devices->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, list.put()));
        UINT count = 0;
        list->GetCount(&count);
        com_ptr<IMMDevice> first, second, standard;
        for (UINT i = 0; i < count; ++i) {
            com_ptr<IMMDevice> d;
            if (FAILED(list->Item(i, d.put()))) continue;
            const auto name = deviceName(d.get());
            if (!settings.mic.empty() && name == settings.mic) first = d;
            if (!settings.micFallback.empty() && name == settings.micFallback) second = d;
        }
        if (!first && !second) devices->GetDefaultAudioEndpoint(eCapture, eCommunications, standard.put());
        com_ptr<IMMDevice> pick = first ? first : second ? second : standard;
        owner.stats.micFellBack = !settings.mic.empty() && !first;
        const std::wstring name = pick ? deviceName(pick.get()) : L"";
        if (mic && mic->broken) mic.reset();
        if (mic && name == current) return;
        mic.reset();
        const bool changedMic = name != current;
        current = name;
        if (!pick) { owner.stats.micWorking = false; if (changedMic) logLine("mic: none found"); return; }
        try {
            com_ptr<IAudioClient> client;
            check_hresult(pick->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, client.put_void()));
            mic = std::make_unique<Source>(client, false, rings[kMic], clockStart, owner.stats, true);
            owner.stats.micWorking = true;
            logLine("mic: %ls%s", name.c_str(), owner.stats.micFellBack ? " (fallback)" : "");
        } catch (const winrt::hresult_error& e) {
            owner.stats.micWorking = false;
            if (changedMic) logLine("mic: can't open %ls (0x%08X)", name.c_str(), unsigned(e.code()));
        }
    }
};

AudioRecorder::AudioRecorder(const Settings& settings, DWORD game, ReplayBuffer& buffer, double clockStart)
    : impl(std::make_unique<Impl>(*this, settings, game, buffer, clockStart)) {}
AudioRecorder::~AudioRecorder() { stop(); }

void AudioRecorder::start() {
    for (int t = kMix; t < kStreams; ++t) {
        impl->encoders[t] = std::make_unique<AacEncoder>();
        impl->buffer.setFormat(t, impl->encoders[t]->format);
    }
    stats.micLastSound = nowMs();
    impl->mixThread = std::thread([this] {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
        // If it breaks down, start again with new encoders: a game's worth of clips without sound is worse than a short gap.
        for (bool again = false;; again = true) {
            try {
                if (again) for (int t = kMix; t < kStreams; ++t) impl->encoders[t] = std::make_unique<AacEncoder>();
                impl->mix();
                return;
            } catch (const std::exception& e) {
                if (!again || nowMs() - stats.soundFailedAt > 60000) logLine("audio stopped, starting it again: %s", e.what());     // not a line a second
            }
            stats.soundFailedAt = nowMs();
            for (int i = 0; i < 10 && !impl->stopping; ++i) Sleep(100);
            if (impl->stopping) return;
        }
    });
    impl->watchThread = std::thread([this] {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        try { impl->watch(); } catch (const winrt::hresult_error& e) { logLine("audio watcher stopped: 0x%08X", unsigned(e.code())); }
    });
}

void AudioRecorder::update(const Settings& settings) {
    impl->setVolumes(settings);
    { std::lock_guard lock(impl->newLock); impl->newSettings = std::make_unique<Settings>(settings); }
    SetEvent(impl->changed.get());
}

void AudioRecorder::stop() {
    impl->stopping = true;
    SetEvent(impl->changed.get());
    if (impl->watchThread.joinable()) impl->watchThread.join();
    if (impl->mixThread.joinable()) impl->mixThread.join();
}

void meterMicrophone(const std::wstring& name, const std::function<bool(float)>& level) {
    auto devices = winrt::create_instance<IMMDeviceEnumerator>(__uuidof(MMDeviceEnumerator));
    com_ptr<IMMDevice> pick;
    com_ptr<IMMDeviceCollection> list;
    check_hresult(devices->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, list.put()));
    UINT count = 0;
    list->GetCount(&count);
    for (UINT i = 0; i < count && !name.empty(); ++i) {
        com_ptr<IMMDevice> d;
        if (SUCCEEDED(list->Item(i, d.put())) && deviceName(d.get()) == name) pick = d;
    }
    if (!pick) check_hresult(devices->GetDefaultAudioEndpoint(eCapture, eCommunications, pick.put()));
    com_ptr<IAudioClient> client;
    check_hresult(pick->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, client.put_void()));
    TrackRing ring;
    AudioStats stats;
    Source source(client, false, ring, nowMs(), stats, true);
    while (!source.broken && level(stats.micPeak.exchange(0))) Sleep(50);
}

std::vector<MicInfo> listMicrophones() {
    std::vector<MicInfo> out;
    auto devices = winrt::create_instance<IMMDeviceEnumerator>(__uuidof(MMDeviceEnumerator));
    com_ptr<IMMDevice> standard;
    std::wstring standardName;
    if (SUCCEEDED(devices->GetDefaultAudioEndpoint(eCapture, eCommunications, standard.put()))) standardName = deviceName(standard.get());
    com_ptr<IMMDeviceCollection> list;
    if (FAILED(devices->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, list.put()))) return out;
    UINT count = 0;
    list->GetCount(&count);
    for (UINT i = 0; i < count; ++i) {
        com_ptr<IMMDevice> d;
        if (SUCCEEDED(list->Item(i, d.put()))) {
            auto name = deviceName(d.get());
            out.push_back({name, name == standardName});
        }
    }
    return out;
}
