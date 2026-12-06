#include "mpv_engine.h"
#include <clocale>
#include <cmath>
#include <algorithm>

MpvEngine::~MpvEngine() {
    Shutdown();
}

void MpvEngine::WakeupCallback(void* ctx) {
    auto* self = static_cast<MpvEngine*>(ctx);
    if (self && self->m_notifyHwnd) {
        PostMessageW(self->m_notifyHwnd, WM_APP_MPV_WAKEUP, 0, 0);
    }
}

bool MpvEngine::Initialize(HWND videoHwnd, HWND notifyHwnd, const std::wstring& configDir) {
    Shutdown();
    m_notifyHwnd = notifyHwnd;

    // Required by libmpv before mpv_create()
    std::setlocale(LC_NUMERIC, "C");

    m_mpv = mpv_create();
    if (!m_mpv) return false;

    int64_t wid = reinterpret_cast<intptr_t>(videoHwnd);
    mpv_set_option(m_mpv, "wid", MPV_FORMAT_INT64, &wid);

    // 100% offline & low-end hardware baseline
    mpv_set_option_string(m_mpv, "config", "yes");
    std::string cfgUtf8 = WideToUtf8(configDir);
    if (!cfgUtf8.empty()) {
        mpv_set_option_string(m_mpv, "config-dir", cfgUtf8.c_str());
        std::string wlUtf8 = WideToUtf8(configDir + L"\\watch_later");
        mpv_set_option_string(m_mpv, "watch-later-directory", wlUtf8.c_str());
    }

    mpv_set_option_string(m_mpv, "profile", "fast");
    mpv_set_option_string(m_mpv, "vo", "gpu-next,gpu");
    mpv_set_option_string(m_mpv, "gpu-api", "d3d11");
    mpv_set_option_string(m_mpv, "hwdec", "auto-safe");
    mpv_set_option_string(m_mpv, "ytdl", "no");
    mpv_set_option_string(m_mpv, "network-timeout", "1");
    mpv_set_option_string(m_mpv, "load-scripts", "no");
    mpv_set_option_string(m_mpv, "osc", "no");
    mpv_set_option_string(m_mpv, "osd-level", "0");
    mpv_set_option_string(m_mpv, "input-default-bindings", "no");
    mpv_set_option_string(m_mpv, "input-vo-keyboard", "no");
    mpv_set_option_string(m_mpv, "keep-open", "yes");
    mpv_set_option_string(m_mpv, "image-display-duration", "inf");
    mpv_set_option_string(m_mpv, "audio-display", "embedded-first");
    mpv_set_option_string(m_mpv, "cover-art-auto", "exact");
    mpv_set_option_string(m_mpv, "volume", "100");
    mpv_set_option_string(m_mpv, "save-position-on-quit", "no");

    if (mpv_initialize(m_mpv) < 0) {
        mpv_terminate_destroy(m_mpv);
        m_mpv = nullptr;
        return false;
    }

    mpv_observe_property(m_mpv, 1, "time-pos", MPV_FORMAT_DOUBLE);
    mpv_observe_property(m_mpv, 2, "duration", MPV_FORMAT_DOUBLE);
    mpv_observe_property(m_mpv, 3, "pause", MPV_FORMAT_FLAG);
    mpv_observe_property(m_mpv, 4, "eof-reached", MPV_FORMAT_FLAG);
    mpv_observe_property(m_mpv, 5, "speed", MPV_FORMAT_DOUBLE);
    mpv_observe_property(m_mpv, 6, "width", MPV_FORMAT_INT64);
    mpv_observe_property(m_mpv, 7, "height", MPV_FORMAT_INT64);

    mpv_set_wakeup_callback(m_mpv, &MpvEngine::WakeupCallback, this);
    return true;
}

void MpvEngine::Shutdown() {
    if (m_mpv) {
        UpdateResumePolicy();
        mpv_set_wakeup_callback(m_mpv, nullptr, nullptr);
        mpv_terminate_destroy(m_mpv);
        m_mpv = nullptr;
    }
}

bool MpvEngine::LoadLocalFile(const std::wstring& path) {
    if (!m_mpv || !IsAllowedLocalPath(path)) return false;

    // Persist previous video's watch-later position if > 60s before switching
    if (m_state.kind == MediaKind::Video && m_state.duration > 60.0 && !m_state.eofReached) {
        const char* writeCmd[] = { "write-watch-later-config", nullptr };
        mpv_command_async(m_mpv, 0, writeCmd);
    }

    m_state = PlaybackState{};
    m_state.filePath = path;
    m_state.kind = ClassifyExtension(path);

    const wchar_t* fname = PathFindFileNameW(path.c_str());
    m_state.title = fname ? fname : path;

    if (m_state.kind == MediaKind::Audio) {
        FindFolderCoverArt(path);
    }

    ResetView();
    ResetSpeed();
    SetPaused(false);

    std::string utf8 = WideToUtf8(path);
    const char* cmd[] = { "loadfile", utf8.c_str(), "replace", nullptr };
    mpv_command_async(m_mpv, 0, cmd);
    return true;
}

void MpvEngine::ProcessEvents(const std::function<void()>& onStateChanged,
                              const std::function<void()>& onFileEnded) {
    if (!m_mpv) return;
    bool changed = false;

    while (true) {
        mpv_event* ev = mpv_wait_event(m_mpv, 0.0);
        if (!ev || ev->event_id == MPV_EVENT_NONE) break;

        switch (ev->event_id) {
        case MPV_EVENT_PROPERTY_CHANGE: {
            auto* prop = static_cast<mpv_event_property*>(ev->data);
            if (!prop || !prop->data) break;

            if (prop->format == MPV_FORMAT_DOUBLE && strcmp(prop->name, "time-pos") == 0) {
                m_state.position = *static_cast<double*>(prop->data);
                changed = true;
            } else if (prop->format == MPV_FORMAT_DOUBLE && strcmp(prop->name, "duration") == 0) {
                m_state.duration = *static_cast<double*>(prop->data);
                UpdateResumePolicy();
                changed = true;
            } else if (prop->format == MPV_FORMAT_FLAG && strcmp(prop->name, "pause") == 0) {
                m_state.paused = (*static_cast<int*>(prop->data) != 0);
                changed = true;
            } else if (prop->format == MPV_FORMAT_FLAG && strcmp(prop->name, "eof-reached") == 0) {
                bool eof = (*static_cast<int*>(prop->data) != 0);
                bool wasEof = m_state.eofReached;
                m_state.eofReached = eof;
                changed = true;
                if (eof && !wasEof && m_state.kind != MediaKind::Image && onFileEnded) {
                    onFileEnded();
                }
            } else if (prop->format == MPV_FORMAT_DOUBLE && strcmp(prop->name, "speed") == 0) {
                m_state.speed = *static_cast<double*>(prop->data);
                changed = true;
            } else if (prop->format == MPV_FORMAT_INT64 && strcmp(prop->name, "width") == 0) {
                m_state.width = *static_cast<int64_t*>(prop->data);
                changed = true;
            } else if (prop->format == MPV_FORMAT_INT64 && strcmp(prop->name, "height") == 0) {
                m_state.height = *static_cast<int64_t*>(prop->data);
                changed = true;
            }
            break;
        }
        case MPV_EVENT_FILE_LOADED:
            UpdateMediaMetadata();
            UpdateResumePolicy();
            changed = true;
            break;
        default:
            break;
        }
    }

    if (changed && onStateChanged) {
        onStateChanged();
    }
}

void MpvEngine::UpdateMediaMetadata() {
    if (!m_mpv) return;

    auto readStr = [this](const char* prop) -> std::wstring {
        char* val = mpv_get_property_string(m_mpv, prop);
        if (!val) return {};
        std::wstring w = Utf8ToWide(val);
        mpv_free(val);
        return w;
    };

    std::wstring metaTitle = readStr("metadata/by-key/title");
    if (!metaTitle.empty()) m_state.title = metaTitle;
    m_state.artist = readStr("metadata/by-key/artist");
    m_state.album  = readStr("metadata/by-key/album");

    // Fallback runtime classification if extension was uncommon
    if (m_state.kind == MediaKind::None) {
        int64_t tracks = 0;
        bool hasVideo = false, hasAudio = false, isAlbumArt = false;
        if (mpv_get_property(m_mpv, "track-list/count", MPV_FORMAT_INT64, &tracks) >= 0) {
            for (int64_t i = 0; i < tracks; ++i) {
                std::string pType = "track-list/" + std::to_string(i) + "/type";
                char* t = mpv_get_property_string(m_mpv, pType.c_str());
                if (t) {
                    if (strcmp(t, "video") == 0) {
                        hasVideo = true;
                        int flag = 0;
                        std::string pArt = "track-list/" + std::to_string(i) + "/albumart";
                        if (mpv_get_property(m_mpv, pArt.c_str(), MPV_FORMAT_FLAG, &flag) >= 0 && flag) {
                            isAlbumArt = true;
                        }
                    } else if (strcmp(t, "audio") == 0) {
                        hasAudio = true;
                    }
                    mpv_free(t);
                }
            }
        }
        if (hasVideo && !isAlbumArt && m_state.duration > 0.0) m_state.kind = MediaKind::Video;
        else if (hasAudio) m_state.kind = MediaKind::Audio;
        else if (hasVideo) m_state.kind = MediaKind::Image;
    }
}

void MpvEngine::FindFolderCoverArt(const std::wstring& audioPath) {
    wchar_t dir[MAX_PATH] = {};
    wcsncpy_s(dir, audioPath.c_str(), _TRUNCATE);
    PathRemoveFileSpecW(dir);

    static const wchar_t* kCoverNames[] = {
        L"cover.jpg", L"cover.png", L"folder.jpg", L"folder.png", L"front.jpg", L"album.jpg"
    };
    for (auto name : kCoverNames) {
        std::wstring candidate = std::wstring(dir) + L"\\" + name;
        if (IsAllowedLocalPath(candidate)) {
            m_state.coverArtPath = candidate;
            return;
        }
    }
}

void MpvEngine::UpdateResumePolicy() {
    if (!m_mpv) return;
    bool shouldSave = (m_state.kind == MediaKind::Video && m_state.duration > 60.0);
    mpv_set_property_string(m_mpv, "save-position-on-quit", shouldSave ? "yes" : "no");
}

void MpvEngine::TogglePause() {
    if (!m_mpv || m_state.kind == MediaKind::Image) return;
    if (m_state.eofReached) {
        SeekAbsolute(0.0);
        SetPaused(false);
        return;
    }
    const char* cmd[] = { "cycle", "pause", nullptr };
    mpv_command_async(m_mpv, 0, cmd);
}

void MpvEngine::SetPaused(bool pause) {
    if (!m_mpv) return;
    int flag = pause ? 1 : 0;
    mpv_set_property_async(m_mpv, 0, "pause", MPV_FORMAT_FLAG, &flag);
}

void MpvEngine::SeekRelative(double seconds, bool exact) {
    if (!m_mpv || m_state.kind == MediaKind::Image) return;
    std::string val = std::to_string(seconds);
    const char* mode = exact ? "relative+exact" : "relative";
    const char* cmd[] = { "seek", val.c_str(), mode, nullptr };
    mpv_command_async(m_mpv, 0, cmd);
}

void MpvEngine::SeekAbsolute(double seconds) {
    if (!m_mpv || m_state.kind == MediaKind::Image) return;
    seconds = std::clamp(seconds, 0.0, std::max(0.0, m_state.duration));
    std::string val = std::to_string(seconds);
    const char* cmd[] = { "seek", val.c_str(), "absolute", nullptr };
    mpv_command_async(m_mpv, 0, cmd);
}

void MpvEngine::FrameStep(bool forward) {
    if (!m_mpv || m_state.kind != MediaKind::Video) return;
    const char* cmd[] = { forward ? "frame-step" : "frame-back-step", nullptr };
    mpv_command_async(m_mpv, 0, cmd);
}

void MpvEngine::AdjustSpeed(double delta) {
    if (!m_mpv || m_state.kind == MediaKind::Image) return;
    double next = std::clamp(std::round((m_state.speed + delta) * 20.0) / 20.0, 0.25, 4.0);
    mpv_set_property_async(m_mpv, 0, "speed", MPV_FORMAT_DOUBLE, &next);
}

void MpvEngine::ResetSpeed() {
    if (!m_mpv) return;
    double one = 1.0;
    mpv_set_property_async(m_mpv, 0, "speed", MPV_FORMAT_DOUBLE, &one);
}

void MpvEngine::CycleAudioTrack() {
    if (!m_mpv) return;
    const char* cmd[] = { "cycle", "audio", nullptr };
    mpv_command_async(m_mpv, 0, cmd);
}

void MpvEngine::CycleSubtitleTrack() {
    if (!m_mpv) return;
    const char* cmd[] = { "cycle", "sub", nullptr };
    mpv_command_async(m_mpv, 0, cmd);
}

bool MpvEngine::AddLocalSubtitle(const std::wstring& subPath) {
    if (!m_mpv || !IsAllowedLocalPath(subPath)) return false;
    std::string utf8 = WideToUtf8(subPath);
    const char* cmd[] = { "sub-add", utf8.c_str(), "select", nullptr };
    mpv_command_async(m_mpv, 0, cmd);
    return true;
}

void MpvEngine::SetZoom(double log2Zoom) {
    if (!m_mpv) return;
    m_state.zoom = std::clamp(log2Zoom, -2.0, 5.0);
    mpv_set_property_async(m_mpv, 0, "video-zoom", MPV_FORMAT_DOUBLE, &m_state.zoom);
}

void MpvEngine::AdjustZoom(double deltaLog2) {
    SetZoom(m_state.zoom + deltaLog2);
}

void MpvEngine::SetPan(double panX, double panY) {
    if (!m_mpv) return;
    m_state.panX = std::clamp(panX, -2.0, 2.0);
    m_state.panY = std::clamp(panY, -2.0, 2.0);
    mpv_set_property_async(m_mpv, 0, "video-pan-x", MPV_FORMAT_DOUBLE, &m_state.panX);
    mpv_set_property_async(m_mpv, 0, "video-pan-y", MPV_FORMAT_DOUBLE, &m_state.panY);
}

void MpvEngine::AdjustPan(double dx, double dy) {
    SetPan(m_state.panX + dx, m_state.panY + dy);
}

void MpvEngine::ResetView() {
    m_state.zoom = 0.0;
    m_state.panX = 0.0;
    m_state.panY = 0.0;
    m_state.rotation = 0;
    if (!m_mpv) return;
    mpv_set_property_async(m_mpv, 0, "video-zoom", MPV_FORMAT_DOUBLE, &m_state.zoom);
    mpv_set_property_async(m_mpv, 0, "video-pan-x", MPV_FORMAT_DOUBLE, &m_state.panX);
    mpv_set_property_async(m_mpv, 0, "video-pan-y", MPV_FORMAT_DOUBLE, &m_state.panY);
    int64_t rot = 0;
    mpv_set_property_async(m_mpv, 0, "video-rotate", MPV_FORMAT_INT64, &rot);
}

void MpvEngine::SetOneToOneZoom(int viewportW, int viewportH) {
    if (!m_mpv || m_state.width <= 0 || m_state.height <= 0 || viewportW <= 0 || viewportH <= 0) return;
    double fitScale = std::min(static_cast<double>(viewportW) / m_state.width,
                               static_cast<double>(viewportH) / m_state.height);
    if (fitScale <= 0.0) return;
    double log2Zoom = std::log2(1.0 / fitScale);
    SetZoom(log2Zoom);
    SetPan(0.0, 0.0);
}

void MpvEngine::Rotate90() {
    if (!m_mpv) return;
    m_state.rotation = (m_state.rotation + 90) % 360;
    int64_t rot = m_state.rotation;
    mpv_set_property_async(m_mpv, 0, "video-rotate", MPV_FORMAT_INT64, &rot);
}

void MpvEngine::SetInternalVolume(int percent) {
    if (!m_mpv) return;
    m_state.internalVolume = std::clamp(percent, 0, 100);
    double v = static_cast<double>(m_state.internalVolume);
    mpv_set_property_async(m_mpv, 0, "volume", MPV_FORMAT_DOUBLE, &v);
}

void MpvEngine::AdjustInternalVolume(int delta) {
    SetInternalVolume(m_state.internalVolume + delta);
}