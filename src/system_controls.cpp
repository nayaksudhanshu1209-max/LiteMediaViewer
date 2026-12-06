#include "system_controls.h"
#include "common.h"

#include <comdef.h>
#include <wbemidl.h>
#include <physicalmonitorenumerationapi.h>
#include <highlevelmonitorconfigurationapi.h>
#include <algorithm>
#include <cmath>

SystemControls::~SystemControls() {
    Shutdown();
}

void SystemControls::Initialize(HWND notifyHwnd) {
    m_notifyHwnd = notifyHwnd;
    InitAudioEndpoint();

    m_stopWorker = false;
    m_brightnessThread = std::thread(&SystemControls::BrightnessWorkerLoop, this);
}

void SystemControls::Shutdown() {
    if (m_brightnessThread.joinable()) {
        {
            std::lock_guard<std::mutex> lk(m_brightnessMtx);
            m_stopWorker = true;
        }
        m_brightnessCv.notify_all();
        m_brightnessThread.join();
    }
    ReleaseAudioEndpoint();
}

bool SystemControls::InitAudioEndpoint() {
    ReleaseAudioEndpoint();

    HRESULT hr = CoCreateInstance(
        __uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
        __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&m_deviceEnum));
    if (FAILED(hr) || !m_deviceEnum) return false;

    hr = m_deviceEnum->GetDefaultAudioEndpoint(eRender, eMultimedia, &m_defaultDevice);
    if (FAILED(hr) || !m_defaultDevice) {
        ReleaseAudioEndpoint();
        return false;
    }

    hr = m_defaultDevice->Activate(
        __uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr,
        reinterpret_cast<void**>(&m_endpointVolume));
    if (FAILED(hr) || !m_endpointVolume) {
        ReleaseAudioEndpoint();
        return false;
    }
    return true;
}

void SystemControls::ReleaseAudioEndpoint() {
    if (m_endpointVolume) { m_endpointVolume->Release(); m_endpointVolume = nullptr; }
    if (m_defaultDevice)  { m_defaultDevice->Release();  m_defaultDevice  = nullptr; }
    if (m_deviceEnum)     { m_deviceEnum->Release();     m_deviceEnum     = nullptr; }
}

bool SystemControls::GetVolume(int& outPercent, bool& outMuted) {
    if (!m_endpointVolume && !InitAudioEndpoint()) return false;

    float scalar = 0.0f;
    BOOL muted = FALSE;
    HRESULT hr1 = m_endpointVolume->GetMasterVolumeLevelScalar(&scalar);
    HRESULT hr2 = m_endpointVolume->GetMute(&muted);
    if (FAILED(hr1) || FAILED(hr2)) {
        // Re-acquire in case default audio device changed
        if (!InitAudioEndpoint()) return false;
        hr1 = m_endpointVolume->GetMasterVolumeLevelScalar(&scalar);
        hr2 = m_endpointVolume->GetMute(&muted);
        if (FAILED(hr1) || FAILED(hr2)) return false;
    }
    outPercent = std::clamp(static_cast<int>(std::lround(scalar * 100.0f)), 0, 100);
    outMuted = (muted != FALSE);
    return true;
}

bool SystemControls::SetVolume(int percent) {
    if (!m_endpointVolume && !InitAudioEndpoint()) return false;
    int clamped = std::clamp(percent, 0, 100);
    float scalar = static_cast<float>(clamped) / 100.0f;
    HRESULT hr = m_endpointVolume->SetMasterVolumeLevelScalar(scalar, nullptr);
    if (FAILED(hr)) {
        if (!InitAudioEndpoint()) return false;
        hr = m_endpointVolume->SetMasterVolumeLevelScalar(scalar, nullptr);
    }
    if (SUCCEEDED(hr) && clamped > 0) {
        m_endpointVolume->SetMute(FALSE, nullptr);
    }
    return SUCCEEDED(hr);
}

bool SystemControls::AdjustVolume(int deltaPercent, int& outPercent, bool& outMuted) {
    int cur = 0;
    bool muted = false;
    if (!GetVolume(cur, muted)) return false;
    int next = std::clamp(cur + deltaPercent, 0, 100);
    if (!SetVolume(next)) return false;
    outPercent = next;
    outMuted = (next == 0) ? muted : false;
    return true;
}

bool SystemControls::ToggleMute(int& outPercent, bool& outMuted) {
    int cur = 0;
    bool muted = false;
    if (!GetVolume(cur, muted)) return false;
    BOOL nextMute = muted ? FALSE : TRUE;
    if (FAILED(m_endpointVolume->SetMute(nextMute, nullptr))) return false;
    outPercent = cur;
    outMuted = !muted;
    return true;
}

bool SystemControls::AdjustBrightness(int deltaPercent, int& outPercent) {
    if (!m_brightnessAvailable.load()) return false;
    int next = std::clamp(m_currentBrightness.load() + deltaPercent, 0, 100);
    return SetBrightness(next, outPercent);
}

bool SystemControls::SetBrightness(int percent, int& outPercent) {
    if (!m_brightnessAvailable.load()) return false;
    int clamped = std::clamp(percent, 0, 100);
    m_currentBrightness.store(clamped);
    outPercent = clamped;
    {
        std::lock_guard<std::mutex> lk(m_brightnessMtx);
        m_pendingTarget = clamped;
        m_hasPendingTarget = true;
    }
    m_brightnessCv.notify_one();
    return true;
}

void SystemControls::BrightnessWorkerLoop() {
    HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    int initial = 50;
    if (ProbeWmiBrightness(initial)) {
        m_useWmi.store(true);
        m_currentBrightness.store(initial);
        m_brightnessAvailable.store(true);
    } else if (ProbeDdcciBrightness(initial)) {
        m_useDdcci.store(true);
        m_currentBrightness.store(initial);
        m_brightnessAvailable.store(true);
    }

    if (m_notifyHwnd) {
        PostMessageW(m_notifyHwnd, WM_APP_BRIGHTNESS_READY, m_brightnessAvailable.load() ? 1 : 0, m_currentBrightness.load());
    }

    while (true) {
        int target = 50;
        {
            std::unique_lock<std::mutex> lk(m_brightnessMtx);
            m_brightnessCv.wait(lk, [this]() { return m_stopWorker || m_hasPendingTarget; });
            if (m_stopWorker) break;
            target = m_pendingTarget;
            m_hasPendingTarget = false;
        }

        if (m_useWmi.load()) {
            ApplyWmiBrightness(target);
        } else if (m_useDdcci.load()) {
            ApplyDdcciBrightness(target);
        }
    }

    if (SUCCEEDED(comHr)) {
        CoUninitialize();
    }
}

bool SystemControls::ProbeWmiBrightness(int& outPercent) {
    IWbemLocator* pLoc = nullptr;
    IWbemServices* pSvc = nullptr;
    IEnumWbemClassObject* pEnum = nullptr;
    bool ok = false;

    HRESULT hr = CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_IWbemLocator, reinterpret_cast<void**>(&pLoc));
    if (SUCCEEDED(hr) && pLoc) {
        BSTR ns = SysAllocString(L"ROOT\\WMI");
        hr = pLoc->ConnectServer(ns, nullptr, nullptr, nullptr, 0, nullptr, nullptr, &pSvc);
        SysFreeString(ns);

        if (SUCCEEDED(hr) && pSvc) {
            CoSetProxyBlanket(pSvc, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr,
                              RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE);
            BSTR wql = SysAllocString(L"WQL");
            BSTR query = SysAllocString(L"SELECT CurrentBrightness FROM WmiMonitorBrightness");
            hr = pSvc->ExecQuery(wql, query, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, nullptr, &pEnum);
            SysFreeString(wql);
            SysFreeString(query);

            if (SUCCEEDED(hr) && pEnum) {
                IWbemClassObject* pObj = nullptr;
                ULONG ret = 0;
                if (SUCCEEDED(pEnum->Next(2000, 1, &pObj, &ret)) && ret == 1 && pObj) {
                    VARIANT vt;
                    VariantInit(&vt);
                    if (SUCCEEDED(pObj->Get(L"CurrentBrightness", 0, &vt, nullptr, nullptr))) {
                        if (vt.vt == VT_UI1)      { outPercent = vt.bVal; ok = true; }
                        else if (vt.vt == VT_I4)  { outPercent = vt.lVal; ok = true; }
                        else if (vt.vt == VT_UI4) { outPercent = static_cast<int>(vt.ulVal); ok = true; }
                    }
                    VariantClear(&vt);
                    pObj->Release();
                }
                pEnum->Release();
            }
            pSvc->Release();
        }
        pLoc->Release();
    }
    return ok;
}

bool SystemControls::ApplyWmiBrightness(int percent) {
    IWbemLocator* pLoc = nullptr;
    IWbemServices* pSvc = nullptr;
    IEnumWbemClassObject* pEnum = nullptr;
    bool ok = false;

    HRESULT hr = CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_IWbemLocator, reinterpret_cast<void**>(&pLoc));
    if (SUCCEEDED(hr) && pLoc) {
        BSTR ns = SysAllocString(L"ROOT\\WMI");
        hr = pLoc->ConnectServer(ns, nullptr, nullptr, nullptr, 0, nullptr, nullptr, &pSvc);
        SysFreeString(ns);

        if (SUCCEEDED(hr) && pSvc) {
            CoSetProxyBlanket(pSvc, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr,
                              RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE);

            IWbemClassObject* pClass = nullptr;
            BSTR clsName = SysAllocString(L"WmiMonitorBrightnessMethods");
            hr = pSvc->GetObject(clsName, 0, nullptr, &pClass, nullptr);
            SysFreeString(clsName);

            IWbemClassObject* pInDef = nullptr;
            if (SUCCEEDED(hr) && pClass) {
                pClass->GetMethod(L"WmiSetBrightness", 0, &pInDef, nullptr);
            }

            BSTR wql = SysAllocString(L"WQL");
            BSTR query = SysAllocString(L"SELECT * FROM WmiMonitorBrightnessMethods");
            hr = pSvc->ExecQuery(wql, query, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, nullptr, &pEnum);
            SysFreeString(wql);
            SysFreeString(query);

            if (SUCCEEDED(hr) && pEnum && pInDef) {
                IWbemClassObject* pInst = nullptr;
                ULONG ret = 0;
                while (SUCCEEDED(pEnum->Next(2000, 1, &pInst, &ret)) && ret == 1 && pInst) {
                    VARIANT vtPath;
                    VariantInit(&vtPath);
                    if (SUCCEEDED(pInst->Get(L"__RELPATH", 0, &vtPath, nullptr, nullptr)) && vtPath.vt == VT_BSTR) {
                        IWbemClassObject* pInInst = nullptr;
                        if (SUCCEEDED(pInDef->SpawnInstance(0, &pInInst)) && pInInst) {
                            VARIANT vTimeout;
                            VariantInit(&vTimeout);
                            vTimeout.vt = VT_I4;
                            vTimeout.lVal = 1;
                            pInInst->Put(L"Timeout", 0, &vTimeout, 0);

                            VARIANT vBright;
                            VariantInit(&vBright);
                            vBright.vt = VT_UI1;
                            vBright.bVal = static_cast<BYTE>(std::clamp(percent, 0, 100));
                            pInInst->Put(L"Brightness", 0, &vBright, 0);

                            BSTR methodName = SysAllocString(L"WmiSetBrightness");
                            if (SUCCEEDED(pSvc->ExecMethod(vtPath.bstrVal, methodName, 0, nullptr, pInInst, nullptr, nullptr))) {
                                ok = true;
                            }
                            SysFreeString(methodName);
                            pInInst->Release();
                        }
                    }
                    VariantClear(&vtPath);
                    pInst->Release();
                }
            }

            if (pEnum)  pEnum->Release();
            if (pInDef) pInDef->Release();
            if (pClass) pClass->Release();
            pSvc->Release();
        }
        pLoc->Release();
    }
    return ok;
}

namespace {
struct DdcciContext {
    bool setMode = false;
    int  targetPercent = 50;
    int  readPercent = 50;
    bool anySuccess = false;
};

BOOL CALLBACK DdcciMonitorEnumProc(HMONITOR hMon, HDC, LPRECT, LPARAM lParam) {
    auto* ctx = reinterpret_cast<DdcciContext*>(lParam);
    DWORD count = 0;
    if (!GetNumberOfPhysicalMonitorsFromHMONITOR(hMon, &count) || count == 0) {
        return TRUE;
    }

    std::vector<PHYSICAL_MONITOR> monitors(count);
    if (!GetPhysicalMonitorsFromHMONITOR(hMon, count, monitors.data())) {
        return TRUE;
    }

    for (DWORD i = 0; i < count; ++i) {
        DWORD minB = 0, curB = 0, maxB = 100;
        if (GetMonitorBrightness(monitors[i].hPhysicalMonitor, &minB, &curB, &maxB) && maxB > minB) {
            if (!ctx->setMode) {
                ctx->readPercent = static_cast<int>(std::lround(100.0 * (curB - minB) / static_cast<double>(maxB - minB)));
                ctx->anySuccess = true;
            } else {
                DWORD desired = minB + static_cast<DWORD>(std::lround((ctx->targetPercent / 100.0) * (maxB - minB)));
                if (SetMonitorBrightness(monitors[i].hPhysicalMonitor, desired)) {
                    ctx->anySuccess = true;
                }
            }
        }
    }

    DestroyPhysicalMonitors(count, monitors.data());
    return TRUE;
}
} // namespace

bool SystemControls::ProbeDdcciBrightness(int& outPercent) {
    DdcciContext ctx;
    ctx.setMode = false;
    EnumDisplayMonitors(nullptr, nullptr, DdcciMonitorEnumProc, reinterpret_cast<LPARAM>(&ctx));
    if (ctx.anySuccess) {
        outPercent = std::clamp(ctx.readPercent, 0, 100);
        return true;
    }
    return false;
}

bool SystemControls::ApplyDdcciBrightness(int percent) {
    DdcciContext ctx;
    ctx.setMode = true;
    ctx.targetPercent = std::clamp(percent, 0, 100);
    EnumDisplayMonitors(nullptr, nullptr, DdcciMonitorEnumProc, reinterpret_cast<LPARAM>(&ctx));
    return ctx.anySuccess;
}