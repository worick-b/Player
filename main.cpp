#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <commdlg.h>
#include <mmsystem.h>
#include <dwmapi.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <mfapi.h>
#include <mfmediaengine.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "ShawarmaUI.h"

using Microsoft::WRL::ComPtr;

constexpr UINT kMsgUrlReady   = WM_USER + 1;
constexpr UINT kMsgStatusText = WM_USER + 2;
constexpr UINT kMsgPlayNext   = WM_USER + 3;

struct PlaylistItem {
    std::wstring input;
    std::wstring title;
    bool isLocal = false;
};

struct VideoPayload {
    std::wstring url;
    std::wstring title;
};

static HWND g_hWnd = nullptr;
static ComPtr<ID3D11Device> g_d3dDevice;
static ComPtr<ID3D11DeviceContext> g_d3dContext;
static ComPtr<IDXGISwapChain1> g_swapChain;
static ComPtr<ID3D11Texture2D> g_backBuffer;
static ComPtr<ID3D11RenderTargetView> g_rtv;
static ComPtr<IMFMediaEngine> g_mediaEngine;
static ComPtr<ID2D1SolidColorBrush> g_iconBrush;
static ID2D1RenderTarget* g_iconBrushTarget = nullptr;

static ShawarmaUI::Context g_ui;

static std::atomic<bool> g_isBusy(false);
static bool g_isFullscreen = false;
static bool g_alwaysOnTop = false;
static bool g_loopVideo = false;
static bool g_audioOnlyMode = false;
static WINDOWPLACEMENT g_wpPrev{};

static std::vector<PlaylistItem> g_playlist;
static int g_currentIndex = -1;
static std::wstring g_currentTitle = L"Pronto";

static ULONGLONG g_lastMouseMove = 0;
static ULONGLONG g_themeBadgeUntil = 0;
static bool g_cursorVisible = true;
static float g_volume = 1.0f;
static bool g_muted = false;
static bool g_wasSeeking = false;
static float g_seekVal = 0.0f;

static int g_speedIdx = 0;
constexpr std::array<float, 4> g_speeds = { 1.0f, 1.25f, 1.5f, 2.0f };
constexpr std::array<std::string_view, 4> g_speedLabels = { "1.0x", "1.25x", "1.5x", "2.0x" };

static int g_qualIdx = 0;
constexpr std::array<std::string_view, 3> g_qualLabels = { "Auto", "720p", "480p" };
constexpr std::array<std::wstring_view, 3> g_qualFormats = {
    L"b\x5b" L"ext=mp4\x5d/b",
    L"b\x5b" L"height<=720\x5d\x5b" L"ext=mp4\x5d/b\x5b" L"height<=720\x5d/b",
    L"b\x5b" L"height<=480\x5d\x5b" L"ext=mp4\x5d/b\x5b" L"height<=480\x5d/b"
};

static float g_zoom = 1.0f;
static float g_panX = 0.0f;
static float g_panY = 0.0f;
static bool g_isDraggingPan = false;
static POINT g_lastPanPt = {};

static void PostStatus(std::wstring_view text) {
    if (!g_hWnd) return;
    auto* msg = new std::wstring(text);
    PostMessageW(g_hWnd, kMsgStatusText, 0, reinterpret_cast<LPARAM>(msg));
}

[[nodiscard]] static std::wstring GetYtDlpDir() {
    std::array<wchar_t, MAX_PATH> localApp{};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, localApp.data()))) {
        std::wstring dir(localApp.data());
        dir.append(L"\\Worick B. Player");
        CreateDirectoryW(dir.c_str(), nullptr);
        return dir;
    }
    return L".";
}

[[nodiscard]] static std::wstring GetYtDlpExePath() {
    std::wstring path = GetYtDlpDir();
    path.append(L"\\yt-dlp.exe");
    return path;
}

[[nodiscard]] static std::wstring GetSelfExePath() {
    std::array<wchar_t, MAX_PATH> path{};
    GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    return std::wstring(path.data());
}

static void RunHiddenProcess(std::wstring cmd, std::wstring_view workDir, DWORD timeoutMs = INFINITE) {
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    std::wstring workDirCopy(workDir);
    const wchar_t* dirPtr = workDirCopy.empty() ? nullptr : workDirCopy.c_str();
    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, dirPtr, &si, &pi)) {
        WaitForSingleObject(pi.hProcess, timeoutMs);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }
}

static bool ExtractEmbeddedYtDlp() {
    std::wstring exePath = GetYtDlpExePath();
    if (GetFileAttributesW(exePath.c_str()) != INVALID_FILE_ATTRIBUTES) return true;

    std::wstring selfPath = GetSelfExePath();
    HANDLE hFile = CreateFileW(selfPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) return false;

    LARGE_INTEGER fileSize{};
    GetFileSizeEx(hFile, &fileSize);
    if (fileSize.QuadPart <= 16) {
        CloseHandle(hFile);
        return false;
    }

    LARGE_INTEGER footerPos{};
    footerPos.QuadPart = fileSize.QuadPart - 16;
    SetFilePointerEx(hFile, footerPos, nullptr, FILE_BEGIN);

    uint64_t zipSize = 0;
    std::array<char, 8> tag{};
    DWORD readBytes = 0;
    ReadFile(hFile, &zipSize, 8, &readBytes, nullptr);
    ReadFile(hFile, tag.data(), 8, &readBytes, nullptr);

    if (std::memcmp(tag.data(), "YTDLPZIP", 8) != 0 || zipSize == 0 || zipSize > static_cast<uint64_t>(fileSize.QuadPart - 16)) {
        CloseHandle(hFile);
        return false;
    }

    LARGE_INTEGER zipStart{};
    zipStart.QuadPart = fileSize.QuadPart - 16 - static_cast<LONGLONG>(zipSize);
    SetFilePointerEx(hFile, zipStart, nullptr, FILE_BEGIN);

    std::vector<char> zipData(static_cast<size_t>(zipSize));
    ReadFile(hFile, zipData.data(), static_cast<DWORD>(zipSize), &readBytes, nullptr);
    CloseHandle(hFile);

    std::wstring dir = GetYtDlpDir();
    std::wstring zipPath = dir + L"\\yt-dlp.zip";
    HANDLE hOut = CreateFileW(zipPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hOut == INVALID_HANDLE_VALUE) return false;

    DWORD written = 0;
    WriteFile(hOut, zipData.data(), static_cast<DWORD>(zipData.size()), &written, nullptr);
    CloseHandle(hOut);

    RunHiddenProcess(L"tar.exe -xf yt-dlp.zip", dir, 15000);
    DeleteFileW(zipPath.c_str());
    return GetFileAttributesW(exePath.c_str()) != INVALID_FILE_ATTRIBUTES;
}

static void RepackSelfWithUpdatedYtDlp() {
    std::wstring dir = GetYtDlpDir();
    std::wstring zipPath = dir + L"\\yt-dlp.zip";
    DeleteFileW(zipPath.c_str());
    RunHiddenProcess(L"tar.exe -a -c -f yt-dlp.zip yt-dlp.exe", dir, 20000);

    HANDLE hZip = CreateFileW(zipPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hZip == INVALID_HANDLE_VALUE) return;

    LARGE_INTEGER zipSizeLi{};
    GetFileSizeEx(hZip, &zipSizeLi);
    uint64_t zipSize = static_cast<uint64_t>(zipSizeLi.QuadPart);
    std::vector<char> zipData(static_cast<size_t>(zipSize));
    DWORD readBytes = 0;
    ReadFile(hZip, zipData.data(), static_cast<DWORD>(zipSize), &readBytes, nullptr);
    CloseHandle(hZip);
    DeleteFileW(zipPath.c_str());

    std::wstring selfPath = GetSelfExePath();
    HANDLE hSelf = CreateFileW(selfPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hSelf == INVALID_HANDLE_VALUE) return;

    LARGE_INTEGER selfSizeLi{};
    GetFileSizeEx(hSelf, &selfSizeLi);
    uint64_t codeSize = static_cast<uint64_t>(selfSizeLi.QuadPart);

    if (codeSize > 16) {
        LARGE_INTEGER fPos{};
        fPos.QuadPart = static_cast<LONGLONG>(codeSize - 16);
        SetFilePointerEx(hSelf, fPos, nullptr, FILE_BEGIN);
        uint64_t oldZipSize = 0;
        std::array<char, 8> tag{};
        ReadFile(hSelf, &oldZipSize, 8, &readBytes, nullptr);
        ReadFile(hSelf, tag.data(), 8, &readBytes, nullptr);
        if (std::memcmp(tag.data(), "YTDLPZIP", 8) == 0 && oldZipSize < codeSize - 16) {
            codeSize -= (16 + oldZipSize);
        }
    }

    SetFilePointer(hSelf, 0, nullptr, FILE_BEGIN);
    std::vector<char> codeData(static_cast<size_t>(codeSize));
    ReadFile(hSelf, codeData.data(), static_cast<DWORD>(codeSize), &readBytes, nullptr);
    CloseHandle(hSelf);

    std::wstring oldPath = selfPath + L".old";
    DeleteFileW(oldPath.c_str());
    if (!MoveFileW(selfPath.c_str(), oldPath.c_str())) return;

    HANDLE hNew = CreateFileW(selfPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hNew != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(hNew, codeData.data(), static_cast<DWORD>(codeData.size()), &written, nullptr);
        WriteFile(hNew, zipData.data(), static_cast<DWORD>(zipData.size()), &written, nullptr);
        WriteFile(hNew, &zipSize, 8, &written, nullptr);
        WriteFile(hNew, "YTDLPZIP", 8, &written, nullptr);
        CloseHandle(hNew);
    } else {
        MoveFileW(oldPath.c_str(), selfPath.c_str());
    }
}

class MediaEngineNotify : public IMFMediaEngineNotify {
    long m_ref = 1;
public:
    virtual ~MediaEngineNotify() = default;
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IMFMediaEngineNotify)) {
            *ppv = static_cast<IMFMediaEngineNotify*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&m_ref); }
    STDMETHODIMP_(ULONG) Release() override {
        ULONG u = InterlockedDecrement(&m_ref);
        if (u == 0) delete this;
        return u;
    }
    STDMETHODIMP EventNotify(DWORD event, DWORD_PTR, DWORD) override {
        if (!g_mediaEngine) return S_OK;
        if (event == MF_MEDIA_ENGINE_EVENT_LOADEDMETADATA) {
            g_mediaEngine->SetVolume(g_muted ? 0.0 : g_volume);
            g_mediaEngine->SetPlaybackRate(g_speeds.at(static_cast<size_t>(g_speedIdx)));
            g_mediaEngine->Play();
        } else if (event == MF_MEDIA_ENGINE_EVENT_ENDED) {
            if (g_loopVideo) {
                g_mediaEngine->SetCurrentTime(0.0);
                g_mediaEngine->Play();
            } else if (g_currentIndex + 1 < static_cast<int>(g_playlist.size())) {
                PostMessageW(g_hWnd, kMsgPlayNext, 0, 0);
            }
        }
        return S_OK;
    }
};

static void AutoUpdateYtDlpAsync() {
    DeleteFileW((GetSelfExePath() + L".old").c_str());

    if (!ExtractEmbeddedYtDlp()) return;

    std::wstring exePath = GetYtDlpExePath();
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(exePath.c_str(), GetFileExInfoStandard, &fad)) return;

    FILETIME nowFt{};
    GetSystemTimeAsFileTime(&nowFt);
    ULARGE_INTEGER uBefore{}, uNow{};
    uBefore.LowPart = fad.ftLastWriteTime.dwLowDateTime;
    uBefore.HighPart = fad.ftLastWriteTime.dwHighDateTime;
    uNow.LowPart = nowFt.dwLowDateTime;
    uNow.HighPart = nowFt.dwHighDateTime;

    constexpr ULONGLONG kOneDay = 24ULL * 60ULL * 60ULL * 10000000ULL;
    if (uNow.QuadPart > uBefore.QuadPart && (uNow.QuadPart - uBefore.QuadPart) < kOneDay) return;

    while (g_isBusy.exchange(true)) Sleep(100);
    PostStatus(L"Worick B. Player - Verificando atualizacao do yt-dlp...");

    std::wstring cmd = L"\"" + exePath + L"\" --update-to nightly";
    RunHiddenProcess(cmd, GetYtDlpDir(), 35000);

    WIN32_FILE_ATTRIBUTE_DATA fadAfter{};
    if (GetFileAttributesExW(exePath.c_str(), GetFileExInfoStandard, &fadAfter)) {
        ULARGE_INTEGER uAfter{};
        uAfter.LowPart = fadAfter.ftLastWriteTime.dwLowDateTime;
        uAfter.HighPart = fadAfter.ftLastWriteTime.dwHighDateTime;
        if (uAfter.QuadPart > uBefore.QuadPart) {
            PostStatus(L"Worick B. Player - Atualizando yt-dlp dentro do executavel...");
            RepackSelfWithUpdatedYtDlp();
        }
    }

    g_isBusy = false;
    PostStatus(L"Worick B. Player - " + g_currentTitle);
}

static void FetchVideoUrlAsync(std::wstring pageUrl, int qualIdx, bool audioOnly) {
    if (g_isBusy.exchange(true)) return;
    ExtractEmbeddedYtDlp();
    PostStatus(audioOnly ? L"Worick B. Player - Buscando stream de audio..." : L"Worick B. Player - Buscando stream...");

    std::wstring exePath = GetYtDlpExePath();
    std::wstring_view fmt = audioOnly
        ? std::wstring_view(L"ba\x5b" L"ext=m4a\x5d/w\x5b" L"ext=mp4\x5d/b\x5b" L"ext=mp4\x5d/b")
        : g_qualFormats.at(static_cast<size_t>(qualIdx));
    std::wstring cmd = L"\"" + exePath + L"\" --no-playlist --no-warnings --no-check-certificates --print title --print urls -f \"";
    cmd.append(fmt);
    cmd.append(L"\" \"");
    cmd.append(pageUrl);
    cmd.append(L"\"");

    HANDLE hRead = nullptr;
    HANDLE hWrite = nullptr;
    SECURITY_ATTRIBUTES sa = { sizeof(sa), nullptr, TRUE };
    CreatePipe(&hRead, &hWrite, &sa, 0);
    SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.hStdOutput = hWrite;
    si.wShowWindow = SW_HIDE;

    PROCESS_INFORMATION pi{};
    std::string output;
    std::vector<char> buffer(4096);

    if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        CloseHandle(hWrite);
        DWORD bytesRead = 0;
        while (ReadFile(hRead, buffer.data(), static_cast<DWORD>(buffer.size() - 1), &bytesRead, nullptr) && bytesRead > 0) {
            buffer.at(bytesRead) = '\0';
            output.append(buffer.data(), bytesRead);
        }
        WaitForSingleObject(pi.hProcess, INFINITE);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    } else {
        CloseHandle(hWrite);
    }
    CloseHandle(hRead);

    std::string titleStr = "Midia Web";
    std::string urlStr;
    size_t pos1 = output.find_first_of("\r\n");
    if (pos1 != std::string::npos) {
        titleStr = output.substr(0, pos1);
        size_t start2 = output.find_first_not_of("\r\n", pos1);
        if (start2 != std::string::npos) {
            size_t pos2 = output.find_first_of("\r\n", start2);
            urlStr = (pos2 != std::string::npos) ? output.substr(start2, pos2 - start2) : output.substr(start2);
        }
    }

    if (!urlStr.empty()) {
        auto* payload = new VideoPayload{ ShawarmaUI::Context::Utf8ToWide(urlStr), ShawarmaUI::Context::Utf8ToWide(titleStr) };
        PostMessageW(g_hWnd, kMsgUrlReady, 0, reinterpret_cast<LPARAM>(payload));
    } else {
        PostStatus(L"Worick B. Player - Falha ao obter link");
    }
    g_isBusy = false;
}

static void CreateRenderTarget() {
    g_swapChain->GetBuffer(0, IID_PPV_ARGS(&g_backBuffer));
    if (g_backBuffer) {
        g_d3dDevice->CreateRenderTargetView(g_backBuffer.Get(), nullptr, &g_rtv);
    }
}

static bool InitPlayer(HWND hWnd) {
    BOOL darkMode = TRUE;
    DwmSetWindowAttribute(hWnd, 20, &darkMode, sizeof(darkMode));

    constexpr std::array<D3D_FEATURE_LEVEL, 2> featureLevels = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;

    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
        featureLevels.data(), static_cast<UINT>(featureLevels.size()), D3D11_SDK_VERSION,
        &g_d3dDevice, nullptr, &g_d3dContext))) {
        return false;
    }

    ComPtr<ID3D10Multithread> multithread;
    if (SUCCEEDED(g_d3dDevice.As(&multithread))) {
        multithread->SetMultithreadProtected(TRUE);
    }

    ComPtr<IDXGIDevice> dxgiDevice;
    ComPtr<IDXGIAdapter> dxgiAdapter;
    ComPtr<IDXGIFactory2> dxgiFactory;
    g_d3dDevice.As(&dxgiDevice);
    dxgiDevice->GetAdapter(&dxgiAdapter);
    dxgiAdapter->GetParent(IID_PPV_ARGS(&dxgiFactory));

    DXGI_SWAP_CHAIN_DESC1 scDesc{};
    scDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    scDesc.SampleDesc.Count = 1;
    scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scDesc.BufferCount = 2;
    scDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;

    if (FAILED(dxgiFactory->CreateSwapChainForHwnd(g_d3dDevice.Get(), hWnd, &scDesc, nullptr, nullptr, &g_swapChain))) {
        return false;
    }

    dxgiFactory->MakeWindowAssociation(hWnd, DXGI_MWA_NO_ALT_ENTER);
    CreateRenderTarget();

    g_ui.ApplyTheme(ShawarmaUI::Theme::CrimsonGold);
    g_ui.EnableThemePersistence(L"Worick B. Player");
    g_ui.style.rounding = 6;
    g_ui.style.itemSpacingX = 6;
    g_ui.style.itemSpacingY = 6;
    if (!g_ui.AttachDXGISwapChain(hWnd, g_swapChain.Get())) {
        return false;
    }

    MFStartup(MF_VERSION);
    UINT resetToken = 0;
    ComPtr<IMFDXGIDeviceManager> dxgiManager;
    MFCreateDXGIDeviceManager(&resetToken, &dxgiManager);
    dxgiManager->ResetDevice(g_d3dDevice.Get(), resetToken);

    ComPtr<IMFMediaEngineClassFactory> factory;
    CoCreateInstance(CLSID_MFMediaEngineClassFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));

    ComPtr<IMFAttributes> attrs;
    MFCreateAttributes(&attrs, 3);
    attrs->SetUnknown(MF_MEDIA_ENGINE_DXGI_MANAGER, dxgiManager.Get());
    attrs->SetUINT32(MF_MEDIA_ENGINE_VIDEO_OUTPUT_FORMAT, DXGI_FORMAT_B8G8R8A8_UNORM);

    MediaEngineNotify* notify = new MediaEngineNotify();
    attrs->SetUnknown(MF_MEDIA_ENGINE_CALLBACK, notify);

    HRESULT hr = factory->CreateInstance(0, attrs.Get(), &g_mediaEngine);
    notify->Release();
    return SUCCEEDED(hr);
}

static void ToggleFullscreen() {
    DWORD style = GetWindowLong(g_hWnd, GWL_STYLE);
    if (!g_isFullscreen) {
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        g_wpPrev.length = sizeof(g_wpPrev);
        if (GetWindowPlacement(g_hWnd, &g_wpPrev) && GetMonitorInfo(MonitorFromWindow(g_hWnd, MONITOR_DEFAULTTOPRIMARY), &mi)) {
            SetWindowLong(g_hWnd, GWL_STYLE, style & ~WS_OVERLAPPEDWINDOW);
            SetWindowPos(g_hWnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top,
                mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top,
                SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        }
    } else {
        SetWindowLong(g_hWnd, GWL_STYLE, style | WS_OVERLAPPEDWINDOW);
        SetWindowPlacement(g_hWnd, &g_wpPrev);
        SetWindowPos(g_hWnd, g_alwaysOnTop ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    }
    g_isFullscreen = !g_isFullscreen;
}

static void ToggleAlwaysOnTop() {
    g_alwaysOnTop = !g_alwaysOnTop;
    SetWindowPos(g_hWnd, g_alwaysOnTop ? HWND_TOPMOST : HWND_NOTOPMOST,
        0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

static void TriggerBossKey() {
    if (g_mediaEngine && !g_mediaEngine->IsPaused()) {
        g_mediaEngine->Pause();
    }
    g_muted = true;
    if (g_mediaEngine) g_mediaEngine->SetVolume(0.0);
    ShowWindow(g_hWnd, SW_MINIMIZE);
}

static void ResetZoom() noexcept {
    g_zoom = 1.0f;
    g_panX = 0.0f;
    g_panY = 0.0f;
}

static void LoadMediaSource(const std::wstring& url, const std::wstring& title) {
    if (!g_mediaEngine) return;
    ResetZoom();
    g_currentTitle = title;
    BSTR bstrUrl = SysAllocString(url.c_str());
    g_mediaEngine->SetSource(bstrUrl);
    SysFreeString(bstrUrl);

    std::wstring prefix = L"Worick B. Player";
    if (g_playlist.size() > 1 && g_currentIndex >= 0) {
        prefix += L" (" + std::to_wstring(g_currentIndex + 1) + L"/" + std::to_wstring(g_playlist.size()) + L")";
    }
    SetWindowTextW(g_hWnd, (prefix + L" - " + title).c_str());
}

static void PlayPlaylistIndex(int index) {
    if (index < 0 || index >= static_cast<int>(g_playlist.size())) return;
    g_currentIndex = index;
    const auto& item = g_playlist.at(static_cast<size_t>(index));
    if (item.isLocal) {
        LoadMediaSource(item.input, item.title);
    } else {
        std::thread(FetchVideoUrlAsync, item.input, g_qualIdx, g_audioOnlyMode).detach();
    }
}

static void EnqueueAndPlay(const std::wstring& input, const std::wstring& title, bool isLocal, bool playNow) {
    g_playlist.push_back({ input, title, isLocal });
    if (playNow || g_currentIndex < 0) {
        PlayPlaylistIndex(static_cast<int>(g_playlist.size()) - 1);
    } else {
        PostStatus(L"Worick B. Player (" + std::to_wstring(g_currentIndex + 1) + L"/" + std::to_wstring(g_playlist.size()) + L") - " + g_currentTitle);
    }
}

[[nodiscard]] static std::wstring GetClipboardText() {
    std::wstring text;
    if (OpenClipboard(nullptr)) {
        HANDLE hData = GetClipboardData(CF_UNICODETEXT);
        if (hData) {
            wchar_t* pszText = static_cast<wchar_t*>(GlobalLock(hData));
            if (pszText) {
                text = pszText;
                GlobalUnlock(hData);
            }
        }
        CloseClipboard();
    }
    return text;
}

static void PasteClip(bool addToQueueOnly) {
    if (g_isBusy && !addToQueueOnly) return;
    std::wstring clip = GetClipboardText();
    if (clip.empty()) return;

    while (!clip.empty() && (clip.front() == L'"' || clip.front() == L' ' || clip.front() == L'\r' || clip.front() == L'\n')) {
        clip.erase(0, 1);
    }
    while (!clip.empty() && (clip.back() == L'"' || clip.back() == L' ' || clip.back() == L'\r' || clip.back() == L'\n')) {
        clip.pop_back();
    }
    if (clip.empty()) return;

    bool isLocal = (GetFileAttributesW(clip.c_str()) != INVALID_FILE_ATTRIBUTES);
    std::wstring title = L"Link Web";
    if (isLocal) {
        size_t slash = clip.find_last_of(L"\\/");
        title = (slash != std::wstring::npos) ? clip.substr(slash + 1) : clip;
    }
    if (!addToQueueOnly) {
        g_playlist.clear();
        g_currentIndex = -1;
    }
    EnqueueAndPlay(clip, title, isLocal, !addToQueueOnly);
}

[[nodiscard]] static std::string FormatTimeStr(double seconds) {
    if (std::isnan(seconds) || std::isinf(seconds) || seconds < 0.0) seconds = 0.0;
    int total = static_cast<int>(seconds);
    int h = total / 3600;
    int m = (total % 3600) / 60;
    int s = total % 60;
    std::array<char, 32> buf{};
    if (h > 0) std::snprintf(buf.data(), buf.size(), "%d:%02d:%02d", h, m, s);
    else std::snprintf(buf.data(), buf.size(), "%02d:%02d", m, s);
    return std::string(buf.data());
}

static void DrawPlayerVectorIcon(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush, int idx, int bx, int by, int bw, int bh) {
    if (!rt || !brush) return;
    float cx = bx + bw * 0.5f;
    float cy = by + bh * 0.5f;
    float s = 1.8f;

    if (idx == 0) {
        rt->DrawLine(D2D1::Point2F(cx - 5, cy - 5.5f), D2D1::Point2F(cx - 5, cy + 5.5f), brush, s);
        rt->DrawLine(D2D1::Point2F(cx + 4, cy - 5.5f), D2D1::Point2F(cx - 2.5f, cy), brush, s);
        rt->DrawLine(D2D1::Point2F(cx - 2.5f, cy), D2D1::Point2F(cx + 4, cy + 5.5f), brush, s);
    } else if (idx == 1) {
        rt->DrawLine(D2D1::Point2F(cx - 3.5f, cy - 6.0f), D2D1::Point2F(cx + 5.5f, cy), brush, s);
        rt->DrawLine(D2D1::Point2F(cx + 5.5f, cy), D2D1::Point2F(cx - 3.5f, cy + 6.0f), brush, s);
        rt->DrawLine(D2D1::Point2F(cx - 3.5f, cy + 6.0f), D2D1::Point2F(cx - 3.5f, cy - 6.0f), brush, s);
    } else if (idx == 2) {
        rt->DrawLine(D2D1::Point2F(cx - 3.2f, cy - 5.5f), D2D1::Point2F(cx - 3.2f, cy + 5.5f), brush, 2.2f);
        rt->DrawLine(D2D1::Point2F(cx + 3.2f, cy - 5.5f), D2D1::Point2F(cx + 3.2f, cy + 5.5f), brush, 2.2f);
    } else if (idx == 3) {
        rt->DrawLine(D2D1::Point2F(cx + 5, cy - 5.5f), D2D1::Point2F(cx + 5, cy + 5.5f), brush, s);
        rt->DrawLine(D2D1::Point2F(cx - 4, cy - 5.5f), D2D1::Point2F(cx + 2.5f, cy), brush, s);
        rt->DrawLine(D2D1::Point2F(cx + 2.5f, cy), D2D1::Point2F(cx - 4, cy + 5.5f), brush, s);
    } else if (idx == 4 || idx == 5) {
        rt->DrawRectangle(D2D1::RectF(cx - 6.5f, cy - 2.5f, cx - 3.5f, cy + 2.5f), brush, 1.5f);
        rt->DrawLine(D2D1::Point2F(cx - 3.5f, cy - 2.5f), D2D1::Point2F(cx + 0.5f, cy - 6.0f), brush, 1.5f);
        rt->DrawLine(D2D1::Point2F(cx + 0.5f, cy - 6.0f), D2D1::Point2F(cx + 0.5f, cy + 6.0f), brush, 1.5f);
        rt->DrawLine(D2D1::Point2F(cx + 0.5f, cy + 6.0f), D2D1::Point2F(cx - 3.5f, cy + 2.5f), brush, 1.5f);
        if (idx == 4) {
            rt->DrawLine(D2D1::Point2F(cx + 3.5f, cy - 3.0f), D2D1::Point2F(cx + 3.5f, cy + 3.0f), brush, 1.6f);
            rt->DrawLine(D2D1::Point2F(cx + 6.2f, cy - 5.0f), D2D1::Point2F(cx + 6.2f, cy + 5.0f), brush, 1.6f);
        } else {
            rt->DrawLine(D2D1::Point2F(cx + 3.0f, cy - 3.5f), D2D1::Point2F(cx + 7.5f, cy + 3.5f), brush, 1.6f);
            rt->DrawLine(D2D1::Point2F(cx + 7.5f, cy - 3.5f), D2D1::Point2F(cx + 3.0f, cy + 3.5f), brush, 1.6f);
        }
    } else if (idx == 6) {
        float d = 5.5f, l = 3.2f;
        rt->DrawLine(D2D1::Point2F(cx - d, cy - d + l), D2D1::Point2F(cx - d, cy - d), brush, s);
        rt->DrawLine(D2D1::Point2F(cx - d, cy - d), D2D1::Point2F(cx - d + l, cy - d), brush, s);
        rt->DrawLine(D2D1::Point2F(cx + d - l, cy - d), D2D1::Point2F(cx + d, cy - d), brush, s);
        rt->DrawLine(D2D1::Point2F(cx + d, cy - d), D2D1::Point2F(cx + d, cy - d + l), brush, s);
        rt->DrawLine(D2D1::Point2F(cx - d, cy + d - l), D2D1::Point2F(cx - d, cy + d), brush, s);
        rt->DrawLine(D2D1::Point2F(cx - d, cy + d), D2D1::Point2F(cx - d + l, cy + d), brush, s);
        rt->DrawLine(D2D1::Point2F(cx + d - l, cy + d), D2D1::Point2F(cx + d, cy + d), brush, s);
        rt->DrawLine(D2D1::Point2F(cx + d, cy + d), D2D1::Point2F(cx + d, cy + d - l), brush, s);
    }
}

static void OpenFilesForQueueDialog() {
    std::vector<wchar_t> fileBuf(32768, L'\0');
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_hWnd;
    ofn.lpstrFilter = L"Videos e Audios\0*.mp4;*.mkv;*.webm;*.avi;*.mov;*.mp3;*.m4a;*.wav;*.flac;*.ogg\0Todos os Arquivos\0*.*\0";
    ofn.lpstrFile = fileBuf.data();
    ofn.nMaxFile = static_cast<DWORD>(fileBuf.size());
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_ALLOWMULTISELECT | OFN_EXPLORER | OFN_NOCHANGEDIR;

    if (GetOpenFileNameW(&ofn)) {
        bool wasEmpty = g_playlist.empty();
        const wchar_t* p = fileBuf.data();
        std::wstring firstEntry = p;
        p += firstEntry.size() + 1;

        if (*p == L'\0') {
            size_t slash = firstEntry.find_last_of(L"\\/");
            std::wstring name = (slash != std::wstring::npos) ? firstEntry.substr(slash + 1) : firstEntry;
            EnqueueAndPlay(firstEntry, name, true, wasEmpty);
        } else {
            int idx = 0;
            while (*p != L'\0') {
                std::wstring fileName = p;
                std::wstring fullPath = firstEntry + L"\\" + fileName;
                EnqueueAndPlay(fullPath, fileName, true, wasEmpty && idx == 0);
                p += fileName.size() + 1;
                ++idx;
            }
        }
        g_lastMouseMove = GetTickCount64();
    }
}

static void BuildPlayerUI(int clientW, int clientH, bool drawGlassBg) {
    if (drawGlassBg) {
        g_ui.BeginExternalFrame(clientW, clientH);
    } else {
        ID2D1RenderTarget* rtHud = g_ui.GetActiveD2DRenderTarget();
        if (rtHud) {
            rtHud->BeginDraw();
            rtHud->SetTransform(D2D1::Matrix3x2F::Identity());
        }
        g_ui.BeginHUDFrame(clientW, clientH);
    }

    ID2D1RenderTarget* rt = g_ui.GetActiveD2DRenderTarget();
    if (rt && (!g_iconBrush || g_iconBrushTarget != rt)) {
        g_iconBrush.Reset();
        g_iconBrushTarget = rt;
        rt->CreateSolidColorBrush(D2D1::ColorF(0.95f, 0.96f, 0.98f, 1.0f), &g_iconBrush);
    }

    float scale = g_ui.dpiScale;
    int logicalW = g_ui.GetLogicalWidth();

    if (GetTickCount64() < g_themeBadgeUntil) {
        std::string themeTxt = "Tema: ";
        themeTxt.append(g_ui.GetCurrentThemeName());
        int badgeW = g_ui.GetTextWidth(themeTxt, true) + 22;
        int bx = std::max(12, clientW - static_cast<int>((badgeW + 16) * scale));
        int by = static_cast<int>(14 * scale);
        g_ui.SetCursorPos(bx, by).Badge(themeTxt, g_ui.style.accent);
    }

    int layoutMode = (logicalW >= 1020) ? 0 : ((logicalW >= 460) ? 1 : 2);
    int barHeight = static_cast<int>((layoutMode == 1 ? 108 : 72) * scale);
    int margin = static_cast<int>((layoutMode == 0 ? 16 : 8) * scale);

    int panelY = std::max(margin, clientH - barHeight - margin);
    g_ui.SetCursorPos(margin, panelY);
    if (auto bar = g_ui.Panel()) {
        if (g_ui.IsAnyItemHovered()) {
            g_lastMouseMove = GetTickCount64();
        }

        double cur = g_mediaEngine ? g_mediaEngine->GetCurrentTime() : 0.0;
        double dur = g_mediaEngine ? g_mediaEngine->GetDuration() : 0.0;
        if (std::isnan(dur) || std::isinf(dur) || dur <= 0.0) dur = 0.0;

        if (!g_wasSeeking) {
            g_seekVal = (dur > 0.0) ? static_cast<float>(cur / dur) : 0.0f;
        }

        bool isDraggingSeek = false;
        g_ui.SliderFloat(g_seekVal, 0.0f, 1.0f, -1, 14, "", &isDraggingSeek);
        if (isDraggingSeek) {
            g_wasSeeking = true;
            g_lastMouseMove = GetTickCount64();
        } else if (g_wasSeeking) {
            if (g_mediaEngine && dur > 0.0) {
                g_mediaEngine->SetCurrentTime(g_seekVal * dur);
            }
            g_wasSeeking = false;
        }

        if (g_ui.IsLastItemHovered() && dur > 0.0) {
            float ratio = g_ui.GetLastItemHoverRatioX();
            g_ui.SetTooltip(FormatTimeStr(ratio * dur));
        }

        g_ui.Spacing(4);

        ID2D1SolidColorBrush* rawIconBrush = g_iconBrush.Get();
        auto drawVecBtn = [&](int iconIdx, int w, int h, const char* tip, bool active = false) -> bool {
            ShawarmaUI::Color bg = active ? g_ui.style.toggleActive : ShawarmaUI::Color(0, 0, 0, 0);
            ShawarmaUI::Color hv = active ? g_ui.style.toggleHover : ShawarmaUI::Color(0, 0, 0, 0);
            bool clicked = g_ui.IconButton(w, h, [=](int bx, int by, int bw, int bh) {
                DrawPlayerVectorIcon(rt, rawIconBrush, iconIdx, bx, by, bw, bh);
            }, bg, hv);
            g_ui.SetTooltip(tip);
            return clicked;
        };

        bool isPaused = g_mediaEngine ? g_mediaEngine->IsPaused() : true;

        if (layoutMode == 2) {
            if (drawVecBtn(isPaused ? 1 : 2, 30, 26, isPaused ? "Play (Espaco)" : "Pause (Espaco)", !isPaused) && g_mediaEngine) {
                if (isPaused) g_mediaEngine->Play();
                else g_mediaEngine->Pause();
            }

            g_ui.SameLine();
            if (g_ui.Button("-10s", 42, 26) && g_mediaEngine) {
                double t = cur - 10.0;
                g_mediaEngine->SetCurrentTime(t < 0 ? 0 : t);
            }

            g_ui.SameLine();
            if (g_ui.Button("+10s", 44, 26) && g_mediaEngine) {
                g_mediaEngine->SetCurrentTime(cur + 10.0);
            }

            g_ui.SameLine();
            if (g_ui.ToggleButton("Loop", g_loopVideo, 44, 26)) {
                g_loopVideo = !g_loopVideo;
            }
            g_ui.SetTooltip("Repetir Video");

            g_ui.SameLine();
            if (g_ui.ToggleButton("Pin", g_alwaysOnTop, 36, 26)) {
                PostMessageW(g_hWnd, WM_APP + 2, 0, 0);
            }
            g_ui.SetTooltip("Sempre no Topo");

            g_ui.SameLine();
            if (drawVecBtn(g_muted ? 5 : 4, 28, 26, g_muted ? "Ativar Som (M)" : "Mutar (M)", g_muted)) {
                g_muted = !g_muted;
                if (g_mediaEngine) g_mediaEngine->SetVolume(g_muted ? 0.0 : g_volume);
            }
        } else {
            if (drawVecBtn(0, 30, 28, "Anterior") && g_currentIndex > 0) {
                PlayPlaylistIndex(g_currentIndex - 1);
            }

            g_ui.SameLine();
            if (drawVecBtn(isPaused ? 1 : 2, 36, 28, isPaused ? "Play (Espaco)" : "Pause (Espaco)", !isPaused) && g_mediaEngine) {
                if (isPaused) g_mediaEngine->Play();
                else g_mediaEngine->Pause();
            }

            g_ui.SameLine();
            if (drawVecBtn(3, 30, 28, "Proximo") && g_currentIndex + 1 < static_cast<int>(g_playlist.size())) {
                PlayPlaylistIndex(g_currentIndex + 1);
            }

            g_ui.SameLine();
            if (g_ui.Button("-10s", 44, 28) && g_mediaEngine) {
                double t = cur - 10.0;
                g_mediaEngine->SetCurrentTime(t < 0 ? 0 : t);
            }

            g_ui.SameLine();
            if (g_ui.Button("+10s", 46, 28) && g_mediaEngine) {
                g_mediaEngine->SetCurrentTime(cur + 10.0);
            }

            if (layoutMode == 0) {
                g_ui.SameLine();
                if (g_ui.Button(g_isBusy ? "..." : "Colar", 54, 28)) {
                    PasteClip(false);
                }
                g_ui.SetTooltip("Colar URL ou Caminho (Ctrl+V)");
            }

            g_ui.SameLine();
            if (g_ui.Button("+Fila", 50, 28)) {
                PostMessageW(g_hWnd, WM_APP + 3, 0, 0);
            }
            g_ui.SetTooltip("Selecionar Arquivos para Fila");

            g_ui.SameLine();
            g_ui.AlignTextToFramePadding();
            g_ui.Text(FormatTimeStr(cur) + "/" + FormatTimeStr(dur));

            bool showVolSlider = (layoutMode == 0) ? (logicalW > 600) : (logicalW >= 510);
            int rightGroupW = showVolSlider ? 454 : 386;
            int panelInnerLogicalW = logicalW - (layoutMode == 0 ? 32 : 16) - 24;

            if (layoutMode == 0 && panelInnerLogicalW - static_cast<int>((g_ui.GetCursorX() - margin) / scale) > rightGroupW) {
                g_ui.SameLineRight(rightGroupW);
            } else if (layoutMode == 0) {
                g_ui.SameLine();
            } else {
                g_ui.Spacing();
            }

            if (g_ui.ToggleButton(g_audioOnlyMode ? "Audio" : "Video", g_audioOnlyMode, 54, 28)) {
                g_audioOnlyMode = !g_audioOnlyMode;
                g_lastMouseMove = GetTickCount64();
            }
            g_ui.SetTooltip("Alternar Modo Audio / Video");

            g_ui.SameLine();
            if (g_ui.Button(g_qualLabels.at(static_cast<size_t>(g_qualIdx)), 48, 28)) {
                g_qualIdx = (g_qualIdx + 1) % 3;
            }
            g_ui.SetTooltip("Qualidade do Stream");

            g_ui.SameLine();
            if (g_ui.ToggleButton("Loop", g_loopVideo, 46, 28)) {
                g_loopVideo = !g_loopVideo;
            }

            g_ui.SameLine();
            if (g_ui.ToggleButton("Pin", g_alwaysOnTop, 38, 28)) {
                PostMessageW(g_hWnd, WM_APP + 2, 0, 0);
            }
            g_ui.SetTooltip("Sempre no Topo");

            g_ui.SameLine();
            if (g_ui.Button("Tema", 50, 28)) {
                g_ui.CycleTheme();
                g_ui.style.rounding = 6;
                g_ui.style.itemSpacingX = 6;
                g_ui.style.itemSpacingY = 6;
                BOOL darkMode = (g_ui.currentTheme != ShawarmaUI::Theme::LightClean) ? TRUE : FALSE;
                DwmSetWindowAttribute(g_hWnd, 20, &darkMode, sizeof(darkMode));
                g_themeBadgeUntil = GetTickCount64() + 2000;
                g_lastMouseMove = GetTickCount64();
            }
            std::string themeTip = "Tema: ";
            themeTip.append(g_ui.GetCurrentThemeName());
            g_ui.SetTooltip(themeTip);

            if (layoutMode == 0) {
                g_ui.SameLine();
                if (g_ui.Button(g_speedLabels.at(static_cast<size_t>(g_speedIdx)), 48, 28)) {
                    g_speedIdx = (g_speedIdx + 1) % 4;
                    if (g_mediaEngine) g_mediaEngine->SetPlaybackRate(g_speeds.at(static_cast<size_t>(g_speedIdx)));
                }
                g_ui.SetTooltip("Velocidade de Reproducao");
            }

            g_ui.SameLine();
            if (drawVecBtn(g_muted ? 5 : 4, 30, 28, g_muted ? "Ativar Som (M)" : "Mutar (M)", g_muted)) {
                g_muted = !g_muted;
                if (g_mediaEngine) g_mediaEngine->SetVolume(g_muted ? 0.0 : g_volume);
            }

            if (showVolSlider) {
                g_ui.SameLine();
                float volPct = g_muted ? 0.0f : (g_volume * 100.0f);
                std::string volLabel = std::to_string(static_cast<int>(std::round(volPct))) + "%";
                if (g_ui.SliderFloat(volPct, 0.0f, 100.0f, 64, 28, volLabel)) {
                    g_volume = volPct / 100.0f;
                    g_muted = (g_volume <= 0.005f);
                    if (g_mediaEngine) g_mediaEngine->SetVolume(g_volume);
                }
            }

            if (layoutMode == 0) {
                g_ui.SameLine();
                if (drawVecBtn(6, 30, 28, "Tela Cheia (F)")) {
                    PostMessageW(g_hWnd, WM_APP + 1, 0, 0);
                }
            }
        }
    }

    if (drawGlassBg) {
        g_ui.EndExternalFrame();
    } else {
        g_ui.EndHUDFrame();
        if (rt) rt->EndDraw();
    }
}

static LRESULT CALLBACK WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    bool showUI = (GetTickCount64() - g_lastMouseMove) < 2500 || g_audioOnlyMode || !g_mediaEngine || !g_mediaEngine->HasVideo();
    bool uiCaptured = showUI ? g_ui.HandleExternalMessage(msg, wParam, lParam) : false;

    switch (msg) {
        case kMsgUrlReady: {
            auto* payload = reinterpret_cast<VideoPayload*>(lParam);
            if (payload) {
                if (g_currentIndex >= 0 && g_currentIndex < static_cast<int>(g_playlist.size())) {
                    g_playlist.at(static_cast<size_t>(g_currentIndex)).title = payload->title;
                }
                LoadMediaSource(payload->url, payload->title);
                delete payload;
            }
            return 0;
        }
        case kMsgStatusText: {
            auto* text = reinterpret_cast<std::wstring*>(lParam);
            if (text) {
                SetWindowTextW(hWnd, text->c_str());
                delete text;
            }
            return 0;
        }
        case kMsgPlayNext: {
            if (g_currentIndex + 1 < static_cast<int>(g_playlist.size())) {
                PlayPlaylistIndex(g_currentIndex + 1);
            }
            return 0;
        }
        case WM_APP + 1:
            ToggleFullscreen();
            return 0;

        case WM_APP + 2:
            ToggleAlwaysOnTop();
            return 0;

        case WM_APP + 3:
            OpenFilesForQueueDialog();
            return 0;

        case WM_DROPFILES: {
            HDROP hDrop = reinterpret_cast<HDROP>(wParam);
            UINT count = DragQueryFileW(hDrop, 0xFFFFFFFF, nullptr, 0);
            bool wasEmpty = g_playlist.empty();
            for (UINT i = 0; i < count; ++i) {
                UINT len = DragQueryFileW(hDrop, i, nullptr, 0);
                if (len > 0) {
                    std::wstring path(len + 1, L'\0');
                    if (DragQueryFileW(hDrop, i, path.data(), len + 1) > 0) {
                        path.resize(len);
                        size_t slash = path.find_last_of(L"\\/");
                        std::wstring name = (slash != std::wstring::npos) ? path.substr(slash + 1) : path;
                        EnqueueAndPlay(path, name, true, wasEmpty && i == 0);
                    }
                }
            }
            DragFinish(hDrop);
            return 0;
        }

        case WM_MOUSEMOVE: {
            g_lastMouseMove = GetTickCount64();
            if (!g_cursorVisible) {
                ShowCursor(TRUE);
                g_cursorVisible = true;
            }
            if (g_isDraggingPan && g_zoom > 1.0f && !g_audioOnlyMode) {
                POINT pt = { static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam)) };
                RECT rc{};
                GetClientRect(hWnd, &rc);
                float w = static_cast<float>(rc.right - rc.left);
                float h = static_cast<float>(rc.bottom - rc.top);
                if (w > 0 && h > 0) {
                    g_panX -= (pt.x - g_lastPanPt.x) / (w * g_zoom);
                    g_panY -= (pt.y - g_lastPanPt.y) / (h * g_zoom);
                    float maxPan = 0.5f - (0.5f / g_zoom);
                    g_panX = std::clamp(g_panX, -maxPan, maxPan);
                    g_panY = std::clamp(g_panY, -maxPan, maxPan);
                }
                g_lastPanPt = pt;
            }
            return 0;
        }
        case WM_LBUTTONDOWN: {
            if (!uiCaptured && g_zoom > 1.0f && !g_audioOnlyMode) {
                g_isDraggingPan = true;
                g_lastPanPt = { static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam)) };
                SetCapture(hWnd);
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            if (g_isDraggingPan) {
                g_isDraggingPan = false;
                ReleaseCapture();
            }
            return 0;
        }
        case WM_MBUTTONDOWN: {
            TriggerBossKey();
            return 0;
        }
        case WM_MOUSEWHEEL: {
            g_lastMouseMove = GetTickCount64();
            int delta = GET_WHEEL_DELTA_WPARAM(wParam);
            if ((GetKeyState(VK_CONTROL) & 0x8000) && !g_audioOnlyMode) {
                g_zoom += (delta > 0) ? 0.15f : -0.15f;
                if (g_zoom <= 1.0f) {
                    ResetZoom();
                } else {
                    if (g_zoom > 4.0f) g_zoom = 4.0f;
                    float maxPan = 0.5f - (0.5f / g_zoom);
                    g_panX = std::clamp(g_panX, -maxPan, maxPan);
                    g_panY = std::clamp(g_panY, -maxPan, maxPan);
                }
            } else {
                g_volume = std::clamp(g_volume + ((delta > 0) ? 0.05f : -0.05f), 0.0f, 1.0f);
                g_muted = (g_volume <= 0.005f);
                if (g_mediaEngine) g_mediaEngine->SetVolume(g_volume);
            }
            return 0;
        }
        case WM_SIZE: {
            if (g_swapChain && wParam != SIZE_MINIMIZED) {
                g_iconBrush.Reset();
                g_iconBrushTarget = nullptr;
                g_ui.ReleaseDXGISwapChain();
                g_rtv.Reset();
                g_backBuffer.Reset();

                g_swapChain->ResizeBuffers(0, 0, 0, DXGI_FORMAT_UNKNOWN, 0);

                CreateRenderTarget();
                g_ui.OnResizeDXGISwapChain();
            }
            return 0;
        }
        case WM_KEYDOWN: {
            g_lastMouseMove = GetTickCount64();
            if (wParam == 'V' && (GetKeyState(VK_CONTROL) & 0x8000)) {
                PasteClip((GetKeyState(VK_SHIFT) & 0x8000) != 0);
            } else if (wParam == 'B') {
                TriggerBossKey();
            } else if (wParam == 'R') {
                ResetZoom();
            } else if (wParam == VK_SPACE && g_mediaEngine) {
                if (g_mediaEngine->IsPaused()) g_mediaEngine->Play();
                else g_mediaEngine->Pause();
            } else if (wParam == VK_RIGHT && g_mediaEngine) {
                g_mediaEngine->SetCurrentTime(g_mediaEngine->GetCurrentTime() + 5.0);
            } else if (wParam == VK_LEFT && g_mediaEngine) {
                double t = g_mediaEngine->GetCurrentTime() - 5.0;
                g_mediaEngine->SetCurrentTime(t < 0 ? 0 : t);
            } else if (wParam == VK_UP || wParam == VK_DOWN) {
                g_volume = std::clamp(g_volume + ((wParam == VK_UP) ? 0.05f : -0.05f), 0.0f, 1.0f);
                g_muted = (g_volume <= 0.005f);
                if (g_mediaEngine) g_mediaEngine->SetVolume(g_volume);
            } else if (wParam == 'M' && g_mediaEngine) {
                g_muted = !g_muted;
                g_mediaEngine->SetVolume(g_muted ? 0.0 : g_volume);
            } else if (wParam == 'F' || (wParam == VK_ESCAPE && g_isFullscreen)) {
                ToggleFullscreen();
            }
            return 0;
        }

        case WM_LBUTTONDBLCLK: {
            if (!uiCaptured) {
                ToggleFullscreen();
            }
            return 0;
        }
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int nCmdShow) {
    SetProcessDPIAware();
    timeBeginPeriod(1);
    SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    WNDCLASSEXW wc = { sizeof(wc), CS_DBLCLKS, WndProc, 0, 0, hInstance,
                       LoadIconW(hInstance, MAKEINTRESOURCEW(1)),
                       LoadCursor(nullptr, IDC_ARROW), nullptr, nullptr, L"DX11NeonPlayer", nullptr };
    RegisterClassExW(&wc);

    g_hWnd = CreateWindowExW(0, L"DX11NeonPlayer", L"Worick B. Player - Pronto (Colar URL ou arraste arquivos)",
                             WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 1280, 720,
                             nullptr, nullptr, hInstance, nullptr);

    if (!InitPlayer(g_hWnd)) {
        MessageBoxW(nullptr, L"Falha ao iniciar DirectX 11 ou Media Engine.", L"Erro", MB_ICONERROR);
        timeEndPeriod(1);
        return 1;
    }

    DragAcceptFiles(g_hWnd, TRUE);
    ShowWindow(g_hWnd, nCmdShow);
    g_lastMouseMove = GetTickCount64();

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv) {
        for (int i = 1; i < argc; ++i) {
            std::wstring arg = *(argv + i);
            if (!arg.empty()) {
                bool isLocal = (GetFileAttributesW(arg.c_str()) != INVALID_FILE_ATTRIBUTES);
                std::wstring title = L"Link Web";
                if (isLocal) {
                    size_t slash = arg.find_last_of(L"\\/");
                    title = (slash != std::wstring::npos) ? arg.substr(slash + 1) : arg;
                }
                EnqueueAndPlay(arg, title, isLocal, i == 1);
            }
        }
        LocalFree(argv);
    }

    std::thread(AutoUpdateYtDlpAsync).detach();

    bool wasPlaying = false;
    ULONGLONG lastUiRender = 0;

    MSG msg{};
    while (msg.message != WM_QUIT) {
        if (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        } else {
            if (IsIconic(g_hWnd)) {
                Sleep(40);
                continue;
            }

            bool hasMedia = (g_mediaEngine && (g_mediaEngine->HasVideo() || g_mediaEngine->HasAudio()));
            bool isPlaying = (hasMedia && !g_mediaEngine->IsPaused());
            bool keepScreenOn = (isPlaying && !g_audioOnlyMode && g_mediaEngine->HasVideo());

            if (keepScreenOn != wasPlaying) {
                SetThreadExecutionState(keepScreenOn ? (ES_CONTINUOUS | ES_DISPLAY_REQUIRED) : ES_CONTINUOUS);
                wasPlaying = keepScreenOn;
            }

            ULONGLONG now = GetTickCount64();
            bool noVideoMode = (g_audioOnlyMode || !g_mediaEngine || !g_mediaEngine->HasVideo());
            bool showUI = (now - g_lastMouseMove) < 2500 || noVideoMode;

            if (!showUI && g_cursorVisible && isPlaying) {
                ShowCursor(FALSE);
                g_cursorVisible = false;
            }

            LONGLONG pts = 0;
            bool hasNewFrame = (!g_audioOnlyMode && g_mediaEngine && g_mediaEngine->OnVideoStreamTick(&pts) == S_OK);
            bool dueUiFrame = showUI && ((now - lastUiRender) >= 33);

            if (hasNewFrame || dueUiFrame) {
                if (showUI) lastUiRender = now;

                RECT rc{};
                GetClientRect(g_hWnd, &rc);
                int cw = rc.right - rc.left;
                int ch = rc.bottom - rc.top;

                float halfSpan = 0.5f / g_zoom;
                float cx = 0.5f + g_panX;
                float cy = 0.5f + g_panY;
                MFVideoNormalizedRect srcRect = {
                    cx - halfSpan, cy - halfSpan,
                    cx + halfSpan, cy + halfSpan
                };
                MFARGB borderColor = { 0, 0, 0, 255 };

                if (noVideoMode) {
                    constexpr std::array<float, 4> clearColor = { 0.04f, 0.03f, 0.05f, 1.0f };
                    g_d3dContext->ClearRenderTargetView(g_rtv.Get(), clearColor.data());
                } else if (g_backBuffer) {
                    g_mediaEngine->TransferVideoFrame(g_backBuffer.Get(), &srcRect, &rc, &borderColor);
                }

                if (showUI && cw > 0 && ch > 0) {
                    BuildPlayerUI(cw, ch, noVideoMode);
                }

                g_swapChain->Present(1, 0);
            } else {
                Sleep(isPlaying ? 1 : 10);
            }
        }
    }

    SetThreadExecutionState(ES_CONTINUOUS);

    if (g_mediaEngine) {
        g_mediaEngine->Shutdown();
        g_mediaEngine.Reset();
    }
    g_iconBrush.Reset();
    g_ui.ReleaseDXGISwapChain();
    g_rtv.Reset();
    g_backBuffer.Reset();
    g_swapChain.Reset();
    g_d3dContext.Reset();
    g_d3dDevice.Reset();

    MFShutdown();
    CoUninitialize();
    timeEndPeriod(1);
    return 0;
}
