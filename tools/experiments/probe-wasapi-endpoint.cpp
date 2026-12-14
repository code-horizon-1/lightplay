// Windows CI capability probe only: no capture, playback, drivers, or settings changes.
// https://learn.microsoft.com/en-us/windows/win32/coreaudio/loopback-recording
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <wrl/client.h>
#include <cstdio>
#include <memory>

using Microsoft::WRL::ComPtr;

int failure(const char* step, HRESULT hr) {
    std::fprintf(stderr, "%s: HRESULT 0x%08lX\n", step, static_cast<unsigned long>(hr));
    return 1;
}

int probe() {
    ComPtr<IMMDeviceEnumerator> enumerator;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(enumerator.GetAddressOf()));
    if (FAILED(hr))
        return failure("Create MMDevice enumerator", hr);
    ComPtr<IMMDeviceCollection> collection;
    hr = enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, collection.GetAddressOf());
    if (FAILED(hr))
        return failure("Enumerate active render endpoints", hr);
    UINT count = 0;
    hr = collection->GetCount(&count);
    if (FAILED(hr))
        return failure("Count render endpoints", hr);
    std::printf("Active render endpoints: %u\n", count);
    ComPtr<IMMDevice> endpoint;
    hr = enumerator->GetDefaultAudioEndpoint(eRender, eMultimedia, endpoint.GetAddressOf());
    if (hr == HRESULT_FROM_WIN32(ERROR_NOT_FOUND)) {
        std::printf("WASAPI loopback unavailable: no default multimedia render endpoint (0x%08lX).\n",
                    static_cast<unsigned long>(hr));
        return 2;
    }
    if (FAILED(hr))
        return failure("Get default render endpoint", hr);
    ComPtr<IAudioClient> client;
    hr = endpoint->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                            reinterpret_cast<void**>(client.GetAddressOf()));
    if (FAILED(hr))
        return failure("Activate IAudioClient", hr);
    WAVEFORMATEX* raw = nullptr;
    hr = client->GetMixFormat(&raw);
    if (FAILED(hr))
        return failure("Get shared mix format", hr);
    const auto release = [](WAVEFORMATEX* p) { CoTaskMemFree(p); };
    std::unique_ptr<WAVEFORMATEX, decltype(release)> mix(raw, release);
    std::printf("Shared mix: %lu Hz, %u channels, %u bits\n",
                static_cast<unsigned long>(mix->nSamplesPerSec),
                static_cast<unsigned>(mix->nChannels), static_cast<unsigned>(mix->wBitsPerSample));
    hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK,
                            1000000, 0, mix.get(), nullptr);
    if (FAILED(hr))
        return failure("Initialize shared WASAPI loopback", hr);
    ComPtr<IAudioCaptureClient> loopback;
    hr = client->GetService(__uuidof(IAudioCaptureClient),
                            reinterpret_cast<void**>(loopback.GetAddressOf()));
    if (FAILED(hr))
        return failure("Get WASAPI loopback capture interface", hr);
    std::puts("WASAPI endpoint loopback capability: AVAILABLE; no audio captured.");
    return 0;
}

int main() {
    HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(init))
        return failure("Initialize COM", init);
    const int result = probe();
    CoUninitialize();
    return result;
}
