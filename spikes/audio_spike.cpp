// Milestone 0 test: record every sound-making app separately, plus the microphone, and report levels.
// Nothing is written to disk unless --save is given.
//
//   audio_spike --list                 show which apps have audio open, and on which device
//   audio_spike --seconds 5            measure every app at once
//   options: --tone 1000 (also measure one exact frequency)  --save <folder>  --no-mic

#include <windows.h>
#include <unknwn.h>
#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <audiopolicy.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <initguid.h>
#include <propsys.h>
#include <functiondiscoverykeys_devpkey.h>
#include <tlhelp32.h>
#include <winrt/base.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

using winrt::check_hresult;
using winrt::com_ptr;

constexpr int kRate = 48000;

struct Proc { DWORD parent; std::wstring name; };

static std::map<DWORD, Proc> processes() {
    std::map<DWORD, Proc> out;
    winrt::file_handle snap{CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0)};
    PROCESSENTRY32W e{sizeof e};
    for (BOOL ok = Process32FirstW(snap.get(), &e); ok; ok = Process32NextW(snap.get(), &e))
        out[e.th32ProcessID] = {e.th32ParentProcessID, e.szExeFile};
    return out;
}

// Climb to the topmost ancestor with the same program name, so Discord's helper maps to Discord itself.
static DWORD rootOf(DWORD pid, const std::map<DWORD, Proc>& all) {
    for (int guard = 0; guard < 16; ++guard) {
        auto self = all.find(pid);
        if (self == all.end()) return pid;
        auto parent = all.find(self->second.parent);
        if (parent == all.end() || _wcsicmp(parent->second.name.c_str(), self->second.name.c_str()) != 0) return pid;
        pid = parent->first;
    }
    return pid;
}

static std::wstring deviceName(IMMDevice* device) {
    com_ptr<IPropertyStore> props;
    if (FAILED(device->OpenPropertyStore(STGM_READ, props.put()))) return L"?";
    PROPVARIANT v;
    PropVariantInit(&v);
    std::wstring name = L"?";
    if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR) name = v.pwszVal;
    PropVariantClear(&v);
    return name;
}

struct Activated : winrt::implements<Activated, IActivateAudioInterfaceCompletionHandler> {
    winrt::handle done{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    HRESULT __stdcall ActivateCompleted(IActivateAudioInterfaceAsyncOperation*) noexcept override {
        SetEvent(done.get());
        return S_OK;
    }
};

static com_ptr<IAudioClient> openProcess(DWORD pid) {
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
    check_hresult(ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK, __uuidof(IAudioClient), &prop,
                                              handler.get(), op.put()));
    WaitForSingleObject(handler->done.get(), 5000);
    HRESULT result = E_FAIL;
    com_ptr<::IUnknown> unknown;
    check_hresult(op->GetActivateResult(&result, unknown.put()));
    check_hresult(result);
    return unknown.as<IAudioClient>();
}

struct Track {
    std::wstring name;
    DWORD pid = 0;
    com_ptr<IAudioClient> client;
    DWORD flags = 0;
    std::vector<float> samples;
    uint64_t discontinuities = 0;
    HRESULT error = S_OK;
};

static void record(Track& t, int seconds) try {
    WAVEFORMATEX fmt{WAVE_FORMAT_IEEE_FLOAT, 2, kRate, kRate * 8, 8, 32, 0};
    check_hresult(t.client->Initialize(AUDCLNT_SHAREMODE_SHARED,
        t.flags | AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
        200000, 0, &fmt, nullptr));
    winrt::handle ready{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    check_hresult(t.client->SetEventHandle(ready.get()));
    com_ptr<IAudioCaptureClient> capture;
    check_hresult(t.client->GetService(__uuidof(IAudioCaptureClient), capture.put_void()));
    check_hresult(t.client->Start());
    const ULONGLONG end = GetTickCount64() + seconds * 1000ull;
    while (GetTickCount64() < end) {
        WaitForSingleObject(ready.get(), 100);
        UINT32 next = 0;
        while (SUCCEEDED(capture->GetNextPacketSize(&next)) && next) {
            BYTE* data = nullptr;
            UINT32 count = 0;
            DWORD flags = 0;
            check_hresult(capture->GetBuffer(&data, &count, &flags, nullptr, nullptr));
            if (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) ++t.discontinuities;
            auto* f = reinterpret_cast<const float*>(data);
            if (flags & AUDCLNT_BUFFERFLAGS_SILENT) t.samples.insert(t.samples.end(), size_t(count) * 2, 0.f);
            else t.samples.insert(t.samples.end(), f, f + size_t(count) * 2);
            check_hresult(capture->ReleaseBuffer(count));
        }
    }
    t.client->Stop();
} catch (const winrt::hresult_error& e) { t.error = e.code(); }

static double db(double amplitude) { return amplitude > 1e-6 ? 20 * std::log10(amplitude) : -120; }

static double rms(const std::vector<float>& s) {
    double sum = 0;
    for (float v : s) sum += double(v) * v;
    return s.empty() ? 0 : std::sqrt(sum / double(s.size()));
}

// Goertzel: how loud is exactly this frequency on the left channel?
static double toneLevel(const std::vector<float>& s, double hz) {
    const size_t n = s.size() / 2;
    if (!n) return 0;
    const double k = 2 * std::cos(2 * 3.14159265358979 * hz / kRate);
    double a = 0, b = 0;
    for (size_t i = 0; i < n; ++i) { double c = s[i * 2] + k * a - b; b = a; a = c; }
    return 2 * std::sqrt(std::max(0.0, a * a + b * b - k * a * b)) / double(n);
}

static void saveWav(const std::wstring& path, const std::vector<float>& s) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"wb") || !f) return;
    const uint32_t bytes = uint32_t(s.size() * 4), riff = bytes + 36, sixteen = 16, rate = kRate, byteRate = kRate * 8;
    const uint16_t format = 3, channels = 2, align = 8, bits = 32;
    fwrite("RIFF", 1, 4, f); fwrite(&riff, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f); fwrite(&sixteen, 4, 1, f);
    fwrite(&format, 2, 1, f); fwrite(&channels, 2, 1, f); fwrite(&rate, 4, 1, f); fwrite(&byteRate, 4, 1, f);
    fwrite(&align, 2, 1, f); fwrite(&bits, 2, 1, f); fwrite("data", 1, 4, f); fwrite(&bytes, 4, 1, f);
    fwrite(s.data(), 1, bytes, f);
    fclose(f);
}

static int run(int argc, wchar_t** argv) {
    int seconds = 5;
    double tone = 0;
    bool list = false, mic = true;
    std::wstring save;
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"--list") list = true;
        else if (a == L"--no-mic") mic = false;
        else if (a == L"--seconds" && i + 1 < argc) seconds = std::stoi(argv[++i]);
        else if (a == L"--tone" && i + 1 < argc) tone = std::stod(argv[++i]);
        else if (a == L"--save" && i + 1 < argc) save = argv[++i];
    }

    auto enumerator = winrt::create_instance<IMMDeviceEnumerator>(__uuidof(MMDeviceEnumerator));
    for (auto [flow, role, label] : {std::tuple{eRender, eConsole, "default output"}, {eRender, eCommunications, "default voice output"},
                                     {eCapture, eConsole, "default mic"}, {eCapture, eCommunications, "default voice mic"}}) {
        com_ptr<IMMDevice> d;
        if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(flow, role, d.put()))) printf("%-21s %ls\n", label, deviceName(d.get()).c_str());
    }

    // Find every app with an audio session, on every output device (Sonar spreads apps across several).
    const auto all = processes();
    std::map<DWORD, std::set<std::wstring>> roots;
    com_ptr<IMMDeviceCollection> devices;
    check_hresult(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, devices.put()));
    UINT deviceCount = 0;
    devices->GetCount(&deviceCount);
    printf("\napps with audio open:\n");
    for (UINT i = 0; i < deviceCount; ++i) {
        com_ptr<IMMDevice> device;
        com_ptr<IAudioSessionManager2> manager;
        com_ptr<IAudioSessionEnumerator> sessions;
        if (FAILED(devices->Item(i, device.put())) ||
            FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, manager.put_void())) ||
            FAILED(manager->GetSessionEnumerator(sessions.put()))) continue;
        int count = 0;
        sessions->GetCount(&count);
        for (int s = 0; s < count; ++s) {
            com_ptr<IAudioSessionControl> control;
            if (FAILED(sessions->GetSession(s, control.put()))) continue;
            auto control2 = control.as<IAudioSessionControl2>();
            DWORD pid = 0;
            AudioSessionState state{};
            if (control2->IsSystemSoundsSession() == S_OK || FAILED(control2->GetProcessId(&pid)) || !pid) continue;
            control->GetState(&state);
            if (state == AudioSessionStateExpired) continue;
            const DWORD root = rootOf(pid, all);
            auto it = all.find(root);
            float volume = 0;
            BOOL muted = FALSE;
            if (auto simple = control.try_as<ISimpleAudioVolume>()) { simple->GetMasterVolume(&volume); simple->GetMute(&muted); }
            printf("  %-28ls %-8s volume %3.0f%%%s  %ls\n", it == all.end() ? L"?" : it->second.name.c_str(),
                   state == AudioSessionStateActive ? "playing" : "idle", volume * 100, muted ? " MUTED" : "", deviceName(device.get()).c_str());
            roots[root].insert(deviceName(device.get()));
        }
    }
    if (list) return 0;

    std::vector<std::unique_ptr<Track>> tracks;
    for (auto& [pid, where] : roots) {
        auto t = std::make_unique<Track>();
        auto it = all.find(pid);
        t->name = it == all.end() ? L"pid " + std::to_wstring(pid) : it->second.name;
        t->pid = pid;
        t->flags = AUDCLNT_STREAMFLAGS_LOOPBACK;
        try { t->client = openProcess(pid); } catch (const winrt::hresult_error& e) { t->error = e.code(); }
        tracks.push_back(std::move(t));
    }
    if (mic) {
        // Every active mic, not just the default, so a muted or re-routed one is easy to spot.
        com_ptr<IMMDeviceCollection> mics;
        check_hresult(enumerator->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, mics.put()));
        UINT count = 0;
        mics->GetCount(&count);
        printf("\nmicrophones:\n");
        for (UINT i = 0; i < count; ++i) {
            com_ptr<IMMDevice> d;
            check_hresult(mics->Item(i, d.put()));
            com_ptr<IAudioEndpointVolume> level;
            float volume = 0;
            BOOL muted = FALSE;
            if (SUCCEEDED(d->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, level.put_void()))) {
                level->GetMasterVolumeLevelScalar(&volume);
                level->GetMute(&muted);
            }
            printf("  mic %u: volume %3.0f%%%s  %ls\n", i, volume * 100, muted ? " MUTED" : "", deviceName(d.get()).c_str());
            auto t = std::make_unique<Track>();
            t->name = L"mic " + std::to_wstring(i);
            if (HRESULT hr = d->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, t->client.put_void()); FAILED(hr)) t->error = hr;
            tracks.push_back(std::move(t));
        }
    }

    printf("\nrecording %zu tracks for %d seconds...\n", tracks.size(), seconds);
    fflush(stdout);
    std::vector<std::thread> threads;
    for (auto& t : tracks)
        if (t->client) threads.emplace_back([&t, seconds] { winrt::init_apartment(); record(*t, seconds); });
    for (auto& th : threads) th.join();

    printf("\n%-28s %10s %10s %8s %s\n", "track", "loudness", tone ? "tone" : "", "seconds", "glitches");
    for (auto& t : tracks) {
        if (FAILED(t->error)) { printf("%-28ls FAILED 0x%08lX\n", t->name.c_str(), t->error); continue; }
        char toneText[32] = "";
        if (tone) snprintf(toneText, sizeof toneText, "%.1f dB", db(toneLevel(t->samples, tone)));
        printf("%-28ls %7.1f dB %10s %8.2f %llu\n", t->name.c_str(), db(rms(t->samples)), toneText,
               t->samples.size() / 2.0 / kRate, t->discontinuities);
        if (!save.empty()) saveWav(save + L"\\" + t->name + L"_" + std::to_wstring(t->pid) + L".wav", t->samples);
    }
    return 0;
}

int wmain(int argc, wchar_t** argv) {
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    try { return run(argc, argv); }
    catch (const winrt::hresult_error& e) { printf("FAILED: 0x%08X %ls\n", unsigned(e.code()), e.message().c_str()); }
    catch (const std::exception& e) { printf("FAILED: %s\n", e.what()); }
    return 1;
}
