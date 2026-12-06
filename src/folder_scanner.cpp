#include "folder_scanner.h"
#include <algorithm>

FolderScanner::~FolderScanner() {
    Cancel();
}

void FolderScanner::Cancel() {
    ++m_generation;
    if (m_worker.joinable()) {
        m_worker.join();
    }
}

void FolderScanner::ScanAsync(const std::wstring& activeFilePath, HWND notifyHwnd) {
    wchar_t dirBuf[MAX_PATH] = {};
    wcsncpy_s(dirBuf, activeFilePath.c_str(), _TRUNCATE);
    PathRemoveFileSpecW(dirBuf);
    std::wstring targetDir = dirBuf;
    if (targetDir.empty()) return;

    {
        std::lock_guard<std::mutex> lk(m_mtx);
        if (_wcsicmp(m_scannedDir.c_str(), targetDir.c_str()) == 0 && !m_entries.empty()) {
            PostMessageW(notifyHwnd, WM_APP_FOLDER_SCANNED, 0, 0);
            return;
        }
    }

    Cancel();
    uint64_t gen = ++m_generation;

    m_worker = std::thread([this, targetDir, notifyHwnd, gen]() {
        std::vector<FolderEntry> found;
        std::wstring pattern = targetDir + L"\\*";

        WIN32_FIND_DATAW ffd{};
        HANDLE hFind = FindFirstFileExW(
            pattern.c_str(),
            FindExInfoBasic,
            &ffd,
            FindExSearchNameMatch,
            nullptr,
            FIND_FIRST_EX_LARGE_FETCH);

        if (hFind != INVALID_HANDLE_VALUE) {
            do {
                if (m_generation.load() != gen) break;
                if (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;

                std::wstring name = ffd.cFileName;
                MediaKind kind = ClassifyExtension(name);
                if (kind != MediaKind::None) {
                    found.push_back(FolderEntry{
                        targetDir + L"\\" + name,
                        std::move(name),
                        kind
                    });
                }
            } while (FindNextFileW(hFind, &ffd));
            FindClose(hFind);
        }

        if (m_generation.load() != gen) return;

        std::sort(found.begin(), found.end(), [](const FolderEntry& a, const FolderEntry& b) {
            return StrCmpLogicalW(a.fileName.c_str(), b.fileName.c_str()) < 0;
        });

        {
            std::lock_guard<std::mutex> lk(m_mtx);
            m_scannedDir = targetDir;
            m_entries = std::move(found);
        }

        if (notifyHwnd) {
            PostMessageW(notifyHwnd, WM_APP_FOLDER_SCANNED, 0, 0);
        }
    });
}

std::vector<FolderEntry> FolderScanner::SnapshotEntries() const {
    std::lock_guard<std::mutex> lk(m_mtx);
    return m_entries;
}

int FolderScanner::FindIndexByPath(const std::wstring& path) const {
    std::lock_guard<std::mutex> lk(m_mtx);
    for (size_t i = 0; i < m_entries.size(); ++i) {
        if (_wcsicmp(m_entries[i].fullPath.c_str(), path.c_str()) == 0) {
            return static_cast<int>(i);
        }
    }
    return -1;
}