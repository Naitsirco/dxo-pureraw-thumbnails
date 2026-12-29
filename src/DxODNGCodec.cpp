#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincodec.h>
#include <thumbcache.h>
#include <propsys.h>
#include <shlwapi.h>
#include <shlobj.h>
#include <objbase.h>
#include <cstdint>
#include <cstring>
#include "DNGParser.h"

extern "C" void __cxa_pure_virtual() {
    TerminateProcess(GetCurrentProcess(), 1);
}

// {B8E7A1F2-4D3C-4E9B-8A1F-6C2D9E4B7A01}
static const GUID CLSID_DxODNGDecoder =
{ 0xb8e7a1f2, 0x4d3c, 0x4e9b, { 0x8a, 0x1f, 0x6c, 0x2d, 0x9e, 0x4b, 0x7a, 0x01 } };

// {B8E7A1F2-4D3C-4E9B-8A1F-6C2D9E4B7A03}
static const GUID CLSID_DxODNGThumbnailProvider =
{ 0xb8e7a1f2, 0x4d3c, 0x4e9b, { 0x8a, 0x1f, 0x6c, 0x2d, 0x9e, 0x4b, 0x7a, 0x03 } };

static const wchar_t* kDecoderCLSIDStr   = L"{B8E7A1F2-4D3C-4E9B-8A1F-6C2D9E4B7A01}";
static const wchar_t* kThumbCLSIDStr     = L"{B8E7A1F2-4D3C-4E9B-8A1F-6C2D9E4B7A03}";
static const wchar_t* kJpegContainerStr  = L"{19E4A5AA-5662-4FC5-A0C0-1758028E1057}";
static const wchar_t* kWICDecodersCat    = L"{7ED96837-96F0-4812-B211-F13C24117ED3}";
static const wchar_t* kThumbHandlerIID   = L"{E357FCCD-A995-4576-B01F-234630154E96}";
static const wchar_t* kPhotoThumbCLSID   = L"{C7657C4A-9F68-40fa-A4DF-96BC08EB3551}";

static HMODULE g_hModule = nullptr;
static volatile LONG g_dllRefCount = 0;

static bool StreamReadAt(IStream* pStream, uint64_t offset, void* buffer, size_t length) {
    LARGE_INTEGER li;
    li.QuadPart = static_cast<LONGLONG>(offset);
    if (FAILED(pStream->Seek(li, STREAM_SEEK_SET, nullptr)))
        return false;

    size_t totalRead = 0;
    BYTE* dst = static_cast<BYTE*>(buffer);
    while (totalRead < length) {
        ULONG toRead = static_cast<ULONG>((length - totalRead) > 0x1000000 ? 0x1000000 : (length - totalRead));
        ULONG bytesRead = 0;
        HRESULT hr = pStream->Read(dst + totalRead, toRead, &bytesRead);
        if (FAILED(hr) || bytesRead == 0)
            return false;
        totalRead += bytesRead;
    }
    return true;
}

struct BufferedStreamReader {
    IStream* pStream = nullptr;
    uint64_t fileSize = 0;
    uint64_t cacheStart = 0;
    ByteBuffer cache;

    bool read(uint64_t offset, void* buffer, size_t length) {
        if (offset > fileSize || length > fileSize - offset)
            return false;
        if (length >= 65536)
            return StreamReadAt(pStream, offset, buffer, length);

        if (cache.size > 0 && offset >= cacheStart && offset + length <= cacheStart + cache.size) {
            memcpy(buffer, cache.data + (offset - cacheStart), length);
            return true;
        }

        uint64_t rem = fileSize - offset;
        size_t chunk = static_cast<size_t>(rem < 131072 ? rem : 131072);
        if (chunk < length) chunk = length;
        if (!cache.resize(chunk))
            return false;
        if (!StreamReadAt(pStream, offset, cache.data, chunk)) {
            cache.clear();
            return false;
        }
        cacheStart = offset;
        memcpy(buffer, cache.data, length);
        return true;
    }

    static bool callback(void* ctx, uint64_t offset, void* buffer, size_t length) {
        return static_cast<BufferedStreamReader*>(ctx)->read(offset, buffer, length);
    }
};

static bool ProbePreviewFromStream(IStream* pStream) {
    if (!pStream) return false;
    STATSTG st = {};
    if (FAILED(pStream->Stat(&st, STATFLAG_NONAME)))
        return false;
    uint64_t fileSize = st.cbSize.QuadPart;
    if (fileSize < 16)
        return false;

    BufferedStreamReader reader;
    reader.pStream = pStream;
    reader.fileSize = fileSize;
    DNGParser parser(&BufferedStreamReader::callback, &reader, fileSize);
    return parser.hasValidPreview(256, 256);
}

static bool ExtractPreviewFromStream(IStream* pStream, DNGPreview& outPreview) {
    if (!pStream) return false;
    STATSTG st = {};
    if (FAILED(pStream->Stat(&st, STATFLAG_NONAME)))
        return false;
    uint64_t fileSize = st.cbSize.QuadPart;
    if (fileSize < 16)
        return false;

    BufferedStreamReader reader;
    reader.pStream = pStream;
    reader.fileSize = fileSize;
    DNGParser parser(&BufferedStreamReader::callback, &reader, fileSize);
    outPreview = parser.extractBestPreview(256, 256);
    return outPreview.valid;
}

static WICBitmapTransformOptions OrientationToWICTransform(uint16_t orient) {
    switch (orient) {
        case 2: return WICBitmapTransformFlipHorizontal;
        case 3: return WICBitmapTransformRotate180;
        case 4: return WICBitmapTransformFlipVertical;
        case 5: return static_cast<WICBitmapTransformOptions>(WICBitmapTransformRotate90 | WICBitmapTransformFlipHorizontal);
        case 6: return WICBitmapTransformRotate90;
        case 7: return static_cast<WICBitmapTransformOptions>(WICBitmapTransformRotate270 | WICBitmapTransformFlipHorizontal);
        case 8: return WICBitmapTransformRotate270;
        default: return WICBitmapTransformRotate0;
    }
}

static uint16_t ReadJpegExifOrientation(IWICBitmapFrameDecode* pFrame) {
    if (!pFrame) return 1;
    IWICMetadataQueryReader* pReader = nullptr;
    uint16_t orient = 1;
    if (SUCCEEDED(pFrame->GetMetadataQueryReader(&pReader)) && pReader) {
        PROPVARIANT var;
        PropVariantInit(&var);
        if (SUCCEEDED(pReader->GetMetadataByName(L"/app1/ifd/{ushort=274}", &var))) {
            if (var.vt == VT_UI2 && var.uiVal >= 1 && var.uiVal <= 8)
                orient = var.uiVal;
            PropVariantClear(&var);
        }
        pReader->Release();
    }
    return orient;
}

struct HeapAllocatedObject {
    static void* operator new(size_t sz) noexcept {
        return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sz);
    }
    static void operator delete(void* p) noexcept {
        if (p) HeapFree(GetProcessHeap(), 0, p);
    }
    static void operator delete(void* p, size_t) noexcept {
        if (p) HeapFree(GetProcessHeap(), 0, p);
    }
};

class RotatedBitmapFrame : public IWICBitmapFrameDecode, public HeapAllocatedObject {
private:
    volatile ULONG m_refCount;
    IWICBitmapFrameDecode* m_pInner;
    IWICBitmapSource* m_pRotated;

public:
    RotatedBitmapFrame(IWICBitmapFrameDecode* pInner, IWICBitmapSource* pRotated)
        : m_refCount(1), m_pInner(pInner), m_pRotated(pRotated) {
        if (m_pInner) m_pInner->AddRef();
        if (m_pRotated) m_pRotated->AddRef();
        InterlockedIncrement(&g_dllRefCount);
    }

    ~RotatedBitmapFrame() {
        if (m_pRotated) m_pRotated->Release();
        if (m_pInner) m_pInner->Release();
        InterlockedDecrement(&g_dllRefCount);
    }

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) ||
            IsEqualIID(riid, IID_IWICBitmapSource) ||
            IsEqualIID(riid, IID_IWICBitmapFrameDecode)) {
            *ppv = static_cast<IWICBitmapFrameDecode*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&m_refCount); }
    STDMETHODIMP_(ULONG) Release() override {
        ULONG c = InterlockedDecrement(&m_refCount);
        if (c == 0) delete this;
        return c;
    }

    // IWICBitmapSource (delegated to rotated source)
    STDMETHODIMP GetSize(UINT* puiWidth, UINT* puiHeight) override {
        return m_pRotated ? m_pRotated->GetSize(puiWidth, puiHeight) : E_FAIL;
    }
    STDMETHODIMP GetPixelFormat(WICPixelFormatGUID* pPixelFormat) override {
        return m_pRotated ? m_pRotated->GetPixelFormat(pPixelFormat) : E_FAIL;
    }
    STDMETHODIMP GetResolution(double* pDpiX, double* pDpiY) override {
        return m_pRotated ? m_pRotated->GetResolution(pDpiX, pDpiY) : E_FAIL;
    }
    STDMETHODIMP CopyPalette(IWICPalette* pIPalette) override {
        return m_pRotated ? m_pRotated->CopyPalette(pIPalette) : E_FAIL;
    }
    STDMETHODIMP CopyPixels(const WICRect* prc, UINT cbStride, UINT cbBufferSize, BYTE* pbBuffer) override {
        return m_pRotated ? m_pRotated->CopyPixels(prc, cbStride, cbBufferSize, pbBuffer) : E_FAIL;
    }

    // IWICBitmapFrameDecode
    STDMETHODIMP GetMetadataQueryReader(IWICMetadataQueryReader** ppIMetadataQueryReader) override {
        return m_pInner ? m_pInner->GetMetadataQueryReader(ppIMetadataQueryReader) : E_NOTIMPL;
    }
    STDMETHODIMP GetColorContexts(UINT cCount, IWICColorContext** ppIColorContexts, UINT* pcActualCount) override {
        return m_pInner ? m_pInner->GetColorContexts(cCount, ppIColorContexts, pcActualCount) : E_NOTIMPL;
    }
    STDMETHODIMP GetThumbnail(IWICBitmapSource** ppIThumbnail) override {
        return m_pInner ? m_pInner->GetThumbnail(ppIThumbnail) : E_NOTIMPL;
    }
};

class DxODNGDecoder : public IWICBitmapDecoder, public HeapAllocatedObject {
private:
    volatile ULONG m_refCount;
    CRITICAL_SECTION m_cs;
    IWICBitmapDecoder* m_pJpegDecoder = nullptr;
    IStream* m_pJpegStream = nullptr;
    uint16_t m_dngOrientation = 1;

    void ReleaseInner() {
        if (m_pJpegDecoder) {
            m_pJpegDecoder->Release();
            m_pJpegDecoder = nullptr;
        }
        if (m_pJpegStream) {
            m_pJpegStream->Release();
            m_pJpegStream = nullptr;
        }
        m_dngOrientation = 1;
    }

public:
    DxODNGDecoder() : m_refCount(1) {
        InitializeCriticalSection(&m_cs);
        InterlockedIncrement(&g_dllRefCount);
    }

    ~DxODNGDecoder() {
        ReleaseInner();
        DeleteCriticalSection(&m_cs);
        InterlockedDecrement(&g_dllRefCount);
    }

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IWICBitmapDecoder)) {
            *ppv = static_cast<IWICBitmapDecoder*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&m_refCount); }
    STDMETHODIMP_(ULONG) Release() override {
        ULONG c = InterlockedDecrement(&m_refCount);
        if (c == 0) delete this;
        return c;
    }

    STDMETHODIMP QueryCapability(IStream* pIStream, DWORD* pdwCapability) override {
        if (!pIStream || !pdwCapability) return E_INVALIDARG;
        *pdwCapability = 0;

        LARGE_INTEGER zero = {};
        ULARGE_INTEGER origPos = {};
        pIStream->Seek(zero, STREAM_SEEK_CUR, &origPos);

        bool ok = ProbePreviewFromStream(pIStream);

        LARGE_INTEGER restore;
        restore.QuadPart = static_cast<LONGLONG>(origPos.QuadPart);
        pIStream->Seek(restore, STREAM_SEEK_SET, nullptr);

        if (!ok) return WINCODEC_ERR_BADIMAGE;
        *pdwCapability = WICBitmapDecoderCapabilityCanDecodeAllImages |
                         WICBitmapDecoderCapabilityCanDecodeThumbnail |
                         WICBitmapDecoderCapabilityCanEnumerateMetadata;
        return S_OK;
    }

    STDMETHODIMP Initialize(IStream* pIStream, WICDecodeOptions cacheOptions) override {
        if (!pIStream) return E_INVALIDARG;
        EnterCriticalSection(&m_cs);
        ReleaseInner();

        DNGPreview preview;
        if (!ExtractPreviewFromStream(pIStream, preview)) {
            LeaveCriticalSection(&m_cs);
            return WINCODEC_ERR_BADIMAGE;
        }
        m_dngOrientation = preview.orientation;

        m_pJpegStream = SHCreateMemStream(preview.jpegData.data, static_cast<UINT>(preview.jpegData.size));
        if (!m_pJpegStream) {
            LeaveCriticalSection(&m_cs);
            return E_OUTOFMEMORY;
        }

        HRESULT hr = CoCreateInstance(
            CLSID_WICJpegDecoder,
            nullptr,
            CLSCTX_INPROC_SERVER,
            IID_IWICBitmapDecoder,
            reinterpret_cast<void**>(&m_pJpegDecoder)
        );
        if (FAILED(hr)) {
            ReleaseInner();
            LeaveCriticalSection(&m_cs);
            return hr;
        }

        hr = m_pJpegDecoder->Initialize(m_pJpegStream, cacheOptions);
        if (FAILED(hr)) {
            ReleaseInner();
            LeaveCriticalSection(&m_cs);
            return hr;
        }

        LeaveCriticalSection(&m_cs);
        return S_OK;
    }

    STDMETHODIMP GetContainerFormat(GUID* pguidContainerFormat) override {
        if (!pguidContainerFormat) return E_INVALIDARG;
        *pguidContainerFormat = GUID_ContainerFormatJpeg;
        return S_OK;
    }

    STDMETHODIMP GetDecoderInfo(IWICBitmapDecoderInfo** ppIDecoderInfo) override {
        if (!ppIDecoderInfo) return E_INVALIDARG;
        *ppIDecoderInfo = nullptr;

        IWICImagingFactory* pFactory = nullptr;
        HRESULT hr = CoCreateInstance(
            CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
            IID_IWICImagingFactory, reinterpret_cast<void**>(&pFactory)
        );
        if (FAILED(hr)) return hr;

        IWICComponentInfo* pInfo = nullptr;
        hr = pFactory->CreateComponentInfo(CLSID_DxODNGDecoder, &pInfo);
        if (SUCCEEDED(hr)) {
            hr = pInfo->QueryInterface(IID_IWICBitmapDecoderInfo, reinterpret_cast<void**>(ppIDecoderInfo));
            pInfo->Release();
        }
        pFactory->Release();
        return hr;
    }

    STDMETHODIMP CopyPalette(IWICPalette* pIPalette) override {
        return m_pJpegDecoder ? m_pJpegDecoder->CopyPalette(pIPalette) : WINCODEC_ERR_NOTINITIALIZED;
    }

    STDMETHODIMP GetMetadataQueryReader(IWICMetadataQueryReader** ppIMetadataQueryReader) override {
        return m_pJpegDecoder ? m_pJpegDecoder->GetMetadataQueryReader(ppIMetadataQueryReader) : WINCODEC_ERR_NOTINITIALIZED;
    }

    STDMETHODIMP GetPreview(IWICBitmapSource** ppIBitmapSource) override {
        if (!ppIBitmapSource) return E_INVALIDARG;
        *ppIBitmapSource = nullptr;
        IWICBitmapFrameDecode* pFrame = nullptr;
        HRESULT hr = GetFrame(0, &pFrame);
        if (SUCCEEDED(hr) && pFrame) {
            hr = pFrame->QueryInterface(IID_IWICBitmapSource, reinterpret_cast<void**>(ppIBitmapSource));
            pFrame->Release();
        }
        return hr;
    }

    STDMETHODIMP GetColorContexts(UINT cCount, IWICColorContext** ppIColorContexts, UINT* pcActualCount) override {
        return m_pJpegDecoder ? m_pJpegDecoder->GetColorContexts(cCount, ppIColorContexts, pcActualCount) : WINCODEC_ERR_NOTINITIALIZED;
    }

    STDMETHODIMP GetThumbnail(IWICBitmapSource** ppIThumbnail) override {
        if (!m_pJpegDecoder) return WINCODEC_ERR_NOTINITIALIZED;
        HRESULT hr = m_pJpegDecoder->GetThumbnail(ppIThumbnail);
        if (FAILED(hr)) hr = GetPreview(ppIThumbnail);
        return hr;
    }

    STDMETHODIMP GetFrameCount(UINT* pCount) override {
        if (!pCount) return E_INVALIDARG;
        if (!m_pJpegDecoder) {
            *pCount = 0;
            return WINCODEC_ERR_NOTINITIALIZED;
        }
        return m_pJpegDecoder->GetFrameCount(pCount);
    }

    STDMETHODIMP GetFrame(UINT index, IWICBitmapFrameDecode** ppIBitmapFrame) override {
        if (!ppIBitmapFrame) return E_INVALIDARG;
        *ppIBitmapFrame = nullptr;
        if (!m_pJpegDecoder) return WINCODEC_ERR_NOTINITIALIZED;

        IWICBitmapFrameDecode* pFrame = nullptr;
        HRESULT hr = m_pJpegDecoder->GetFrame(index, &pFrame);
        if (FAILED(hr) || !pFrame) return hr;

        uint16_t jpegOrient = ReadJpegExifOrientation(pFrame);
        uint16_t finalOrient = (jpegOrient > 1 && jpegOrient <= 8) ? jpegOrient : m_dngOrientation;
        WICBitmapTransformOptions transform = OrientationToWICTransform(finalOrient);

        if (transform == WICBitmapTransformRotate0) {
            *ppIBitmapFrame = pFrame;
            return S_OK;
        }

        IWICImagingFactory* pFactory = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                       IID_IWICImagingFactory, reinterpret_cast<void**>(&pFactory))) && pFactory) {
            IWICBitmapSource* pSrc = pFrame;
            pSrc->AddRef();

            // Cache decoded JPEG before rotating so 90/270-degree rotation stays fast
            IWICBitmap* pCached = nullptr;
            if (SUCCEEDED(pFactory->CreateBitmapFromSource(pSrc, WICBitmapCacheOnLoad, &pCached)) && pCached) {
                pSrc->Release();
                pSrc = pCached;
                pSrc->AddRef();
                pCached->Release();
            }

            IWICBitmapFlipRotator* pRotator = nullptr;
            if (SUCCEEDED(pFactory->CreateBitmapFlipRotator(&pRotator)) && pRotator) {
                if (SUCCEEDED(pRotator->Initialize(pSrc, transform))) {
                    RotatedBitmapFrame* pWrapped = new RotatedBitmapFrame(pFrame, pRotator);
                    if (pWrapped) {
                        *ppIBitmapFrame = pWrapped;
                        pRotator->Release();
                        pSrc->Release();
                        pFactory->Release();
                        pFrame->Release();
                        return S_OK;
                    }
                }
                pRotator->Release();
            }
            pSrc->Release();
            pFactory->Release();
        }

        *ppIBitmapFrame = pFrame;
        return S_OK;
    }
};

class DxODNGThumbnailProvider : public IThumbnailProvider, public IInitializeWithStream, public HeapAllocatedObject {
private:
    volatile ULONG m_refCount;
    IStream* m_pStream = nullptr;

public:
    DxODNGThumbnailProvider() : m_refCount(1) {
        InterlockedIncrement(&g_dllRefCount);
    }

    ~DxODNGThumbnailProvider() {
        if (m_pStream) {
            m_pStream->Release();
            m_pStream = nullptr;
        }
        InterlockedDecrement(&g_dllRefCount);
    }

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, __uuidof(IThumbnailProvider))) {
            *ppv = static_cast<IThumbnailProvider*>(this);
            AddRef();
            return S_OK;
        }
        if (IsEqualIID(riid, __uuidof(IInitializeWithStream))) {
            *ppv = static_cast<IInitializeWithStream*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&m_refCount); }
    STDMETHODIMP_(ULONG) Release() override {
        ULONG c = InterlockedDecrement(&m_refCount);
        if (c == 0) delete this;
        return c;
    }

    STDMETHODIMP Initialize(IStream* pstream, DWORD) override {
        if (!pstream) return E_INVALIDARG;
        if (m_pStream) return HRESULT_FROM_WIN32(ERROR_ALREADY_INITIALIZED);
        m_pStream = pstream;
        m_pStream->AddRef();
        return S_OK;
    }

    STDMETHODIMP GetThumbnail(UINT cx, HBITMAP* phbmp, WTS_ALPHATYPE* pdwAlpha) override {
        if (!phbmp || !pdwAlpha) return E_INVALIDARG;
        *phbmp = nullptr;
        *pdwAlpha = WTSAT_UNKNOWN;
        if (!m_pStream || cx == 0) return E_UNEXPECTED;

        UINT targetCx = (cx < 1024) ? cx : 1024;

        DNGPreview preview;
        if (!ExtractPreviewFromStream(m_pStream, preview)) {
            return E_FAIL;
        }

        IWICImagingFactory* pFactory = nullptr;
        HRESULT hr = CoCreateInstance(
            CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
            IID_IWICImagingFactory, reinterpret_cast<void**>(&pFactory)
        );
        if (FAILED(hr) || !pFactory) return FAILED(hr) ? hr : E_FAIL;

        IStream* pJpegStream = SHCreateMemStream(preview.jpegData.data, static_cast<UINT>(preview.jpegData.size));
        if (!pJpegStream) {
            pFactory->Release();
            return E_OUTOFMEMORY;
        }

        IWICBitmapDecoder* pDecoder = nullptr;
        hr = CoCreateInstance(CLSID_WICJpegDecoder, nullptr, CLSCTX_INPROC_SERVER,
                              IID_IWICBitmapDecoder, reinterpret_cast<void**>(&pDecoder));
        if (SUCCEEDED(hr) && pDecoder) {
            hr = pDecoder->Initialize(pJpegStream, WICDecodeMetadataCacheOnDemand);
        }

        if (FAILED(hr) || !pDecoder) {
            if (pDecoder) pDecoder->Release();
            pJpegStream->Release();
            pFactory->Release();
            return FAILED(hr) ? hr : E_FAIL;
        }

        IWICBitmapFrameDecode* pFrame = nullptr;
        hr = pDecoder->GetFrame(0, &pFrame);
        if (SUCCEEDED(hr) && pFrame) {
            uint16_t jpegOrient = ReadJpegExifOrientation(pFrame);
            uint16_t finalOrient = (jpegOrient != 1) ? jpegOrient : preview.orientation;

            UINT srcW = 0, srcH = 0;
            hr = pFrame->GetSize(&srcW, &srcH);
            if (SUCCEEDED(hr) && srcW > 0 && srcH > 0 && srcW <= 16384 && srcH <= 16384) {
                bool swapWH = (finalOrient >= 5 && finalOrient <= 8);
                UINT rotW = swapWH ? srcH : srcW;
                UINT rotH = swapWH ? srcW : srcH;

                UINT dstW = rotW, dstH = rotH;
                if (rotW > targetCx || rotH > targetCx) {
                    if (rotW >= rotH) {
                        dstW = targetCx;
                        dstH = static_cast<UINT>((static_cast<uint64_t>(rotH) * targetCx + rotW / 2) / rotW);
                        if (dstH < 1) dstH = 1;
                    } else {
                        dstH = targetCx;
                        dstW = static_cast<UINT>((static_cast<uint64_t>(rotW) * targetCx + rotH / 2) / rotH);
                        if (dstW < 1) dstW = 1;
                    }
                }

                UINT scaleW = swapWH ? dstH : dstW;
                UINT scaleH = swapWH ? dstW : dstH;

                IWICBitmapSource* pWork = pFrame;
                pWork->AddRef();

                IWICBitmapScaler* pScaler = nullptr;
                if (SUCCEEDED(pFactory->CreateBitmapScaler(&pScaler)) && pScaler) {
                    if (SUCCEEDED(pScaler->Initialize(pWork, scaleW, scaleH, WICBitmapInterpolationModeLinear))) {
                        pWork->Release();
                        pWork = pScaler;
                        pWork->AddRef();
                    }
                    pScaler->Release();
                }

                WICBitmapTransformOptions transform = OrientationToWICTransform(finalOrient);
                if (transform != WICBitmapTransformRotate0) {
                    // Materialize the tiny scaled image into an in-memory IWICBitmap BEFORE rotating!
                    // Without this, IWICBitmapFlipRotator(90/270) pulls columns from IWICBitmapScaler,
                    // causing WICJpegDecoder to re-decode the entire 26MP JPEG hundreds of times!
                    IWICBitmap* pCachedBmp = nullptr;
                    if (SUCCEEDED(pFactory->CreateBitmapFromSource(pWork, WICBitmapCacheOnLoad, &pCachedBmp)) && pCachedBmp) {
                        pWork->Release();
                        pWork = pCachedBmp;
                        pWork->AddRef();
                        pCachedBmp->Release();
                    }

                    IWICBitmapFlipRotator* pRotator = nullptr;
                    if (SUCCEEDED(pFactory->CreateBitmapFlipRotator(&pRotator)) && pRotator) {
                        if (SUCCEEDED(pRotator->Initialize(pWork, transform))) {
                            pWork->Release();
                            pWork = pRotator;
                            pWork->AddRef();
                        }
                        pRotator->Release();
                    }
                }

                WICPixelFormatGUID pf = {};
                if (SUCCEEDED(pWork->GetPixelFormat(&pf)) && !IsEqualGUID(pf, GUID_WICPixelFormat32bppBGRA)) {
                    IWICFormatConverter* pConv = nullptr;
                    if (SUCCEEDED(pFactory->CreateFormatConverter(&pConv)) && pConv) {
                        if (SUCCEEDED(pConv->Initialize(pWork, GUID_WICPixelFormat32bppBGRA,
                                                        WICBitmapDitherTypeNone, nullptr, 0.0,
                                                        WICBitmapPaletteTypeCustom))) {
                            pWork->Release();
                            pWork = pConv;
                            pWork->AddRef();
                        }
                        pConv->Release();
                    }
                }

                UINT outW = 0, outH = 0;
                hr = pWork->GetSize(&outW, &outH);
                if (SUCCEEDED(hr) && outW > 0 && outH > 0) {
                    BITMAPINFO bmi = {};
                    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                    bmi.bmiHeader.biWidth = static_cast<LONG>(outW);
                    bmi.bmiHeader.biHeight = -static_cast<LONG>(outH);
                    bmi.bmiHeader.biPlanes = 1;
                    bmi.bmiHeader.biBitCount = 32;
                    bmi.bmiHeader.biCompression = BI_RGB;

                    void* pvBits = nullptr;
                    HBITMAP hBmp = CreateDIBSection(nullptr, &bmi, DIB_RGB_COLORS, &pvBits, nullptr, 0);
                    if (hBmp && pvBits) {
                        UINT stride = outW * 4;
                        UINT bufSize = stride * outH;
                        hr = pWork->CopyPixels(nullptr, stride, bufSize, static_cast<BYTE*>(pvBits));
                        if (SUCCEEDED(hr)) {
                            *phbmp = hBmp;
                            *pdwAlpha = WTSAT_RGB;
                        } else {
                            DeleteObject(hBmp);
                        }
                    } else {
                        hr = E_OUTOFMEMORY;
                    }
                }
                pWork->Release();
            } else {
                hr = E_FAIL;
            }
            pFrame->Release();
        }

        pDecoder->Release();
        pJpegStream->Release();
        pFactory->Release();
        return hr;
    }
};

class DxOClassFactory : public IClassFactory, public HeapAllocatedObject {
private:
    volatile ULONG m_refCount;
    CLSID m_clsid;
public:
    explicit DxOClassFactory(REFCLSID clsid) : m_refCount(1), m_clsid(clsid) { InterlockedIncrement(&g_dllRefCount); }
    ~DxOClassFactory() { InterlockedDecrement(&g_dllRefCount); }

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IClassFactory)) {
            *ppv = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&m_refCount); }
    STDMETHODIMP_(ULONG) Release() override {
        ULONG c = InterlockedDecrement(&m_refCount);
        if (c == 0) delete this;
        return c;
    }

    STDMETHODIMP CreateInstance(IUnknown* pUnkOuter, REFIID riid, void** ppv) override {
        if (pUnkOuter) return CLASS_E_NOAGGREGATION;
        if (IsEqualCLSID(m_clsid, CLSID_DxODNGDecoder)) {
            DxODNGDecoder* pObj = new DxODNGDecoder();
            if (!pObj) return E_OUTOFMEMORY;
            HRESULT hr = pObj->QueryInterface(riid, ppv);
            pObj->Release();
            return hr;
        }
        if (IsEqualCLSID(m_clsid, CLSID_DxODNGThumbnailProvider)) {
            DxODNGThumbnailProvider* pObj = new DxODNGThumbnailProvider();
            if (!pObj) return E_OUTOFMEMORY;
            HRESULT hr = pObj->QueryInterface(riid, ppv);
            pObj->Release();
            return hr;
        }
        return CLASS_E_CLASSNOTAVAILABLE;
    }

    STDMETHODIMP LockServer(BOOL fLock) override {
        if (fLock) InterlockedIncrement(&g_dllRefCount);
        else InterlockedDecrement(&g_dllRefCount);
        return S_OK;
    }
};

static LONG SetRegString(HKEY root, const wchar_t* subKey, const wchar_t* name, const wchar_t* value) {
    HKEY hKey = nullptr;
    LONG res = RegCreateKeyExW(root, subKey, 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_WRITE, nullptr, &hKey, nullptr);
    if (res != ERROR_SUCCESS) return res;
    res = RegSetValueExW(hKey, name, 0, REG_SZ,
                         reinterpret_cast<const BYTE*>(value),
                         static_cast<DWORD>((wcslen(value) + 1) * sizeof(wchar_t)));
    RegCloseKey(hKey);
    return res;
}

static LONG SetRegDword(HKEY root, const wchar_t* subKey, const wchar_t* name, DWORD value) {
    HKEY hKey = nullptr;
    LONG res = RegCreateKeyExW(root, subKey, 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_WRITE, nullptr, &hKey, nullptr);
    if (res != ERROR_SUCCESS) return res;
    res = RegSetValueExW(hKey, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
    RegCloseKey(hKey);
    return res;
}

static LONG SetRegBinary(HKEY root, const wchar_t* subKey, const wchar_t* name, const BYTE* data, DWORD size) {
    HKEY hKey = nullptr;
    LONG res = RegCreateKeyExW(root, subKey, 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_WRITE, nullptr, &hKey, nullptr);
    if (res != ERROR_SUCCESS) return res;
    res = RegSetValueExW(hKey, name, 0, REG_BINARY, data, size);
    RegCloseKey(hKey);
    return res;
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID) {
    if (ul_reason_for_call == DLL_PROCESS_ATTACH) {
        g_hModule = hModule;
        DisableThreadLibraryCalls(hModule);
    }
    return TRUE;
}

STDAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, void** ppv) {
    if (!IsEqualCLSID(rclsid, CLSID_DxODNGDecoder) &&
        !IsEqualCLSID(rclsid, CLSID_DxODNGThumbnailProvider))
        return CLASS_E_CLASSNOTAVAILABLE;
    DxOClassFactory* pFactory = new DxOClassFactory(rclsid);
    if (!pFactory) return E_OUTOFMEMORY;
    HRESULT hr = pFactory->QueryInterface(riid, ppv);
    pFactory->Release();
    return hr;
}

STDAPI DllCanUnloadNow() {
    return (g_dllRefCount == 0) ? S_OK : S_FALSE;
}

STDAPI DllRegisterServer() {
    wchar_t modulePath[MAX_PATH] = {};
    if (GetModuleFileNameW(g_hModule, modulePath, MAX_PATH) == 0)
        return HRESULT_FROM_WIN32(GetLastError());

    const wchar_t* clsidKey = L"CLSID\\{B8E7A1F2-4D3C-4E9B-8A1F-6C2D9E4B7A01}";
    const wchar_t* inprocKey = L"CLSID\\{B8E7A1F2-4D3C-4E9B-8A1F-6C2D9E4B7A01}\\InprocServer32";

    SetRegString(HKEY_CLASSES_ROOT, clsidKey, nullptr, L"DxO DNG WIC Decoder");
    SetRegDword(HKEY_CLASSES_ROOT, clsidKey, L"ArbitrationPriority", 0);
    SetRegString(HKEY_CLASSES_ROOT, clsidKey, L"Author", L"DxO DNG Codec");
    SetRegString(HKEY_CLASSES_ROOT, clsidKey, L"ColorManagementVersion", L"1.0.0.0");
    SetRegString(HKEY_CLASSES_ROOT, clsidKey, L"Description", L"WIC Decoder for DxO DNG 1.7 embedded previews");
    SetRegString(HKEY_CLASSES_ROOT, clsidKey, L"FriendlyName", L"DxO DNG Decoder");
    SetRegString(HKEY_CLASSES_ROOT, clsidKey, L"Version", L"1.3.0.0");
    SetRegString(HKEY_CLASSES_ROOT, clsidKey, L"SpecVersion", L"1.0.0.0");
    SetRegString(HKEY_CLASSES_ROOT, clsidKey, L"Vendor", L"{B8E7A1F2-4D3C-4E9B-8A1F-6C2D9E4B7A00}");
    SetRegString(HKEY_CLASSES_ROOT, clsidKey, L"ContainerFormat", kJpegContainerStr);
    SetRegString(HKEY_CLASSES_ROOT, clsidKey, L"FileExtensions", L".dng,.DNG");
    SetRegString(HKEY_CLASSES_ROOT, clsidKey, L"MimeTypes", L"image/x-adobe-dng,image/dng,image/DNG");
    SetRegDword(HKEY_CLASSES_ROOT, clsidKey, L"SupportAnimation", 0);
    SetRegDword(HKEY_CLASSES_ROOT, clsidKey, L"SupportChromaKey", 0);
    SetRegDword(HKEY_CLASSES_ROOT, clsidKey, L"SupportLossless", 0);
    SetRegDword(HKEY_CLASSES_ROOT, clsidKey, L"SupportMultiframe", 0);

    SetRegString(HKEY_CLASSES_ROOT, inprocKey, nullptr, modulePath);
    SetRegString(HKEY_CLASSES_ROOT, inprocKey, L"ThreadingModel", L"Both");

    SetRegString(HKEY_CLASSES_ROOT, L"CLSID\\{B8E7A1F2-4D3C-4E9B-8A1F-6C2D9E4B7A01}\\Formats\\{6FDDC324-4E03-4BFE-B185-3D77768DC90D}", nullptr, L"");
    SetRegString(HKEY_CLASSES_ROOT, L"CLSID\\{B8E7A1F2-4D3C-4E9B-8A1F-6C2D9E4B7A01}\\Formats\\{6FDDC324-4E03-4BFE-B185-3D77768DC90F}", nullptr, L"");

    const wchar_t* pat0 = L"CLSID\\{B8E7A1F2-4D3C-4E9B-8A1F-6C2D9E4B7A01}\\Patterns\\0";
    const BYTE p0Pat[] = { 'I', 'I', 0x2A, 0x00 };
    const BYTE p0Mask[] = { 0xFF, 0xFF, 0xFF, 0xFF };
    SetRegDword(HKEY_CLASSES_ROOT, pat0, L"Position", 0);
    SetRegDword(HKEY_CLASSES_ROOT, pat0, L"Length", 4);
    SetRegBinary(HKEY_CLASSES_ROOT, pat0, L"Pattern", p0Pat, sizeof(p0Pat));
    SetRegBinary(HKEY_CLASSES_ROOT, pat0, L"Mask", p0Mask, sizeof(p0Mask));

    const wchar_t* pat1 = L"CLSID\\{B8E7A1F2-4D3C-4E9B-8A1F-6C2D9E4B7A01}\\Patterns\\1";
    const BYTE p1Pat[] = { 'M', 'M', 0x00, 0x2A };
    const BYTE p1Mask[] = { 0xFF, 0xFF, 0xFF, 0xFF };
    SetRegDword(HKEY_CLASSES_ROOT, pat1, L"Position", 0);
    SetRegDword(HKEY_CLASSES_ROOT, pat1, L"Length", 4);
    SetRegBinary(HKEY_CLASSES_ROOT, pat1, L"Pattern", p1Pat, sizeof(p1Pat));
    SetRegBinary(HKEY_CLASSES_ROOT, pat1, L"Mask", p1Mask, sizeof(p1Mask));

    const wchar_t* catKey = L"CLSID\\{7ED96837-96F0-4812-B211-F13C24117ED3}\\Instance\\{B8E7A1F2-4D3C-4E9B-8A1F-6C2D9E4B7A01}";
    SetRegString(HKEY_CLASSES_ROOT, catKey, L"CLSID", kDecoderCLSIDStr);
    SetRegString(HKEY_CLASSES_ROOT, catKey, L"FriendlyName", L"DxO DNG Decoder");

    SetRegString(HKEY_CLASSES_ROOT, L"CLSID\\{B8E7A1F2-4D3C-4E9B-8A1F-6C2D9E4B7A03}", nullptr, L"DxO DNG Thumbnail Provider");
    SetRegString(HKEY_CLASSES_ROOT, L"CLSID\\{B8E7A1F2-4D3C-4E9B-8A1F-6C2D9E4B7A03}\\InprocServer32", nullptr, modulePath);
    SetRegString(HKEY_CLASSES_ROOT, L"CLSID\\{B8E7A1F2-4D3C-4E9B-8A1F-6C2D9E4B7A03}\\InprocServer32", L"ThreadingModel", L"Both");

    SetRegString(HKEY_LOCAL_MACHINE,
                 L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Shell Extensions\\Approved",
                 kThumbCLSIDStr,
                 L"DxO DNG Thumbnail Provider");

    SetRegString(HKEY_CLASSES_ROOT, L".dng", L"PerceivedType", L"image");
    SetRegString(HKEY_CLASSES_ROOT, L".dng", L"Content Type", L"image/x-adobe-dng");
    SetRegString(HKEY_CLASSES_ROOT, L".dng\\ShellEx\\{E357FCCD-A995-4576-B01F-234630154E96}", nullptr, kThumbCLSIDStr);
    SetRegString(HKEY_CLASSES_ROOT, L"SystemFileAssociations\\.dng\\ShellEx\\{E357FCCD-A995-4576-B01F-234630154E96}", nullptr, kThumbCLSIDStr);

    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return S_OK;
}

STDAPI DllUnregisterServer() {
    RegDeleteTreeW(HKEY_CLASSES_ROOT, L"CLSID\\{7ED96837-96F0-4812-B211-F13C24117ED3}\\Instance\\{B8E7A1F2-4D3C-4E9B-8A1F-6C2D9E4B7A01}");
    RegDeleteTreeW(HKEY_CLASSES_ROOT, L"CLSID\\{B8E7A1F2-4D3C-4E9B-8A1F-6C2D9E4B7A01}");
    RegDeleteTreeW(HKEY_CLASSES_ROOT, L"CLSID\\{B8E7A1F2-4D3C-4E9B-8A1F-6C2D9E4B7A03}");
    SetRegString(HKEY_CLASSES_ROOT, L".dng\\ShellEx\\{E357FCCD-A995-4576-B01F-234630154E96}", nullptr, kPhotoThumbCLSID);
    RegDeleteTreeW(HKEY_CLASSES_ROOT, L"SystemFileAssociations\\.dng\\ShellEx\\{E357FCCD-A995-4576-B01F-234630154E96}");

    HKEY hApproved = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Shell Extensions\\Approved",
                      0, KEY_SET_VALUE, &hApproved) == ERROR_SUCCESS) {
        RegDeleteValueW(hApproved, kThumbCLSIDStr);
        RegCloseKey(hApproved);
    }

    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return S_OK;
}
