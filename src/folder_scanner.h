#pragma once

#include "common.h"
#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct FolderEntry {
    std::wstring fullPath;
    std::wstring fileName;
    MediaKind kind = MediaKind::None;
};

class FolderScanner {
public:
    FolderScanner() = default;
    ~FolderScanner();

    void ScanAsync(const std::wstring& activeFilePath, HWND notifyHwnd);
    void Cancel();

    std::vector<FolderEntry> SnapshotEntries() const;
    int FindIndexByPath(const std::wstring& path) const;

private:
    std::thread m_worker;
    std::atomic<uint64_t> m_generation{ 0 };
    mutable std::mutex m_mtx;
    std::vector<FolderEntry> m_entries;
    std::wstring m_scannedDir;
};