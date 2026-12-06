#pragma once

#include <windows.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <string>
#include <vector>
#include <algorithm>
#include <cwctype>

constexpr UINT WM_APP_DEFERRED_INIT     = WM_APP + 1;
constexpr UINT WM_APP_MPV_WAKEUP        = WM_APP + 2;
constexpr UINT WM_APP_FOLDER_SCANNED    = WM_APP + 3;
constexpr UINT WM_APP_BRIGHTNESS_READY  = WM_APP + 4;

constexpr ULONG_PTR COPYDATA_OPEN_FILE  = 0x4C4D5631; // 'LMV1'

enum class MediaKind {
    None,
    Video,
    Audio,
    Image
};

inline std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), len, nullptr, nullptr);
    return out;
}

inline std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), len);
    return out;
}

inline std::wstring ToLowerW(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return s;
}

inline std::wstring GetFileExtensionLower(const std::wstring& path) {
    const wchar_t* ext = PathFindExtensionW(path.c_str());
    if (!ext || !*ext) return {};
    return ToLowerW(ext);
}

inline MediaKind ClassifyExtension(const std::wstring& path) {
    const std::wstring ext = GetFileExtensionLower(path);
    static const wchar_t* kImages[] = {
        L".jpg", L".jpeg", L".png", L".webp", L".gif", L".avif", L".bmp", L".tif", L".tiff", L".ico"
    };
    static const wchar_t* kAudio[] = {
        L".mp3", L".flac", L".wav", L".ogg", L".opus", L".m4a", L".aac", L".wma", L".aiff", L".alac", L".ape", L".wv"
    };
    static const wchar_t* kVideo[] = {
        L".mp4", L".mkv", L".webm", L".avi", L".mov", L".wmv", L".flv", L".m4v", L".mpg", L".mpeg", L".ts", L".m2ts", L".3gp", L".ogv"
    };
    for (auto e : kImages) if (ext == e) return MediaKind::Image;
    for (auto e : kAudio)  if (ext == e) return MediaKind::Audio;
    for (auto e : kVideo)  if (ext == e) return MediaKind::Video;
    return MediaKind::None;
}

inline bool IsAllowedLocalPath(const std::wstring& rawPath) {
    if (rawPath.empty()) return false;
    std::wstring lower = ToLowerW(rawPath);
    // Reject all network/stream URI schemes strictly for 100% offline guarantee
    static const wchar_t* kBlockedSchemes[] = {
        L"http://", L"https://", L"ftp://", L"ftps://", L"rtsp://", L"rtmp://",
        L"mms://", L"udp://", L"tcp://", L"ytdl://", L"edl://", L"av://", L"dav://"
    };
    for (auto s : kBlockedSchemes) {
        if (lower.rfind(s, 0) == 0) return false;
    }
    if (lower.find(L"://") != std::wstring::npos) return false;

    DWORD attrs = GetFileAttributesW(rawPath.c_str());
    return (attrs != INVALID_FILE_ATTRIBUTES) && !(attrs & FILE_ATTRIBUTE_DIRECTORY);
}

inline std::wstring GetExeDirectory() {
    wchar_t buf[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    PathRemoveFileSpecW(buf);
    return buf;
}

inline std::wstring ResolveConfigDirectory() {
    std::wstring portableDir = GetExeDirectory() + L"\\portable_config";
    CreateDirectoryW(portableDir.c_str(), nullptr);

    // Probe writeability; fall back to %APPDATA% only if executable directory is read-only
    std::wstring probe = portableDir + L"\\.write_test";
    HANDLE h = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        CloseHandle(h);
        CreateDirectoryW((portableDir + L"\\watch_later").c_str(), nullptr);
        return portableDir;
    }

    wchar_t* appData = nullptr;
    std::wstring fallback;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &appData)) && appData) {
        fallback = std::wstring(appData) + L"\\LiteMediaViewer";
        CoTaskMemFree(appData);
        CreateDirectoryW(fallback.c_str(), nullptr);
        CreateDirectoryW((fallback + L"\\watch_later").c_str(), nullptr);
    }
    return fallback;
}

inline std::wstring FormatTimeSec(double sec) {
    if (sec < 0.0) sec = 0.0;
    int total = static_cast<int>(sec + 0.5);
    int h = total / 3600;
    int m = (total % 3600) / 60;
    int s = total % 60;
    wchar_t buf[32];
    if (h > 0) swprintf_s(buf, L"%d:%02d:%02d", h, m, s);
    else       swprintf_s(buf, L"%02d:%02d", m, s);
    return buf;
}