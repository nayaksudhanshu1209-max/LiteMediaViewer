#pragma once

#include <windows.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

class SystemControls {
public:
    SystemControls() = default;
    ~SystemControls();

    SystemControls(const SystemControls&) = delete;
    SystemControls& operator=(const SystemControls&) = delete;

    // Initializes Core Audio endpoint on calling thread; spawns background thread for WMI + DDC/CI brightness.
    void Initialize(HWND notifyHwnd);
    void Shutdown();

    // System Master Volume (0..100). Returns false if no system endpoint is available.
    bool HasSystemAudio() const { return m_endpointVolume != nullptr; }
    bool GetVolume(int& outPercent, bool& outMuted);
    bool SetVolume(int percent);
    bool AdjustVolume(int deltaPercent, int& outPercent, bool& outMuted);
    bool ToggleMute(int& outPercent, bool& outMuted);

    // System Display Brightness (0..100) via WMI (internal panel) or DDC/CI (external monitors).
    bool HasBrightnessControl() const { return m_brightnessAvailable.load(); }
    int  GetCachedBrightness() const { return m_currentBrightness.load(); }
    // Non-blocking: updates cached target immediately and signals background worker to apply.
    bool AdjustBrightness(int deltaPercent, int& outPercent);
    bool SetBrightness(int percent, int& outPercent);

private:
    bool InitAudioEndpoint();
    void ReleaseAudioEndpoint();

    void BrightnessWorkerLoop();
    bool ProbeWmiBrightness(int& outPercent);
    bool ApplyWmiBrightness(int percent);
    bool ProbeDdcciBrightness(int& outPercent);
    bool ApplyDdcciBrightness(int percent);

    HWND m_notifyHwnd = nullptr;

    // Core Audio (accessed on UI thread)
    IMMDeviceEnumerator*  m_deviceEnum     = nullptr;
    IMMDevice*            m_defaultDevice  = nullptr;
    IAudioEndpointVolume* m_endpointVolume = nullptr;

    // Brightness worker state
    std::thread             m_brightnessThread;
    std::mutex              m_brightnessMtx;
    std::condition_variable m_brightnessCv;
    bool                    m_stopWorker = false;
    bool                    m_hasPendingTarget = false;
    int                     m_pendingTarget = 50;

    std::atomic<bool> m_brightnessAvailable{ false };
    std::atomic<bool> m_useWmi{ false };
    std::atomic<bool> m_useDdcci{ false };
    std::atomic<int>  m_currentBrightness{ 50 };
};