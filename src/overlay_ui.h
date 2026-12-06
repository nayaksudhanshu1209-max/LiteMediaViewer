#pragma once

#include "common.h"
#include "mpv_engine.h"
#include "folder_scanner.h"

#include <d2d1.h>
#include <dwrite.h>
#include <string>
#include <vector>

struct OverlayHitResult {
    enum class Zone { None, SeekBar, PlayPauseBtn, PrevBtn, NextBtn, PlaylistBtn, DrawerItem };
    Zone zone = Zone::None;
    double seekRatio = 0.0;
    int drawerIndex = -1;
};

class OverlayUI {
public:
    OverlayUI() = default;
    ~OverlayUI();

    bool Initialize(HINSTANCE hInst, HWND ownerHwnd);
    void Shutdown();
    void SyncBoundsToOwner();

    void ShowHud(DWORD durationMs = 2600);
    void HideHud();
    bool IsHudVisible() const { return m_hudVisible; }

    void ShowOsd(const std::wstring& text, int barPercent = -1, DWORD durationMs = 1500);
    void ToggleDrawer();
    void CloseDrawer();
    bool IsDrawerOpen() const { return m_drawerOpen; }
    void ScrollDrawer(int deltaItems);

    // Returns true if visibility changed or redraw is needed
    void Tick(DWORD nowMs);

    void Render(const PlaybackState& state,
                const std::vector<FolderEntry>& playlist,
                int currentIndex,
                int sysVolume,
                bool sysMuted,
                int sysBrightness);

    OverlayHitResult HitTest(int x, int y, const PlaybackState& state, const std::vector<FolderEntry>& playlist) const;

private:
    bool EnsureSurface(int width, int height);
    void ReleaseSurface();
    bool ShouldWindowBeVisible(const PlaybackState& state) const;

    HWND m_ownerHwnd = nullptr;
    HWND m_overlayHwnd = nullptr;
    int  m_width = 0;
    int  m_height = 0;

    ID2D1Factory*        m_d2dFactory = nullptr;
    ID2D1DCRenderTarget* m_rt         = nullptr;
    IDWriteFactory*      m_dwFactory  = nullptr;
    IDWriteTextFormat*   m_fontUi     = nullptr;
    IDWriteTextFormat*   m_fontTitle  = nullptr;
    IDWriteTextFormat*   m_fontSmall  = nullptr;

    HDC     m_memDC    = nullptr;
    HBITMAP m_dibBmp   = nullptr;
    HBITMAP m_oldBmp   = nullptr;

    bool  m_hudVisible = false;
    DWORD m_hudHideAt  = 0;

    bool         m_osdVisible = false;
    DWORD        m_osdHideAt  = 0;
    std::wstring m_osdText;
    int          m_osdBarPercent = -1;

    bool m_drawerOpen = false;
    int  m_drawerScroll = 0;
    bool m_windowShown = false;
};