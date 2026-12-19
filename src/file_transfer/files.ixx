export module kivovik.files;

import std;

export namespace kivovik {
enum class FileOperation { list, upload, download };
enum class FileState { idle, connecting, running, paused, complete, cancelled, failed };

struct FileRequest {
    FileOperation operation = FileOperation::list;
    // Absolute path on the host. An empty path lists drives unless the initial desktop was requested.
    std::wstring remoteDirectory;
    std::wstring localDirectory;
    // Upload sources are absolute local paths. Downloads name children of remoteDirectory.
    std::vector<std::wstring> names;
    unsigned limitMbps = 8;
    bool openDesktop = false;
};

struct FileEntry {
    std::wstring name;
    bool directory = false;
    std::uint64_t size = 0;
};

struct FileProgress {
    FileState state = FileState::idle;
    FileOperation operation = FileOperation::list;
    std::wstring name;
    std::wstring error;
    std::uint64_t done = 0, total = 0;
    unsigned bytesPerSecond = 0;
    unsigned retained = 0;
    bool retainedKnown = false;
    std::wstring remoteDirectory;
    std::shared_ptr<const std::vector<FileEntry>> entries;
    bool busy() const { return state == FileState::connecting || state == FileState::running || state == FileState::paused; }
};
}
