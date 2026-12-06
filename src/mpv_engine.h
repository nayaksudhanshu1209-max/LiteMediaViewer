#pragma once

#include "common.h"
#include <mpv/client.h>
#include <functional>
#include <string>

struct PlaybackState {
    MediaKind kind = MediaKind::None;
    std::wstring filePath;
    std::wstring title;
    std::wstring artist;
    std::wstring album;
    std::wstring coverArtPath;
    bool paused = false;
    bool eofReached = false;
    double position = 0.0;
    double duration = 0.0;
    double speed = 1.0;
    int64_t width = 0;
    int64_t height = 0;
    double zoom = 0.0;       // log2 scale used by mpv video-zoom
    double panX = 0.0;
    double panY = 0.0;
    int rotation = 0;
    int internalVolume = 100;
};

class MpvEngine {
public:
    MpvEngine() = default;
    ~MpvEngine();

    MpvEngine(const MpvEngine&) = delete;
    MpvEngine& operator=(const MpvEngine&) = delete;

    bool Initialize(HWND videoHwnd, HWND notifyHwnd, const std::wstring& configDir);
    void Shutdown();

    bool LoadLocalFile(const std::wstring& path);
    void ProcessEvents(const std::function<void()>& onStateChanged,
                       const std::function<void()>& onFileEnded);

    // Playback controls
    void TogglePause();
    void SetPaused(bool pause);
    void SeekRelative(double seconds, bool exact = false);
    void SeekAbsolute(double seconds);
    void FrameStep(bool forward);
    void AdjustSpeed(double delta);
    void ResetSpeed();
    void CycleAudioTrack();
    void CycleSubtitleTrack();
    bool AddLocalSubtitle(const std::wstring& subPath);

    // Image / canvas controls
    void SetZoom(double log2Zoom);
    void AdjustZoom(double deltaLog2);
    void SetPan(double panX, double panY);
    void AdjustPan(double dx, double dy);
    void ResetView();
    void SetOneToOneZoom(int viewportW, int viewportH);
    void Rotate90();

    // Fallback internal volume (only used if no system Core Audio endpoint exists)
    void SetInternalVolume(int percent);
    void AdjustInternalVolume(int delta);

    const PlaybackState& State() const { return m_state; }
    bool IsInitialized() const { return m_mpv != nullptr; }

private:
    static void WakeupCallback(void* ctx);
    void UpdateMediaMetadata();
    void FindFolderCoverArt(const std::wstring& audioPath);
    void UpdateResumePolicy();

    mpv_handle* m_mpv = nullptr;
    HWND m_notifyHwnd = nullptr;
    PlaybackState m_state;
};