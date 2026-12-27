export module kivovik.files;

import std;

export namespace kivovik {
enum class FileOperation { list, upload, download };
enum class FileTarget { directory, foreground, drop };
enum class FileState { idle, connecting, running, paused, complete, cancelled, failed };

struct FileDrag {
    std::string id;
    int x = -1, y = -1; // A drag leaving the remote desktop has no remote destination.
    unsigned count = 0;
    std::wstring firstName;
    bool operator==(const FileDrag&) const = default;
};

struct FileRequest {
    FileOperation operation = FileOperation::list;
    // Absolute path on the host. An empty path lists drives unless the initial desktop was requested.
    std::wstring remoteDirectory;
    std::wstring localDirectory;
    // Upload sources are absolute local paths. Downloads name children of remoteDirectory.
    std::vector<std::wstring> names;
    unsigned limitMbps = 0; // Zero leaves the file channel uncapped.
    bool openDesktop = false;
    bool includeLocations = false;
    FileTarget target = FileTarget::directory;
    int dropX = -1, dropY = -1; // Primary display, normalized to 0..65535.
    std::uint64_t clipboardRevision = 0; // Paste uses the host's current clipboard selection.
    std::string dragId;
    unsigned dragCount = 0;
};

struct FileEntry {
    std::wstring name;
    bool directory = false;
    std::uint64_t size = 0;
};

struct FileListing {
    std::wstring path;
    std::vector<FileEntry> entries;
    std::vector<std::wstring> drives;
    std::wstring desktop, home, downloads, documents, pictures;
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
    std::shared_ptr<const FileListing> listing;
    bool busy() const { return state == FileState::connecting || state == FileState::running || state == FileState::paused; }
};
}
