#include "overlay_ui.h"
#include <algorithm>
#include <cmath>

namespace {
constexpr wchar_t kOverlayClass[] = L"LiteMediaViewer_OverlayClass";
constexpr float kDrawerWidth = 300.0f;
constexpr float kDrawerItemH = 36.0f;
constexpr float kHudBarHeight = 76.0f;

LRESULT CALLBACK OverlayWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    return DefWindowProcW(hwnd, msg, wp, lp);
}
} // namespace

OverlayUI::~OverlayUI() {
    Shutdown();
}

bool OverlayUI::Initialize(HINSTANCE hInst, HWND ownerHwnd) {
    m_ownerHwnd = ownerHwnd;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = OverlayWndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = kOverlayClass;
    RegisterClassExW(&wc);

    m_overlayHwnd = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
        kOverlayClass, L"",
        WS_POPUP,
        0, 0, 1, 1,
        ownerHwnd, nullptr, hInst, nullptr);
    if (!m_overlayHwnd) return false;

    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &m_d2dFactory))) return false;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(&m_dwFactory)))) return false;

    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    if (FAILED(m_d2dFactory->CreateDCRenderTarget(&props, &m_rt))) return false;

    m_dwFactory->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 15.0f, L"en-us", &m_fontUi);
    m_dwFactory->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_BOLD,
        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 22.0f, L"en-us", &m_fontTitle);
    m_dwFactory->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 13.0f, L"en-us", &m_fontSmall);

    if (m_fontUi)    m_fontUi->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    if (m_fontSmall) m_fontSmall->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);

    SyncBoundsToOwner();
    return true;
}

void OverlayUI::Shutdown() {
    ReleaseSurface();
    if (m_fontSmall)  { m_fontSmall->Release();  m_fontSmall  = nullptr; }
    if (m_fontTitle)  { m_fontTitle->Release();  m_fontTitle  = nullptr; }
    if (m_fontUi)     { m_fontUi->Release();     m_fontUi     = nullptr; }
    if (m_rt)         { m_rt->Release();         m_rt         = nullptr; }
    if (m_dwFactory)  { m_dwFactory->Release();  m_dwFactory  = nullptr; }
    if (m_d2dFactory) { m_d2dFactory->Release(); m_d2dFactory = nullptr; }
    if (m_overlayHwnd) {
        DestroyWindow(m_overlayHwnd);
        m_overlayHwnd = nullptr;
    }
}

void OverlayUI::SyncBoundsToOwner() {
    if (!m_ownerHwnd || !m_overlayHwnd) return;
    RECT rc{};
    GetClientRect(m_ownerHwnd, &rc);
    POINT pt{ rc.left, rc.top };
    ClientToScreen(m_ownerHwnd, &pt);
    int w = std::max(1L, rc.right - rc.left);
    int h = std::max(1L, rc.bottom - rc.top);

    SetWindowPos(m_overlayHwnd, HWND_TOP, pt.x, pt.y, w, h, SWP_NOACTIVATE | SWP_NOZORDER);
    EnsureSurface(w, h);
}

bool OverlayUI::EnsureSurface(int width, int height) {
    if (width == m_width && height == m_height && m_memDC && m_dibBmp) return true;
    ReleaseSurface();

    m_width = width;
    m_height = height;

    HDC screenDC = GetDC(nullptr);
    m_memDC = CreateCompatibleDC(screenDC);
    ReleaseDC(nullptr, screenDC);

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = width;
    bmi.bmiHeader.biHeight = -height; // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    m_dibBmp = CreateDIBSection(m_memDC, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!m_dibBmp) return false;
    m_oldBmp = static_cast<HBITMAP>(SelectObject(m_memDC, m_dibBmp));
    return true;
}

void OverlayUI::ReleaseSurface() {
    if (m_memDC) {
        if (m_oldBmp) { SelectObject(m_memDC, m_oldBmp); m_oldBmp = nullptr; }
        if (m_dibBmp) { DeleteObject(m_dibBmp); m_dibBmp = nullptr; }
        DeleteDC(m_memDC);
        m_memDC = nullptr;
    }
    m_width = 0;
    m_height = 0;
}

void OverlayUI::ShowHud(DWORD durationMs) {
    m_hudVisible = true;
    m_hudHideAt = GetTickCount() + durationMs;
}

void OverlayUI::HideHud() {
    m_hudVisible = false;
}

void OverlayUI::ShowOsd(const std::wstring& text, int barPercent, DWORD durationMs) {
    m_osdVisible = true;
    m_osdText = text;
    m_osdBarPercent = barPercent;
    m_osdHideAt = GetTickCount() + durationMs;
}

void OverlayUI::ToggleDrawer() {
    m_drawerOpen = !m_drawerOpen;
    if (m_drawerOpen) ShowHud(4000);
}

void OverlayUI::CloseDrawer() {
    m_drawerOpen = false;
}

void OverlayUI::ScrollDrawer(int deltaItems) {
    m_drawerScroll = std::max(0, m_drawerScroll + deltaItems);
}

void OverlayUI::Tick(DWORD nowMs) {
    if (m_hudVisible && !m_drawerOpen && static_cast<int32_t>(nowMs - m_hudHideAt) >= 0) {
        m_hudVisible = false;
    }
    if (m_osdVisible && static_cast<int32_t>(nowMs - m_osdHideAt) >= 0) {
        m_osdVisible = false;
    }
}

bool OverlayUI::ShouldWindowBeVisible(const PlaybackState& state) const {
    return m_hudVisible || m_osdVisible || m_drawerOpen ||
           state.kind == MediaKind::None || state.kind == MediaKind::Audio;
}

void OverlayUI::Render(const PlaybackState& state,
                       const std::vector<FolderEntry>& playlist,
                       int currentIndex,
                       int sysVolume,
                       bool sysMuted,
                       int sysBrightness) {
    if (!m_overlayHwnd || !m_rt || !m_memDC) return;

    if (!ShouldWindowBeVisible(state) || IsIconic(m_ownerHwnd)) {
        if (m_windowShown) {
            ShowWindow(m_overlayHwnd, SW_HIDE);
            m_windowShown = false;
        }
        return;
    }

    if (!m_windowShown) {
        ShowWindow(m_overlayHwnd, SW_SHOWNOACTIVATE);
        m_windowShown = true;
    }

    RECT rc{ 0, 0, m_width, m_height };
    if (FAILED(m_rt->BindDC(m_memDC, &rc))) return;

    const float W = static_cast<float>(m_width);
    const float H = static_cast<float>(m_height);

    ID2D1SolidColorBrush* brBg     = nullptr;
    ID2D1SolidColorBrush* brAccent = nullptr;
    ID2D1SolidColorBrush* brText   = nullptr;
    ID2D1SolidColorBrush* brMuted  = nullptr;
    ID2D1SolidColorBrush* brTrack  = nullptr;

    m_rt->CreateSolidColorBrush(D2D1::ColorF(0.08f, 0.08f, 0.10f, 0.84f), &brBg);
    m_rt->CreateSolidColorBrush(D2D1::ColorF(0.28f, 0.68f, 1.00f, 0.96f), &brAccent);
    m_rt->CreateSolidColorBrush(D2D1::ColorF(0.96f, 0.96f, 0.98f, 1.00f), &brText);
    m_rt->CreateSolidColorBrush(D2D1::ColorF(0.72f, 0.74f, 0.78f, 0.95f), &brMuted);
    m_rt->CreateSolidColorBrush(D2D1::ColorF(1.00f, 1.00f, 1.00f, 0.22f), &brTrack);

    m_rt->BeginDraw();
    m_rt->Clear(D2D1::ColorF(0, 0, 0, 0));

    // 1. Empty / Welcome Screen
    if (state.kind == MediaKind::None) {
        std::wstring msg = L"LiteMediaViewer (Offline)\nDrop a local Video, Audio, or Photo here — or press Ctrl+O";
        m_fontTitle->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        m_rt->DrawTextW(msg.c_str(), static_cast<UINT32>(msg.size()), m_fontTitle,
                        D2D1::RectF(40.0f, H * 0.42f, W - 40.0f, H * 0.65f), brMuted);
        m_fontTitle->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    }

    // 2. Audio Metadata Banner
    if (state.kind == MediaKind::Audio) {
        D2D1_ROUNDED_RECT card = D2D1::RoundedRect(
            D2D1::RectF(28.0f, 24.0f, std::min(W - 28.0f, 560.0f), 116.0f), 12.0f, 12.0f);
        m_rt->FillRoundedRectangle(card, brBg);

        m_rt->DrawTextW(state.title.c_str(), static_cast<UINT32>(state.title.size()), m_fontTitle,
                        D2D1::RectF(46.0f, 36.0f, std::min(W - 40.0f, 544.0f), 70.0f), brText);

        std::wstring sub = state.artist.empty() ? L"Local Audio" : state.artist;
        if (!state.album.empty()) sub += L"  •  " + state.album;
        m_rt->DrawTextW(sub.c_str(), static_cast<UINT32>(sub.size()), m_fontSmall,
                        D2D1::RectF(46.0f, 76.0f, std::min(W - 40.0f, 544.0f), 104.0f), brMuted);
    }

    // 3. Bottom HUD Bar (Video / Audio / Image info)
    if (m_hudVisible && state.kind != MediaKind::None) {
        const float top = H - kHudBarHeight - 16.0f;
        const float left = 20.0f;
        const float right = m_drawerOpen ? std::max(left + 200.0f, W - kDrawerWidth - 20.0f) : (W - 20.0f);
        D2D1_ROUNDED_RECT hudRect = D2D1::RoundedRect(D2D1::RectF(left, top, right, H - 16.0f), 12.0f, 12.0f);
        m_rt->FillRoundedRectangle(hudRect, brBg);

        if (state.kind == MediaKind::Image) {
            int zoomPct = static_cast<int>(std::lround(std::pow(2.0, state.zoom) * 100.0));
            wchar_t info[256];
            swprintf_s(info, L"%s   |   %lldx%lld   |   %d%%   |   %d°",
                       state.title.c_str(), state.width, state.height, zoomPct, state.rotation);
            m_rt->DrawTextW(info, static_cast<UINT32>(wcslen(info)), m_fontUi,
                            D2D1::RectF(left + 18.0f, top + 24.0f, right - 18.0f, top + 54.0f), brText);
        } else {
            // Seek bar
            const float barL = left + 18.0f;
            const float barR = right - 18.0f;
            const float barY = top + 18.0f;
            m_rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(barL, barY, barR, barY + 6.0f), 3.0f, 3.0f), brTrack);

            double ratio = (state.duration > 0.0) ? std::clamp(state.position / state.duration, 0.0, 1.0) : 0.0;
            float fillX = barL + static_cast<float>(ratio * (barR - barL));
            m_rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(barL, barY, fillX, barY + 6.0f), 3.0f, 3.0f), brAccent);
            m_rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(fillX, barY + 3.0f), 6.5f, 6.5f), brText);

            // Controls + Time + System Volume/Brightness readout
            std::wstring playGlyph = state.paused ? L"▶  Play" : L"⏸  Pause";
            m_rt->DrawTextW(playGlyph.c_str(), static_cast<UINT32>(playGlyph.size()), m_fontUi,
                            D2D1::RectF(barL, top + 36.0f, barL + 90.0f, top + 64.0f), brText);

            std::wstring timeStr = FormatTimeSec(state.position) + L" / " + FormatTimeSec(state.duration);
            if (std::abs(state.speed - 1.0) > 0.01) {
                wchar_t sp[16];
                swprintf_s(sp, L"  (%.2fx)", state.speed);
                timeStr += sp;
            }
            m_rt->DrawTextW(timeStr.c_str(), static_cast<UINT32>(timeStr.size()), m_fontSmall,
                            D2D1::RectF(barL + 96.0f, top + 38.0f, barL + 310.0f, top + 64.0f), brMuted);

            wchar_t sysInfo[128];
            swprintf_s(sysInfo, L"Vol %d%%%s   |   Bri %d%%   |   [L] Playlist",
                       sysVolume, sysMuted ? L" (Mute)" : L"", sysBrightness);
            m_fontSmall->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
            m_rt->DrawTextW(sysInfo, static_cast<UINT32>(wcslen(sysInfo)), m_fontSmall,
                            D2D1::RectF(barL + 310.0f, top + 38.0f, barR, top + 64.0f), brMuted);
            m_fontSmall->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        }
    }

    // 4. Center-Top OSD Pill (System Volume / Brightness / Speed / Zoom feedback)
    if (m_osdVisible && !m_osdText.empty()) {
        const float pillW = 240.0f;
        const float pillH = (m_osdBarPercent >= 0) ? 54.0f : 38.0f;
        const float px = (W - pillW) * 0.5f;
        const float py = 26.0f;
        m_rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(px, py, px + pillW, py + pillH), 14.0f, 14.0f), brBg);

        m_fontUi->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        m_rt->DrawTextW(m_osdText.c_str(), static_cast<UINT32>(m_osdText.size()), m_fontUi,
                        D2D1::RectF(px + 10.0f, py + 8.0f, px + pillW - 10.0f, py + 32.0f), brText);
        m_fontUi->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);

        if (m_osdBarPercent >= 0) {
            float pct = std::clamp(m_osdBarPercent, 0, 100) / 100.0f;
            float bx1 = px + 22.0f;
            float bx2 = px + pillW - 22.0f;
            float by = py + 36.0f;
            m_rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bx1, by, bx2, by + 6.0f), 3.0f, 3.0f), brTrack);
            m_rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bx1, by, bx1 + (bx2 - bx1) * pct, by + 6.0f), 3.0f, 3.0f), brAccent);
        }
    }

    // 5. Slide-Out Folder Playlist Drawer
    if (m_drawerOpen) {
        const float dl = std::max(0.0f, W - kDrawerWidth);
        m_rt->FillRectangle(D2D1::RectF(dl, 0.0f, W, H), brBg);

        wchar_t header[64];
        swprintf_s(header, L"Folder (%zu items)", playlist.size());
        m_rt->DrawTextW(header, static_cast<UINT32>(wcslen(header)), m_fontUi,
                        D2D1::RectF(dl + 16.0f, 14.0f, W - 12.0f, 40.0f), brText);

        int maxVisible = std::max(1, static_cast<int>((H - 54.0f) / kDrawerItemH));
        int startIdx = std::clamp(m_drawerScroll, 0, std::max(0, static_cast<int>(playlist.size()) - maxVisible));

        for (int i = 0; i < maxVisible && (startIdx + i) < static_cast<int>(playlist.size()); ++i) {
            int idx = startIdx + i;
            float iy = 48.0f + i * kDrawerItemH;
            if (idx == currentIndex) {
                m_rt->FillRoundedRectangle(
                    D2D1::RoundedRect(D2D1::RectF(dl + 8.0f, iy + 2.0f, W - 8.0f, iy + kDrawerItemH - 2.0f), 6.0f, 6.0f),
                    brTrack);
            }
            const auto& name = playlist[idx].fileName;
            m_rt->DrawTextW(name.c_str(), static_cast<UINT32>(name.size()), m_fontSmall,
                            D2D1::RectF(dl + 16.0f, iy + 8.0f, W - 14.0f, iy + kDrawerItemH - 4.0f),
                            idx == currentIndex ? brAccent : brText);
        }
    }

    m_rt->EndDraw();

    if (brTrack)  brTrack->Release();
    if (brMuted)  brMuted->Release();
    if (brText)   brText->Release();
    if (brAccent) brAccent->Release();
    if (brBg)     brBg->Release();

    // Commit per-pixel alpha bitmap to layered overlay window
    POINT ptSrc{ 0, 0 };
    RECT wr{};
    GetWindowRect(m_overlayHwnd, &wr);
    POINT ptDst{ wr.left, wr.top };
    SIZE sz{ m_width, m_height };
    BLENDFUNCTION bf{};
    bf.BlendOp = AC_SRC_OVER;
    bf.SourceConstantAlpha = 255;
    bf.AlphaFormat = AC_SRC_ALPHA;

    HDC screenDC = GetDC(nullptr);
    UpdateLayeredWindow(m_overlayHwnd, screenDC, &ptDst, &sz, m_memDC, &ptSrc, 0, &bf, ULW_ALPHA);
    ReleaseDC(nullptr, screenDC);
}

OverlayHitResult OverlayUI::HitTest(int x, int y, const PlaybackState& state, const std::vector<FolderEntry>& playlist) const {
    OverlayHitResult res;
    const float fx = static_cast<float>(x);
    const float fy = static_cast<float>(y);
    const float W = static_cast<float>(m_width);
    const float H = static_cast<float>(m_height);

    if (m_drawerOpen && fx >= (W - kDrawerWidth)) {
        if (fy >= 48.0f) {
            int maxVisible = std::max(1, static_cast<int>((H - 54.0f) / kDrawerItemH));
            int startIdx = std::clamp(m_drawerScroll, 0, std::max(0, static_cast<int>(playlist.size()) - maxVisible));
            int row = static_cast<int>((fy - 48.0f) / kDrawerItemH);
            int idx = startIdx + row;
            if (idx >= 0 && idx < static_cast<int>(playlist.size())) {
                res.zone = OverlayHitResult::Zone::DrawerItem;
                res.drawerIndex = idx;
            }
        }
        return res;
    }

    if (m_hudVisible && state.kind != MediaKind::None && state.kind != MediaKind::Image) {
        const float top = H - kHudBarHeight - 16.0f;
        const float left = 20.0f;
        const float right = m_drawerOpen ? std::max(left + 200.0f, W - kDrawerWidth - 20.0f) : (W - 20.0f);
        const float barL = left + 18.0f;
        const float barR = right - 18.0f;

        if (fx >= barL && fx <= barR && fy >= top + 6.0f && fy <= top + 34.0f) {
            res.zone = OverlayHitResult::Zone::SeekBar;
            res.seekRatio = std::clamp((fx - barL) / std::max(1.0f, barR - barL), 0.0f, 1.0f);
            return res;
        }
        if (fx >= barL && fx <= barL + 90.0f && fy >= top + 34.0f && fy <= H - 16.0f) {
            res.zone = OverlayHitResult::Zone::PlayPauseBtn;
            return res;
        }
        if (fx >= barR - 110.0f && fx <= barR && fy >= top + 34.0f && fy <= H - 16.0f) {
            res.zone = OverlayHitResult::Zone::PlaylistBtn;
            return res;
        }
    }

    return res;
}