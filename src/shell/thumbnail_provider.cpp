// LightPlay Explorer thumbnail provider (Windows only, clean-room).
// COM in-process server implementing IInitializeWithStream +
// IThumbnailProvider. Extracts a real video frame with Media Foundation
// (MFSourceReader over the shell-provided stream, no temp file, no
// network). Registration is per-user (HKCU) via DllRegisterServer /
// the installer task; nothing runs resident -- Explorer loads this DLL
// on demand in its isolated thumbnail process and unloads it after.
// Honest status: source + CMake target done; Explorer verification on
// Windows still required (see docs/FEATURE_PARITY.md).
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <propsys.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <thumbcache.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <atomic>
#include <cstring>
#include <cwchar>
#include <new>

namespace {
constexpr CLSID kClsid = {0x436f3acb, 0x76a8, 0x4c56,
                          {0xb9, 0x37, 0x60, 0xb2, 0x74, 0xb4, 0xd8, 0xaa}};
constexpr wchar_t kClsidText[] = L"{436F3ACB-76A8-4C56-B937-60B274B4D8AA}";
constexpr wchar_t kHandlerKey[] = L"{E357FCCD-A995-4576-B01F-234630154E96}";
const wchar_t* const kExtensions[] = {
    L".mp4", L".mkv", L".avi", L".mov", L".wmv", L".flv", L".webm", L".m4v",
    L".mpg", L".mpeg", L".ts",  L".m2ts", L".vob", L".3gp", L".ogv", L".rmvb"};
std::atomic<long> g_refs{0};
HINSTANCE g_instance = nullptr;

template <typename T>
void release(T*& p) {
    if (p != nullptr) { p->Release(); p = nullptr; }
}

class Provider final : public IInitializeWithStream, public IThumbnailProvider {
public:
    Provider() { ++g_refs; }
    ~Provider() { release(stream_); --g_refs; }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (ppv == nullptr) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IInitializeWithStream) {
            *ppv = static_cast<IInitializeWithStream*>(this);
        } else if (riid == IID_IThumbnailProvider) {
            *ppv = static_cast<IThumbnailProvider*>(this);
        } else {
            *ppv = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG left = --refs_;
        if (left == 0) delete this;
        return left;
    }
    HRESULT STDMETHODCALLTYPE Initialize(IStream* stream, DWORD) override {
        if (stream == nullptr) return E_INVALIDARG;
        release(stream_);
        stream_ = stream;
        stream_->AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetThumbnail(UINT cx, HBITMAP* bitmap,
                                           WTS_ALPHATYPE* alpha) override {
        if (bitmap == nullptr || alpha == nullptr) return E_POINTER;
        *bitmap = nullptr;
        *alpha = WTSAT_RGB;
        if (stream_ == nullptr || cx == 0) return E_FAIL;
        const HRESULT mf = MFStartup(MF_VERSION, MFSTARTUP_LITE);
        if (FAILED(mf)) return mf;
        HRESULT hr = extract(cx, bitmap);
        MFShutdown();
        return hr;
    }

private:
    HRESULT extract(UINT cx, HBITMAP* out) {
        IMFByteStream* byteStream = nullptr;
        HRESULT hr = MFCreateMFByteStreamOnStream(stream_, &byteStream);
        if (FAILED(hr)) return hr;
        IMFSourceReader* reader = nullptr;
        hr = MFCreateSourceReaderFromByteStream(byteStream, nullptr, &reader);
        release(byteStream);
        if (FAILED(hr)) return hr;
        // First video stream only; disable everything else (lightness).
        reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
        reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), TRUE);
        IMFMediaType* type = nullptr;
        hr = MFCreateMediaType(&type);
        if (SUCCEEDED(hr)) {
            type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
            type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
            hr = reader->SetCurrentMediaType(
                static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), nullptr, type);
            release(type);
        }
        if (FAILED(hr)) { release(reader); return hr; }
        // Seek ~1 s in when possible so thumbnails skip black intros.
        PROPVARIANT pos{};
        PropVariantInit(&pos);
        pos.vt = VT_I8;
        pos.hVal.QuadPart = 10000000;  // 1 s in 100 ns units
        reader->SetCurrentPosition(GUID_NULL, pos);
        PropVariantClear(&pos);

        IMFSample* sample = nullptr;
        DWORD flags = 0;
        for (int attempt = 0; attempt < 30 && sample == nullptr; ++attempt) {
            DWORD streamIndex = 0;
            LONGLONG timestamp = 0;
            hr = reader->ReadSample(
                static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), 0,
                &streamIndex, &flags, &timestamp, &sample);
            if (FAILED(hr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0) break;
        }
        if (sample == nullptr) { release(reader); return FAILED(hr) ? hr : E_FAIL; }

        IMFMediaType* current = nullptr;
        UINT32 width = 0, height = 0;
        if (SUCCEEDED(reader->GetCurrentMediaType(
                static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), &current))) {
            MFGetAttributeSize(current, MF_MT_FRAME_SIZE, &width, &height);
            release(current);
        }
        IMFMediaBuffer* buffer = nullptr;
        hr = sample->ConvertToContiguousBuffer(&buffer);
        release(sample);
        release(reader);
        if (FAILED(hr) || width == 0 || height == 0) { release(buffer); return E_FAIL; }
        BYTE* data = nullptr;
        DWORD length = 0;
        hr = buffer->Lock(&data, nullptr, &length);
        if (FAILED(hr)) { release(buffer); return hr; }
        // Scale to fit cx x cx, keep aspect, top-down 32 bpp DIB.
        const double scale = static_cast<double>(cx) /
                             static_cast<double>(width > height ? width : height);
        const int outW = scale >= 1.0 ? static_cast<int>(width)
                                      : static_cast<int>(width * scale + 0.5);
        const int outH = scale >= 1.0 ? static_cast<int>(height)
                                      : static_cast<int>(height * scale + 0.5);
        BITMAPINFO info{};
        info.bmiHeader.biSize =
            static_cast<DWORD>(sizeof(BITMAPINFOHEADER));
        info.bmiHeader.biWidth = outW;
        info.bmiHeader.biHeight = -outH;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        HBITMAP dib = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits,
                                       nullptr, 0);
        if (dib == nullptr || bits == nullptr) {
            buffer->Unlock();
            release(buffer);
            return E_OUTOFMEMORY;
        }
        const DWORD stride = width * 4;
        auto* dst = static_cast<BYTE*>(bits);
        for (int y = 0; y < outH; ++y) {
            const UINT32 srcY = static_cast<UINT32>(
                static_cast<double>(y) * height / outH);
            if (srcY * stride + stride > length) break;
            const BYTE* row = data + srcY * stride;
            for (int x = 0; x < outW; ++x) {
                const UINT32 srcX = static_cast<UINT32>(
                    static_cast<double>(x) * width / outW);
                std::memcpy(dst + (y * outW + x) * 4, row + srcX * 4, 4);
            }
        }
        buffer->Unlock();
        release(buffer);
        *out = dib;
        return S_OK;
    }

    std::atomic<ULONG> refs_{1};
    IStream* stream_ = nullptr;
};

class Factory final : public IClassFactory {
public:
    Factory() { ++g_refs; }
    ~Factory() { --g_refs; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (ppv == nullptr) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IClassFactory) {
            *ppv = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG left = --refs_;
        if (left == 0) delete this;
        return left;
    }
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID riid,
                                             void** ppv) override {
        if (ppv == nullptr) return E_POINTER;
        *ppv = nullptr;
        if (outer != nullptr) return CLASS_E_NOAGGREGATION;
        auto* provider = new (std::nothrow) Provider();
        if (provider == nullptr) return E_OUTOFMEMORY;
        const HRESULT hr = provider->QueryInterface(riid, ppv);
        provider->Release();
        return hr;
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL lock) override {
        if (lock) ++g_refs; else --g_refs;
        return S_OK;
    }

private:
    std::atomic<ULONG> refs_{1};
};

HRESULT setRegString(const wchar_t* subKey, const wchar_t* valueName,
                     const wchar_t* value) {
    HKEY key = nullptr;
    LONG rc = RegCreateKeyExW(HKEY_CURRENT_USER, subKey, 0, nullptr, 0,
                              KEY_SET_VALUE, nullptr, &key, nullptr);
    if (rc != ERROR_SUCCESS) return HRESULT_FROM_WIN32(rc);
    rc = RegSetValueExW(key, valueName, 0, REG_SZ,
                        reinterpret_cast<const BYTE*>(value),
                        static_cast<DWORD>((std::wcslen(value) + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
    return HRESULT_FROM_WIN32(rc);
}
} // namespace

extern "C" BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_instance = instance;
        DisableThreadLibraryCalls(instance);
    }
    return TRUE;
}
extern "C" __declspec(dllexport) HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID riid,
                                            void** ppv) {
    if (ppv == nullptr) return E_POINTER;
    *ppv = nullptr;
    if (clsid != kClsid) return CLASS_E_CLASSNOTAVAILABLE;
    auto* factory = new (std::nothrow) Factory();
    if (factory == nullptr) return E_OUTOFMEMORY;
    const HRESULT hr = factory->QueryInterface(riid, ppv);
    factory->Release();
    return hr;
}
extern "C" __declspec(dllexport) HRESULT WINAPI DllCanUnloadNow() {
    return g_refs.load() == 0 ? S_OK : S_FALSE;
}
extern "C" __declspec(dllexport) HRESULT WINAPI DllRegisterServer() {
    wchar_t path[MAX_PATH];
    if (GetModuleFileNameW(g_instance, path, MAX_PATH) == 0) return E_FAIL;
    wchar_t key[MAX_PATH];
    std::swprintf(key, MAX_PATH, L"Software\\Classes\\CLSID\\%s", kClsidText);
    HRESULT hr = setRegString(key, nullptr, L"LightPlay Thumbnail Provider");
    if (FAILED(hr)) return hr;
    std::swprintf(key, MAX_PATH, L"Software\\Classes\\CLSID\\%s\\InProcServer32",
                  kClsidText);
    hr = setRegString(key, nullptr, path);
    if (FAILED(hr)) return hr;
    hr = setRegString(key, L"ThreadingModel", L"Apartment");
    if (FAILED(hr)) return hr;
    for (const wchar_t* ext : kExtensions) {
        std::swprintf(key, MAX_PATH, L"Software\\Classes\\%s\\shellex\\%s", ext,
                      kHandlerKey);
        hr = setRegString(key, nullptr, kClsidText);
        if (FAILED(hr)) return hr;
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return S_OK;
}
extern "C" __declspec(dllexport) HRESULT WINAPI DllUnregisterServer() {
    wchar_t key[MAX_PATH];
    for (const wchar_t* ext : kExtensions) {
        std::swprintf(key, MAX_PATH, L"Software\\Classes\\%s\\shellex\\%s", ext,
                      kHandlerKey);
        RegDeleteKeyW(HKEY_CURRENT_USER, key);
    }
    std::swprintf(key, MAX_PATH, L"Software\\Classes\\CLSID\\%s", kClsidText);
    SHDeleteKeyW(HKEY_CURRENT_USER, key);
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return S_OK;
}
