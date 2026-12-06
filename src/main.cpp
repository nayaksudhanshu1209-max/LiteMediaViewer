#include "common.h"
#include "system_controls.h"
#include "mpv_engine.h"
#include "folder_scanner.h"
#include "overlay_ui.h"

#include <commdlg.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <windowsx.h>
#include <cmath>
#include <memory>

namespace {

constexpr wchar_t kMainClass[]   = L"LiteMediaViewer_MainWindow";
constexpr wchar_t kMutexName[]   = L"Local\\LiteMediaViewer_SingleInstance_Mutex";
constexpr UINT_PTR kUiTimerId    = 1;
constexpr UINT_PTR kClickTimerId = 2;

enum MenuCmd : UINT {
    IDM_OPEN_FILE    = 1001,
    IDM_PLAY_PAUSE   = 1002,
    IDM_FULLSCREEN   = 1003,
    IDM_MINI_MODE    = 1004,
    IDM_PLAYLIST     = 1005,
    IDM_LOAD_SUB     = 1006,
    IDM_ROTATE_90    = 1007,
    IDM_REGISTER_EXT = 1008,
    IDM_UNREG_EXT    = 1009,
    IDM_EXIT         = 1010
};

enum class DragMode { None, Pending, Brightness, Volume, Seek, Pan };

class App {
public:
    HINSTANCE hInst = nullptr;
    HWND hwndMain = nullptr;
    HWND hwndVideo = nullptr;
    std::wstring pendingLaunchFile;

    SystemControls sysCtrl;
    MpvEngine mpv;
    FolderScanner scanner;
    OverlayUI overlay;

    std::vector<FolderEntry> playlist;
    int currentIndex = -1;

    // Cached system readouts
    int  cachedVol = 50;
    bool cachedMuted = false;
    int  cachedBri = 50;

    // Window state
    bool isFullscreen = false;
    bool isMiniMode = false;
    WINDOWPLACEMENT savedPlacement{ sizeof(WINDOWPLACEMENT) };
    DWORD savedStyle = WS_OVERLAPPEDWINDOW;

    // Mouse / Trackpad / Gesture state
    int wheelAccumY = 0;
    int wheelAccumX = 0;
    DragMode dragMode = DragMode::None;
    POINT dragStart{};
    POINT dragLast{};
    double dragStartSeekPos = 0.0;
    bool suppressNextSingleClick = false;
    bool pendingSingleClick = false;

    ULONGLONG lastZoomArgs = 0;
    POINT lastPanPt{};
    int panAccumX = 0;

    bool CreateMainWindow(HINSTANCE instance, int nCmdShow) {
        hInst = instance;

        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_DBLCLKS;
        wc.lpfnWndProc = &App::StaticWndProc;
        wc.hInstance = hInst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = CreateSolidBrush(RGB(14, 14, 16));
        wc.lpszClassName = kMainClass;
        RegisterClassExW(&wc);

        hwndMain = CreateWindowExW(
            WS_EX_ACCEPTFILES,
            kMainClass,
            L"LiteMediaViewer",
            WS_OVERLAPPEDWINDOW,
            CW_USEDEFAULT, CW_USEDEFAULT, 1120, 680,
            nullptr, nullptr, hInst, this);
        if (!hwndMain) return false;

        // Dark title bar on Windows 10/11
        BOOL dark = TRUE;
        DwmSetWindowAttribute(hwndMain, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof(dark));

        // Child window for libmpv; WS_DISABLED routes all mouse/wheel/gesture input to hwndMain cleanly
        hwndVideo = CreateWindowExW(
            0, L"STATIC", L"",
            WS_CHILD | WS_VISIBLE | WS_DISABLED,
            0, 0, 1120, 680,
            hwndMain, nullptr, hInst, nullptr);

        // Window-first instant cold start: show & paint immediately BEFORE initializing libmpv/COM
        ShowWindow(hwndMain, nCmdShow);
        UpdateWindow(hwndMain);

        PostMessageW(hwndMain, WM_APP_DEFERRED_INIT, 0, 0);
        return true;
    }

    void DeferredInit() {
        sysCtrl.Initialize(hwndMain);
        sysCtrl.GetVolume(cachedVol, cachedMuted);

        overlay.Initialize(hInst, hwndMain);

        std::wstring cfgDir = ResolveConfigDirectory();
        mpv.Initialize(hwndVideo, hwndMain, cfgDir);

        SetTimer(hwndMain, kUiTimerId, 120, nullptr);

        if (!pendingLaunchFile.empty()) {
            OpenFile(pendingLaunchFile);
            pendingLaunchFile.clear();
        } else {
            RedrawOverlay();
        }
    }

    void OpenFile(const std::wstring& path) {
        if (!IsAllowedLocalPath(path)) {
            overlay.ShowOsd(L"Offline mode: local files only", -1, 1800);
            RedrawOverlay();
            return;
        }
        if (mpv.LoadLocalFile(path)) {
            SetWindowTextW(hwndMain, (std::wstring(PathFindFileNameW(path.c_str())) + L" — LiteMediaViewer").c_str());
            overlay.ShowHud(2600);
            scanner.ScanAsync(path, hwndMain);
            UpdateWakeLock();
            RedrawOverlay();
        }
    }

    void StepFolder(int delta) {
        if (playlist.empty()) return;
        int next = currentIndex + delta;
        if (next < 0) next = static_cast<int>(playlist.size()) - 1;
        if (next >= static_cast<int>(playlist.size())) next = 0;
        currentIndex = next;
        OpenFile(playlist[currentIndex].fullPath);
    }

    void UpdateWakeLock() {
        const auto& st = mpv.State();
        bool keepAwake = (st.kind == MediaKind::Video && !st.paused && !st.eofReached);
        SetThreadExecutionState(keepAwake ? (ES_CONTINUOUS | ES_DISPLAY_REQUIRED) : ES_CONTINUOUS);
    }

    void AdjustSystemVolume(int delta) {
        if (sysCtrl.HasSystemAudio() && sysCtrl.AdjustVolume(delta, cachedVol, cachedMuted)) {
            wchar_t buf[64];
            swprintf_s(buf, L"System Volume: %d%%", cachedVol);
            overlay.ShowOsd(buf, cachedVol);
        } else {
            mpv.AdjustInternalVolume(delta);
            cachedVol = mpv.State().internalVolume;
            wchar_t buf[64];
            swprintf_s(buf, L"Volume: %d%%", cachedVol);
            overlay.ShowOsd(buf, cachedVol);
        }
        RedrawOverlay();
    }

    void ToggleSystemMute() {
        if (sysCtrl.HasSystemAudio() && sysCtrl.ToggleMute(cachedVol, cachedMuted)) {
            overlay.ShowOsd(cachedMuted ? L"System Muted" : (L"System Volume: " + std::to_wstring(cachedVol) + L"%"),
                            cachedMuted ? 0 : cachedVol);
            RedrawOverlay();
        }
    }

    void AdjustSystemBrightness(int delta) {
        if (sysCtrl.AdjustBrightness(delta, cachedBri)) {
            wchar_t buf[64];
            swprintf_s(buf, L"Brightness: %d%%", cachedBri);
            overlay.ShowOsd(buf, cachedBri);
        } else {
            overlay.ShowOsd(L"Brightness control unavailable", -1, 1200);
        }
        RedrawOverlay();
    }

    void ToggleFullscreen() {
        if (!isFullscreen) {
            isMiniMode = false;
            savedStyle = GetWindowLongW(hwndMain, GWL_STYLE);
            GetWindowPlacement(hwndMain, &savedPlacement);
            MONITORINFO mi{ sizeof(mi) };
            GetMonitorInfoW(MonitorFromWindow(hwndMain, MONITOR_DEFAULTTONEAREST), &mi);
            SetWindowLongW(hwndMain, GWL_STYLE, savedStyle & ~WS_OVERLAPPEDWINDOW);
            SetWindowPos(hwndMain, HWND_TOP,
                         mi.rcMonitor.left, mi.rcMonitor.top,
                         mi.rcMonitor.right - mi.rcMonitor.left,
                         mi.rcMonitor.bottom - mi.rcMonitor.top,
                         SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
            isFullscreen = true;
        } else {
            SetWindowLongW(hwndMain, GWL_STYLE, savedStyle);
            SetWindowPlacement(hwndMain, &savedPlacement);
            SetWindowPos(hwndMain, nullptr, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
            isFullscreen = false;
        }
    }

    void ToggleMiniMode() {
        if (isFullscreen) ToggleFullscreen();
        if (!isMiniMode) {
            savedStyle = GetWindowLongW(hwndMain, GWL_STYLE);
            SetWindowLongW(hwndMain, GWL_STYLE, (savedStyle & ~WS_OVERLAPPEDWINDOW) | WS_POPUP | WS_THICKFRAME);
            SetWindowPos(hwndMain, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_FRAMECHANGED);
            isMiniMode = true;
        } else {
            SetWindowLongW(hwndMain, GWL_STYLE, savedStyle);
            SetWindowPos(hwndMain, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_FRAMECHANGED);
            isMiniMode = false;
        }
    }

    void OpenFileDialog() {
        wchar_t buf[MAX_PATH] = {};
        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner = hwndMain;
        ofn.lpstrFilter = L"All Media\0*.mp4;*.mkv;*.webm;*.avi;*.mov;*.mp3;*.flac;*.wav;*.ogg;*.opus;*.m4a;*.jpg;*.jpeg;*.png;*.webp;*.gif;*.avif;*.bmp;*.tif;*.tiff;*.ico\0All Files\0*.*\0";
        ofn.lpstrFile = buf;
        ofn.nMaxFile = MAX_PATH;
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
        if (GetOpenFileNameW(&ofn)) {
            OpenFile(buf);
        }
    }

    void OpenSubtitleDialog() {
        wchar_t buf[MAX_PATH] = {};
        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner = hwndMain;
        ofn.lpstrFilter = L"Subtitles\0*.srt;*.ass;*.ssa;*.vtt;*.sub\0All Files\0*.*\0";
        ofn.lpstrFile = buf;
        ofn.nMaxFile = MAX_PATH;
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
        if (GetOpenFileNameW(&ofn)) {
            if (mpv.AddLocalSubtitle(buf)) {
                overlay.ShowOsd(L"Subtitle loaded");
                RedrawOverlay();
            }
        }
    }

    void ShowContextMenu(POINT screenPt) {
        HMENU menu = CreatePopupMenu();
        AppendMenuW(menu, MF_STRING, IDM_OPEN_FILE,    L"Open Local File...\tCtrl+O");
        AppendMenuW(menu, MF_STRING, IDM_PLAY_PAUSE,   L"Play / Pause\tSpace");
        AppendMenuW(menu, MF_STRING, IDM_PLAYLIST,     L"Toggle Folder Playlist\tL");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, IDM_FULLSCREEN,   L"Fullscreen\tF");
        AppendMenuW(menu, MF_STRING, IDM_MINI_MODE,    L"Borderless Mini-Mode\tEnter");
        AppendMenuW(menu, MF_STRING, IDM_LOAD_SUB,     L"Load Local Subtitle...");
        AppendMenuW(menu, MF_STRING, IDM_ROTATE_90,    L"Rotate 90°\tR");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, IDM_REGISTER_EXT, L"Register File Associations (HKCU)");
        AppendMenuW(menu, MF_STRING, IDM_UNREG_EXT,    L"Unregister File Associations");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, IDM_EXIT,         L"Exit");

        TrackPopupMenu(menu, TPM_RIGHTBUTTON, screenPt.x, screenPt.y, 0, hwndMain, nullptr);
        DestroyMenu(menu);
    }

    void RedrawOverlay() {
        overlay.Render(mpv.State(), playlist, currentIndex, cachedVol, cachedMuted, cachedBri);
    }

    static bool RegisterAssociations(bool enable) {
        static const wchar_t* kExts[] = {
            L".mp4", L".mkv", L".webm", L".avi", L".mov", L".wmv", L".m4v",
            L".mp3", L".flac", L".wav", L".ogg", L".opus", L".m4a",
            L".jpg", L".jpeg", L".png", L".webp", L".gif", L".avif", L".bmp"
        };
        wchar_t exePath[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, exePath, MAX_PATH);

        if (enable) {
            std::wstring cmd = L"\"" + std::wstring(exePath) + L"\" \"%1\"";
            HKEY hKey = nullptr;
            if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Classes\\LiteMediaViewer.Media\\shell\\open\\command",
                                0, nullptr, 0, KEY_WRITE, nullptr, &hKey, nullptr) == ERROR_SUCCESS) {
                RegSetValueExW(hKey, nullptr, 0, REG_SZ, reinterpret_cast<const BYTE*>(cmd.c_str()),
                               static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t)));
                RegCloseKey(hKey);
            }
            for (auto ext : kExts) {
                std::wstring keyPath = std::wstring(L"Software\\Classes\\") + ext + L"\\OpenWithProgids";
                if (RegCreateKeyExW(HKEY_CURRENT_USER, keyPath.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &hKey, nullptr) == ERROR_SUCCESS) {
                    RegSetValueExW(hKey, L"LiteMediaViewer.Media", 0, REG_NONE, nullptr, 0);
                    RegCloseKey(hKey);
                }
            }
        } else {
            RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Classes\\LiteMediaViewer.Media");
            for (auto ext : kExts) {
                std::wstring keyPath = std::wstring(L"Software\\Classes\\") + ext + L"\\OpenWithProgids";
                HKEY hKey = nullptr;
                if (RegOpenKeyExW(HKEY_CURRENT_USER, keyPath.c_str(), 0, KEY_WRITE, &hKey) == ERROR_SUCCESS) {
                    RegDeleteValueW(hKey, L"LiteMediaViewer.Media");
                    RegCloseKey(hKey);
                }
            }
        }
        SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
        return true;
    }

    LRESULT HandleMessage(UINT msg, WPARAM wp, LPARAM lp) {
        switch (msg) {
        case WM_APP_DEFERRED_INIT:
            DeferredInit();
            return 0;

        case WM_APP_MPV_WAKEUP:
            mpv.ProcessEvents(
                [this]() { UpdateWakeLock(); RedrawOverlay(); },
                [this]() { if (mpv.State().kind == MediaKind::Audio) StepFolder(+1); });
            return 0;

        case WM_APP_FOLDER_SCANNED:
            playlist = scanner.SnapshotEntries();
            currentIndex = scanner.FindIndexByPath(mpv.State().filePath);
            RedrawOverlay();
            return 0;

        case WM_APP_BRIGHTNESS_READY:
            cachedBri = static_cast<int>(lp);
            RedrawOverlay();
            return 0;

        case WM_SIZE: {
            int w = LOWORD(lp), h = HIWORD(lp);
            if (hwndVideo) MoveWindow(hwndVideo, 0, 0, w, h, TRUE);
            overlay.SyncBoundsToOwner();
            RedrawOverlay();
            return 0;
        }
        case WM_MOVE:
            overlay.SyncBoundsToOwner();
            return 0;

        case WM_TIMER:
            if (wp == kUiTimerId) {
                overlay.Tick(GetTickCount());
                RedrawOverlay();
            } else if (wp == kClickTimerId) {
                KillTimer(hwndMain, kClickTimerId);
                if (pendingSingleClick && !suppressNextSingleClick) {
                    if (mpv.State().kind == MediaKind::Video || mpv.State().kind == MediaKind::Audio) {
                        mpv.TogglePause();
                        overlay.ShowHud();
                        RedrawOverlay();
                    }
                }
                pendingSingleClick = false;
                suppressNextSingleClick = false;
            }
            return 0;

        case WM_DROPFILES: {
            HDROP hDrop = reinterpret_cast<HDROP>(wp);
            wchar_t path[MAX_PATH] = {};
            if (DragQueryFileW(hDrop, 0, path, MAX_PATH) > 0) {
                OpenFile(path);
            }
            DragFinish(hDrop);
            return 0;
        }

        case WM_COPYDATA: {
            auto* cds = reinterpret_cast<COPYDATASTRUCT*>(lp);
            if (cds && cds->dwData == COPYDATA_OPEN_FILE && cds->lpData && cds->cbData >= sizeof(wchar_t)) {
                std::wstring path(static_cast<const wchar_t*>(cds->lpData), cds->cbData / sizeof(wchar_t));
                if (!path.empty() && path.back() == L'\0') path.pop_back();
                OpenFile(path);
                if (IsIconic(hwndMain)) ShowWindow(hwndMain, SW_RESTORE);
                SetForegroundWindow(hwndMain);
                return TRUE;
            }
            return FALSE;
        }

        case WM_MOUSEMOVE: {
            POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            if (dragMode == DragMode::None) {
                overlay.ShowHud();
                RedrawOverlay();
            } else {
                int dx = pt.x - dragStart.x;
                int dy = pt.y - dragStart.y;
                int stepX = pt.x - dragLast.x;
                int stepY = pt.y - dragLast.y;
                dragLast = pt;

                if (dragMode == DragMode::Pending && (std::abs(dx) > 10 || std::abs(dy) > 10)) {
                    RECT rc{};
                    GetClientRect(hwndMain, &rc);
                    int w = std::max(1L, rc.right - rc.left);
                    if (mpv.State().kind == MediaKind::Image) {
                        dragMode = DragMode::Pan;
                    } else if (std::abs(dx) > std::abs(dy)) {
                        dragMode = DragMode::Seek;
                        dragStartSeekPos = mpv.State().position;
                    } else {
                        dragMode = (dragStart.x < w / 2) ? DragMode::Brightness : DragMode::Volume;
                    }
                }

                if (dragMode == DragMode::Pan) {
                    RECT rc{};
                    GetClientRect(hwndMain, &rc);
                    double scale = std::pow(2.0, mpv.State().zoom);
                    double nx = static_cast<double>(stepX) / std::max(1.0, (rc.right - rc.left) * scale);
                    double ny = static_cast<double>(stepY) / std::max(1.0, (rc.bottom - rc.top) * scale);
                    mpv.AdjustPan(nx, ny);
                } else if (dragMode == DragMode::Brightness && std::abs(stepY) >= 4) {
                    AdjustSystemBrightness(stepY < 0 ? +2 : -2);
                } else if (dragMode == DragMode::Volume && std::abs(stepY) >= 4) {
                    AdjustSystemVolume(stepY < 0 ? +2 : -2);
                } else if (dragMode == DragMode::Seek) {
                    double target = dragStartSeekPos + (dx * 0.25);
                    mpv.SeekAbsolute(target);
                    overlay.ShowOsd(L"Seek: " + FormatTimeSec(std::max(0.0, target)));
                    RedrawOverlay();
                }
            }
            return 0;
        }

        case WM_LBUTTONDOWN: {
            POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            auto hit = overlay.HitTest(pt.x, pt.y, mpv.State(), playlist);
            if (hit.zone == OverlayHitResult::Zone::SeekBar) {
                mpv.SeekAbsolute(hit.seekRatio * mpv.State().duration);
                overlay.ShowHud();
                RedrawOverlay();
                return 0;
            }
            if (hit.zone == OverlayHitResult::Zone::PlayPauseBtn) {
                mpv.TogglePause();
                return 0;
            }
            if (hit.zone == OverlayHitResult::Zone::PlaylistBtn) {
                overlay.ToggleDrawer();
                RedrawOverlay();
                return 0;
            }
            if (hit.zone == OverlayHitResult::Zone::DrawerItem) {
                currentIndex = hit.drawerIndex;
                OpenFile(playlist[currentIndex].fullPath);
                return 0;
            }

            SetCapture(hwndMain);
            dragMode = DragMode::Pending;
            dragStart = dragLast = pt;
            return 0;
        }

        case WM_LBUTTONUP: {
            if (GetCapture() == hwndMain) ReleaseCapture();
            bool wasClick = (dragMode == DragMode::Pending);
            dragMode = DragMode::None;
            if (wasClick) {
                pendingSingleClick = true;
                SetTimer(hwndMain, kClickTimerId, GetDoubleClickTime(), nullptr);
            }
            return 0;
        }

        case WM_LBUTTONDBLCLK: {
            KillTimer(hwndMain, kClickTimerId);
            pendingSingleClick = false;
            suppressNextSingleClick = true;

            if (mpv.State().kind == MediaKind::Image) {
                if (std::abs(mpv.State().zoom) > 0.05) {
                    mpv.ResetView();
                    overlay.ShowOsd(L"Fit to Window");
                } else {
                    RECT rc{};
                    GetClientRect(hwndMain, &rc);
                    mpv.SetOneToOneZoom(rc.right - rc.left, rc.bottom - rc.top);
                    overlay.ShowOsd(L"1:1 Pixel Zoom");
                }
                RedrawOverlay();
            } else {
                ToggleFullscreen();
            }
            return 0;
        }

        case WM_RBUTTONUP: {
            POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            ClientToScreen(hwndMain, &pt);
            ShowContextMenu(pt);
            return 0;
        }

        case WM_MOUSEWHEEL: {
            // Accumulate fractional high-precision trackpad two-finger scroll deltas
            wheelAccumY += GET_WHEEL_DELTA_WPARAM(wp);
            POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            ScreenToClient(hwndMain, &pt);
            bool ctrl = (GET_KEYSTATE_WPARAM(wp) & MK_CONTROL) != 0;
            bool shift = (GET_KEYSTATE_WPARAM(wp) & MK_SHIFT) != 0;

            if (overlay.IsDrawerOpen()) {
                RECT rc{};
                GetClientRect(hwndMain, &rc);
                if (pt.x >= rc.right - 300) {
                    while (std::abs(wheelAccumY) >= WHEEL_DELTA) {
                        overlay.ScrollDrawer(wheelAccumY > 0 ? -2 : +2);
                        wheelAccumY += (wheelAccumY > 0) ? -WHEEL_DELTA : WHEEL_DELTA;
                    }
                    RedrawOverlay();
                    return 0;
                }
            }

            if (mpv.State().kind == MediaKind::Image || ctrl) {
                double steps = static_cast<double>(wheelAccumY) / static_cast<double>(WHEEL_DELTA);
                wheelAccumY = 0;
                mpv.AdjustZoom(steps * 0.20);
                int pct = static_cast<int>(std::lround(std::pow(2.0, mpv.State().zoom) * 100.0));
                overlay.ShowOsd(L"Zoom: " + std::to_wstring(pct) + L"%");
                RedrawOverlay();
                return 0;
            }

            auto hit = overlay.HitTest(pt.x, pt.y, mpv.State(), playlist);
            while (std::abs(wheelAccumY) >= WHEEL_DELTA) {
                int dir = (wheelAccumY > 0) ? +1 : -1;
                wheelAccumY -= dir * WHEEL_DELTA;
                if (shift || hit.zone == OverlayHitResult::Zone::SeekBar) {
                    mpv.SeekRelative(dir * 5.0);
                    overlay.ShowHud();
                } else {
                    AdjustSystemVolume(dir * 5);
                }
            }
            return 0;
        }

        case WM_MOUSEHWHEEL: {
            wheelAccumX += GET_WHEEL_DELTA_WPARAM(wp);
            if (mpv.State().kind == MediaKind::Image && std::abs(mpv.State().zoom) > 0.05) {
                double steps = static_cast<double>(wheelAccumX) / static_cast<double>(WHEEL_DELTA);
                wheelAccumX = 0;
                mpv.AdjustPan(-steps * 0.08, 0.0);
                return 0;
            }
            while (std::abs(wheelAccumX) >= WHEEL_DELTA) {
                int dir = (wheelAccumX > 0) ? +1 : -1;
                wheelAccumX -= dir * WHEEL_DELTA;
                StepFolder(dir);
            }
            return 0;
        }

        case WM_GESTURE: {
            GESTUREINFO gi{};
            gi.cbSize = sizeof(gi);
            if (GetGestureInfo(reinterpret_cast<HGESTUREINFO>(lp), &gi)) {
                if (gi.dwID == GID_ZOOM) {
                    if (gi.dwFlags & GF_BEGIN) {
                        lastZoomArgs = gi.ullArguments;
                    } else if (lastZoomArgs > 0 && gi.ullArguments > 0) {
                        double ratio = static_cast<double>(gi.ullArguments) / static_cast<double>(lastZoomArgs);
                        lastZoomArgs = gi.ullArguments;
                        mpv.AdjustZoom(std::log2(ratio));
                        int pct = static_cast<int>(std::lround(std::pow(2.0, mpv.State().zoom) * 100.0));
                        overlay.ShowOsd(L"Zoom: " + std::to_wstring(pct) + L"%");
                        RedrawOverlay();
                    }
                } else if (gi.dwID == GID_PAN) {
                    POINT pt{ gi.ptsLocation.x, gi.ptsLocation.y };
                    if (gi.dwFlags & GF_BEGIN) {
                        lastPanPt = pt;
                        panAccumX = 0;
                    } else {
                        int dx = pt.x - lastPanPt.x;
                        lastPanPt = pt;
                        panAccumX += dx;
                        if (gi.dwFlags & GF_END) {
                            if (panAccumX > 90)       StepFolder(-1);
                            else if (panAccumX < -90) StepFolder(+1);
                            panAccumX = 0;
                        }
                    }
                }
                CloseGestureInfoHandle(reinterpret_cast<HGESTUREINFO>(lp));
                return 0;
            }
            break;
        }

        case WM_KEYDOWN:
        case WM_SYSKEYDOWN: {
            bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            bool ctrl  = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            bool alt   = (GetKeyState(VK_MENU) & 0x8000) != 0;

            if (ctrl && wp == 'O') { OpenFileDialog(); return 0; }

            switch (wp) {
            case VK_SPACE:
            case 'K':
                mpv.TogglePause();
                overlay.ShowHud();
                RedrawOverlay();
                return 0;
            case VK_LEFT:
                if (mpv.State().kind == MediaKind::Image) StepFolder(-1);
                else { mpv.SeekRelative(shift ? -1.0 : -5.0, shift); overlay.ShowHud(); RedrawOverlay(); }
                return 0;
            case VK_RIGHT:
                if (mpv.State().kind == MediaKind::Image) StepFolder(+1);
                else { mpv.SeekRelative(shift ? +1.0 : +5.0, shift); overlay.ShowHud(); RedrawOverlay(); }
                return 0;
            case VK_OEM_COMMA:  mpv.FrameStep(false); return 0;
            case VK_OEM_PERIOD: mpv.FrameStep(true);  return 0;
            case VK_OEM_4: /* [ */
                mpv.AdjustSpeed(-0.25);
                overlay.ShowOsd(L"Speed: " + std::to_wstring(mpv.State().speed).substr(0, 4) + L"x");
                RedrawOverlay();
                return 0;
            case VK_OEM_6: /* ] */
                mpv.AdjustSpeed(+0.25);
                overlay.ShowOsd(L"Speed: " + std::to_wstring(mpv.State().speed).substr(0, 4) + L"x");
                RedrawOverlay();
                return 0;
            case VK_BACK:
                mpv.ResetSpeed();
                overlay.ShowOsd(L"Speed: 1.00x");
                RedrawOverlay();
                return 0;
            case VK_UP:
                if (alt) AdjustSystemBrightness(+5);
                else     AdjustSystemVolume(+5);
                return 0;
            case VK_DOWN:
                if (alt) AdjustSystemBrightness(-5);
                else     AdjustSystemVolume(-5);
                return 0;
            case VK_VOLUME_UP:   AdjustSystemVolume(+5); return 0;
            case VK_VOLUME_DOWN: AdjustSystemVolume(-5); return 0;
            case VK_VOLUME_MUTE:
            case 'M':            ToggleSystemMute(); return 0;
            case VK_F6:          AdjustSystemBrightness(-5); return 0;
            case VK_F7:          AdjustSystemBrightness(+5); return 0;
            case VK_PRIOR:
            case 'P':            StepFolder(-1); return 0;
            case VK_NEXT:
            case 'N':            StepFolder(+1); return 0;
            case 'F':
            case VK_F11:         ToggleFullscreen(); return 0;
            case VK_RETURN:      ToggleMiniMode(); return 0;
            case 'L':            overlay.ToggleDrawer(); RedrawOverlay(); return 0;
            case 'A':            mpv.CycleAudioTrack(); overlay.ShowOsd(L"Audio Track Cycled"); RedrawOverlay(); return 0;
            case 'S':            mpv.CycleSubtitleTrack(); overlay.ShowOsd(L"Subtitle Track Cycled"); RedrawOverlay(); return 0;
            case 'R':            mpv.Rotate90(); overlay.ShowOsd(L"Rotate: " + std::to_wstring(mpv.State().rotation) + L"°"); RedrawOverlay(); return 0;
            case '0':            mpv.ResetView(); overlay.ShowOsd(L"Fit to Window"); RedrawOverlay(); return 0;
            case '1': {
                RECT rc{};
                GetClientRect(hwndMain, &rc);
                mpv.SetOneToOneZoom(rc.right - rc.left, rc.bottom - rc.top);
                overlay.ShowOsd(L"1:1 Pixel Zoom");
                RedrawOverlay();
                return 0;
            }
            case VK_ESCAPE:
                if (overlay.IsDrawerOpen()) { overlay.CloseDrawer(); RedrawOverlay(); }
                else if (isFullscreen)      { ToggleFullscreen(); }
                else if (isMiniMode)        { ToggleMiniMode(); }
                return 0;
            }
            break;
        }

        case WM_COMMAND:
            switch (LOWORD(wp)) {
            case IDM_OPEN_FILE:    OpenFileDialog(); return 0;
            case IDM_PLAY_PAUSE:   mpv.TogglePause(); return 0;
            case IDM_FULLSCREEN:   ToggleFullscreen(); return 0;
            case IDM_MINI_MODE:    ToggleMiniMode(); return 0;
            case IDM_PLAYLIST:     overlay.ToggleDrawer(); RedrawOverlay(); return 0;
            case IDM_LOAD_SUB:     OpenSubtitleDialog(); return 0;
            case IDM_ROTATE_90:    mpv.Rotate90(); return 0;
            case IDM_REGISTER_EXT: RegisterAssociations(true); overlay.ShowOsd(L"File associations registered"); RedrawOverlay(); return 0;
            case IDM_UNREG_EXT:    RegisterAssociations(false); overlay.ShowOsd(L"File associations removed"); RedrawOverlay(); return 0;
            case IDM_EXIT:         DestroyWindow(hwndMain); return 0;
            }
            break;

        case WM_DESTROY:
            KillTimer(hwndMain, kUiTimerId);
            SetThreadExecutionState(ES_CONTINUOUS);
            scanner.Cancel();
            mpv.Shutdown();
            overlay.Shutdown();
            sysCtrl.Shutdown();
            PostQuitMessage(0);
            return 0;
        }
        return DefWindowProcW(hwndMain, msg, wp, lp);
    }

    static LRESULT CALLBACK StaticWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        App* app = nullptr;
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            app = static_cast<App*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
            app->hwndMain = hwnd;
        } else {
            app = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }
        return app ? app->HandleMessage(msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
    }
};

} // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int nCmdShow) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::wstring fileArg;

    if (argv) {
        for (int i = 1; i < argc; ++i) {
            std::wstring arg = argv[i];
            if (arg == L"--register") {
                App::RegisterAssociations(true);
                LocalFree(argv);
                return 0;
            }
            if (arg == L"--unregister") {
                App::RegisterAssociations(false);
                LocalFree(argv);
                return 0;
            }
            if (fileArg.empty()) fileArg = arg;
        }
        LocalFree(argv);
    }

    // Single-instance check + WM_COPYDATA forwarding
    HANDLE hMutex = CreateMutexW(nullptr, TRUE, kMutexName);
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND existing = FindWindowW(kMainClass, nullptr);
        if (existing) {
            if (!fileArg.empty()) {
                COPYDATASTRUCT cds{};
                cds.dwData = COPYDATA_OPEN_FILE;
                cds.cbData = static_cast<DWORD>((fileArg.size() + 1) * sizeof(wchar_t));
                cds.lpData = const_cast<wchar_t*>(fileArg.c_str());
                SendMessageW(existing, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&cds));
            } else {
                if (IsIconic(existing)) ShowWindow(existing, SW_RESTORE);
                SetForegroundWindow(existing);
            }
        }
        if (hMutex) CloseHandle(hMutex);
        return 0;
    }

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    auto app = std::make_unique<App>();
    app->pendingLaunchFile = fileArg;
    if (!app->CreateMainWindow(hInst, nCmdShow)) {
        CoUninitialize();
        if (hMutex) CloseHandle(hMutex);
        return 1;
    }

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    app.reset();
    CoUninitialize();
    if (hMutex) CloseHandle(hMutex);
    return static_cast<int>(msg.wParam);
}