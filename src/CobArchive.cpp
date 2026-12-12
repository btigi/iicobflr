#include "CobArchive.h"

#include <algorithm>
#include <utility>

namespace cob {
namespace {

constexpr std::uint64_t kMaxArchiveBytes = 0x7fffffff;

HRESULT FailWin()
{
    DWORD err = GetLastError();
    if (err == 0) {
        err = ERROR_GEN_FAILURE;
    }
    return HRESULT_FROM_WIN32(err);
}

HRESULT ReadExact(HANDLE file, void* dest, DWORD size)
{
    auto* out = static_cast<std::uint8_t*>(dest);
    DWORD left = size;
    while (left != 0) {
        DWORD got = 0;
        if (!ReadFile(file, out, left, &got, nullptr)) {
            return FailWin();
        }
        if (got == 0) {
            return HRESULT_FROM_WIN32(ERROR_HANDLE_EOF);
        }
        out += got;
        left -= got;
    }
    return S_OK;
}

HRESULT WriteExact(HANDLE file, const void* src, DWORD size)
{
    auto* in = static_cast<const std::uint8_t*>(src);
    DWORD left = size;
    while (left != 0) {
        DWORD wrote = 0;
        if (!WriteFile(file, in, left, &wrote, nullptr) || wrote == 0) {
            return FailWin();
        }
        in += wrote;
        left -= wrote;
    }
    return S_OK;
}

HRESULT CopyRange(HANDLE src, std::uint64_t offset, std::uint64_t size, HANDLE dest)
{
    LARGE_INTEGER pos{};
    pos.QuadPart = static_cast<LONGLONG>(offset);
    if (!SetFilePointerEx(src, pos, nullptr, FILE_BEGIN)) {
        return FailWin();
    }

    std::uint8_t buffer[64 * 1024];
    std::uint64_t left = size;
    while (left != 0) {
        DWORD chunk = static_cast<DWORD>(std::min<std::uint64_t>(left, sizeof(buffer)));
        DWORD got = 0;
        if (!ReadFile(src, buffer, chunk, &got, nullptr) || got != chunk) {
            return HRESULT_FROM_WIN32(ERROR_READ_FAULT);
        }
        HRESULT hr = WriteExact(dest, buffer, got);
        if (FAILED(hr)) {
            return hr;
        }
        left -= got;
    }
    return S_OK;
}

HRESULT CopyFileTo(const std::wstring& path, HANDLE dest, std::uint64_t& sizeOut)
{
    HANDLE src = CreateFileW(path.c_str(), GENERIC_READ,
                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (src == INVALID_HANDLE_VALUE) {
        return FailWin();
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(src, &size) || size.QuadPart < 0) {
        CloseHandle(src);
        return E_FAIL;
    }
    sizeOut = static_cast<std::uint64_t>(size.QuadPart);
    HRESULT hr = CopyRange(src, 0, sizeOut, dest);
    CloseHandle(src);
    return hr;
}

std::uint64_t Fnv1a(const std::wstring& text)
{
    std::uint64_t hash = 14695981039346656037ull;
    for (wchar_t ch : text) {
        if (ch >= L'A' && ch <= L'Z') {
            ch = static_cast<wchar_t>(ch - L'A' + L'a');
        }
        hash ^= static_cast<std::uint64_t>(ch);
        hash *= 1099511628211ull;
    }
    return hash;
}

std::wstring MutexName(const std::wstring& path)
{
    wchar_t hex[17] = {};
    swprintf_s(hex, L"%016llx", static_cast<unsigned long long>(Fnv1a(path)));
    return std::wstring(L"Local\\CobFldr_") + hex;
}

class ArchiveLock {
public:
    explicit ArchiveLock(const std::wstring& path)
    {
        handle_ = CreateMutexW(nullptr, FALSE, MutexName(path).c_str());
        if (handle_ != nullptr) {
            WaitForSingleObject(handle_, INFINITE);
            held_ = true;
        }
    }

    ~ArchiveLock()
    {
        if (handle_ != nullptr) {
            if (held_) {
                ReleaseMutex(handle_);
            }
            CloseHandle(handle_);
        }
    }

    bool held() const { return held_; }

private:
    HANDLE handle_ = nullptr;
    bool held_ = false;
};

struct StoredPath {
    bool leading = false;
    std::vector<std::string> segments;
};

StoredPath SplitStored(std::string_view stored)
{
    StoredPath path;
    path.leading = !stored.empty() && (stored[0] == '\\' || stored[0] == '/');
    std::string current;
    for (char ch : stored) {
        if (ch == '\\' || ch == '/') {
            if (!current.empty()) {
                path.segments.push_back(std::move(current));
                current.clear();
            }
        } else {
            current.push_back(ch);
        }
    }
    if (!current.empty()) {
        path.segments.push_back(std::move(current));
    }
    return path;
}

std::string JoinStored(const StoredPath& path)
{
    std::string out;
    if (path.leading) {
        out.push_back('\\');
    }
    for (std::size_t i = 0; i < path.segments.size(); ++i) {
        if (i != 0) {
            out.push_back('\\');
        }
        out += path.segments[i];
    }
    return out;
}

std::wstring DisplaySegment(const std::string& stored, int segmentIndex)
{
    StoredPath path = SplitStored(stored);
    if (segmentIndex < 0 || segmentIndex >= static_cast<int>(path.segments.size())) {
        return L"";
    }
    return WidenLatin1(path.segments[static_cast<std::size_t>(segmentIndex)]);
}

bool ValidLeafBytes(const std::string& leaf)
{
    if (leaf.empty() || leaf == "." || leaf == "..") {
        return false;
    }
    for (unsigned char ch : leaf) {
        if (ch < 0x20) {
            return false;
        }
        switch (ch) {
        case '\\':
        case '/':
        case ':':
        case '*':
        case '?':
        case '"':
        case '<':
        case '>':
        case '|':
            return false;
        default:
            break;
        }
    }
    return true;
}

bool InTree(const std::string& key, const std::string& prefix, bool asDirectory)
{
    if (!asDirectory) {
        return key == prefix;
    }
    return key == prefix || key.starts_with(prefix + "\\");
}

HRESULT EnsureDirectory(const std::wstring& dir)
{
    if (dir.empty() || dir == L"\\" || (dir.size() == 2 && dir[1] == L':')) {
        return S_OK;
    }
    if (CreateDirectoryW(dir.c_str(), nullptr)) {
        return S_OK;
    }
    DWORD err = GetLastError();
    if (err == ERROR_ALREADY_EXISTS) {
        return S_OK;
    }
    if (err != ERROR_PATH_NOT_FOUND) {
        return HRESULT_FROM_WIN32(err);
    }
    std::size_t slash = dir.find_last_of(L"\\/");
    if (slash == std::wstring::npos) {
        return HRESULT_FROM_WIN32(err);
    }
    HRESULT hr = EnsureDirectory(dir.substr(0, slash));
    if (FAILED(hr)) {
        return hr;
    }
    if (!CreateDirectoryW(dir.c_str(), nullptr)) {
        err = GetLastError();
        if (err != ERROR_ALREADY_EXISTS) {
            return HRESULT_FROM_WIN32(err);
        }
    }
    return S_OK;
}

std::wstring ParentDir(const std::wstring& path)
{
    std::size_t slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) {
        return L".";
    }
    if (slash == 0) {
        return L"\\";
    }
    return path.substr(0, slash);
}

} // namespace

std::string NormalizeKey(std::string_view stored)
{
    std::size_t i = 0;
    while (i < stored.size() && (stored[i] == '\\' || stored[i] == '/')) {
        ++i;
    }
    std::string out;
    bool prevSep = false;
    for (; i < stored.size(); ++i) {
        unsigned char ch = static_cast<unsigned char>(stored[i]);
        if (ch == '\\' || ch == '/') {
            if (!prevSep && !out.empty()) {
                out.push_back('\\');
            }
            prevSep = true;
            continue;
        }
        prevSep = false;
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<unsigned char>(ch - 'A' + 'a');
        }
        out.push_back(static_cast<char>(ch));
    }
    while (!out.empty() && out.back() == '\\') {
        out.pop_back();
    }
    return out;
}

std::wstring WidenLatin1(std::string_view bytes)
{
    std::wstring out;
    out.reserve(bytes.size());
    for (unsigned char ch : bytes) {
        out.push_back(static_cast<wchar_t>(ch));
    }
    return out;
}

bool NarrowLatin1(std::wstring_view text, std::string& bytes)
{
    bytes.clear();
    bytes.reserve(text.size());
    for (wchar_t ch : text) {
        if (ch > 0xff) {
            bytes.clear();
            return false;
        }
        bytes.push_back(static_cast<char>(static_cast<unsigned char>(ch)));
    }
    return true;
}

int PrefixDepth(std::string_view key)
{
    if (key.empty()) {
        return 0;
    }
    int depth = 1;
    for (char ch : key) {
        if (ch == '\\') {
            ++depth;
        }
    }
    return depth;
}

FileStamp StatFile(const std::wstring& path, bool& ok)
{
    WIN32_FILE_ATTRIBUTE_DATA data{};
    ok = GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data) != 0;
    FileStamp stamp;
    if (!ok) {
        return stamp;
    }
    ULARGE_INTEGER size{};
    size.LowPart = data.nFileSizeLow;
    size.HighPart = data.nFileSizeHigh;
    stamp.size = size.QuadPart;
    ULARGE_INTEGER mtime{};
    mtime.LowPart = data.ftLastWriteTime.dwLowDateTime;
    mtime.HighPart = data.ftLastWriteTime.dwHighDateTime;
    stamp.mtime = mtime.QuadPart;
    return stamp;
}

bool IsSafeRelative(const std::wstring& relative)
{
    if (relative.empty() || relative[0] == L'\\' || relative[0] == L'/') {
        return false;
    }
    if (relative.size() >= 2 && relative[1] == L':') {
        return false;
    }
    std::size_t start = 0;
    while (start <= relative.size()) {
        std::size_t slash = relative.find_first_of(L"\\/", start);
        std::wstring seg = relative.substr(start, slash == std::wstring::npos ? std::wstring::npos : slash - start);
        if (seg.empty() || seg == L"." || seg == L"..") {
            return false;
        }
        if (slash == std::wstring::npos) {
            break;
        }
        start = slash + 1;
    }
    return true;
}

HRESULT Archive::Reload()
{
    entries.clear();
    bool ok = false;
    stamp = StatFile(path, ok);
    if (!ok) {
        return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    }
    if (stamp.size > kMaxArchiveBytes) {
        return HRESULT_FROM_WIN32(ERROR_FILE_TOO_LARGE);
    }

    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return FailWin();
    }

    HRESULT hr = S_OK;
    do {
        if (stamp.size < 4) {
            hr = HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
            break;
        }
        std::int32_t count = 0;
        hr = ReadExact(file, &count, sizeof(count));
        if (FAILED(hr)) {
            break;
        }
        if (count < 0 || static_cast<std::uint32_t>(count) > kMaxEntries) {
            hr = HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
            break;
        }
        std::uint64_t header = 4ull + static_cast<std::uint64_t>(count) * 54ull;
        if (header > stamp.size) {
            hr = HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
            break;
        }

        entries.resize(static_cast<std::size_t>(count));
        for (std::int32_t i = 0; i < count; ++i) {
            char raw[kNameBytes] = {};
            hr = ReadExact(file, raw, kNameBytes);
            if (FAILED(hr)) {
                break;
            }
            int length = 0;
            while (length < kNameBytes && raw[length] != '\0') {
                ++length;
            }
            entries[static_cast<std::size_t>(i)].storedName.assign(raw, static_cast<std::size_t>(length));
        }
        if (FAILED(hr)) {
            break;
        }

        std::vector<std::int32_t> offsets(static_cast<std::size_t>(count));
        for (std::int32_t i = 0; i < count; ++i) {
            hr = ReadExact(file, &offsets[static_cast<std::size_t>(i)], sizeof(std::int32_t));
            if (FAILED(hr)) {
                break;
            }
        }
        if (FAILED(hr)) {
            break;
        }

        for (std::int32_t i = 0; i < count; ++i) {
            std::int64_t offset = offsets[static_cast<std::size_t>(i)];
            std::int64_t next = (i + 1 < count)
                                    ? offsets[static_cast<std::size_t>(i + 1)]
                                    : static_cast<std::int64_t>(stamp.size);
            if (offset < 0 || next < offset || static_cast<std::uint64_t>(next) > stamp.size) {
                hr = HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
                break;
            }
            Entry& entry = entries[static_cast<std::size_t>(i)];
            entry.offset = static_cast<std::uint64_t>(offset);
            entry.size = static_cast<std::uint64_t>(next - offset);
            entry.key = NormalizeKey(entry.storedName);
        }
    } while (false);

    CloseHandle(file);
    if (FAILED(hr)) {
        entries.clear();
    }
    return hr;
}

std::vector<Child> Archive::List(std::string_view prefixKey) const
{
    std::vector<Child> children;
    const int depth = PrefixDepth(prefixKey);
    for (std::size_t index = 0; index < entries.size(); ++index) {
        const Entry& entry = entries[index];
        std::string_view rest;
        if (prefixKey.empty()) {
            rest = entry.key;
        } else {
            if (entry.key.size() <= prefixKey.size()) {
                continue;
            }
            if (entry.key.compare(0, prefixKey.size(), prefixKey) != 0 || entry.key[prefixKey.size()] != '\\') {
                continue;
            }
            rest = std::string_view(entry.key).substr(prefixKey.size() + 1);
        }
        if (rest.empty()) {
            continue;
        }
        std::size_t slash = rest.find('\\');
        std::string leafKey(slash == std::string_view::npos ? rest : rest.substr(0, slash));
        bool isDir = slash != std::string_view::npos;

        bool seen = false;
        for (const Child& child : children) {
            if (child.leafKey == leafKey && child.isDirectory == isDir) {
                seen = true;
                break;
            }
        }
        if (seen) {
            continue;
        }

        Child child;
        child.leafKey = leafKey;
        child.leaf = DisplaySegment(entry.storedName, depth);
        if (child.leaf.empty()) {
            child.leaf = WidenLatin1(leafKey);
        }
        child.isDirectory = isDir;
        if (!isDir) {
            child.entryIndex = index;
            child.size = entry.size;
        }
        children.push_back(std::move(child));
    }
    return children;
}

std::size_t Archive::FindKey(std::string_view key) const
{
    for (std::size_t i = 0; i < entries.size(); ++i) {
        if (entries[i].key == key) {
            return i;
        }
    }
    return npos;
}

HRESULT Archive::ReadEntry(std::size_t index, std::uint8_t* dest, std::size_t capacity,
                           std::uint64_t offsetInEntry, std::size_t& bytesRead) const
{
    bytesRead = 0;
    if (index >= entries.size() || dest == nullptr) {
        return E_INVALIDARG;
    }
    const Entry& entry = entries[index];
    if (offsetInEntry > entry.size) {
        return E_INVALIDARG;
    }
    std::uint64_t avail = entry.size - offsetInEntry;
    DWORD toRead = static_cast<DWORD>(std::min<std::uint64_t>(avail, capacity));
    if (toRead == 0) {
        return S_OK;
    }

    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return FailWin();
    }
    LARGE_INTEGER pos{};
    pos.QuadPart = static_cast<LONGLONG>(entry.offset + offsetInEntry);
    HRESULT hr = S_OK;
    if (!SetFilePointerEx(file, pos, nullptr, FILE_BEGIN)) {
        hr = FailWin();
    } else {
        hr = ReadExact(file, dest, toRead);
        if (SUCCEEDED(hr)) {
            bytesRead = toRead;
        }
    }
    CloseHandle(file);
    return hr;
}

HRESULT Archive::ExtractEntryTo(std::size_t index, const std::wstring& destFile) const
{
    if (index >= entries.size()) {
        return E_INVALIDARG;
    }
    HRESULT hr = EnsureDirectory(ParentDir(destFile));
    if (FAILED(hr)) {
        return hr;
    }
    HANDLE dest = CreateFileW(destFile.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (dest == INVALID_HANDLE_VALUE) {
        return FailWin();
    }
    HANDLE src = CreateFileW(path.c_str(), GENERIC_READ,
                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (src == INVALID_HANDLE_VALUE) {
        CloseHandle(dest);
        return FailWin();
    }
    hr = CopyRange(src, entries[index].offset, entries[index].size, dest);
    CloseHandle(src);
    CloseHandle(dest);
    if (FAILED(hr)) {
        DeleteFileW(destFile.c_str());
    }
    return hr;
}

HRESULT Rewrite(const std::wstring& archivePath, const std::wstring& sourcePath,
                const std::vector<OutputItem>& items)
{
    if (archivePath.empty()) {
        return E_INVALIDARG;
    }
    for (const OutputItem& item : items) {
        if (item.storedName.size() > static_cast<std::size_t>(kNameBytes)) {
            return HRESULT_FROM_WIN32(ERROR_FILENAME_EXCED_RANGE);
        }
    }

    Archive source;
    bool needSource = false;
    for (const OutputItem& item : items) {
        if (item.source == OutputItem::Source::Archive) {
            needSource = true;
            break;
        }
    }
    if (needSource) {
        source.path = sourcePath.empty() ? archivePath : sourcePath;
        HRESULT hr = source.Reload();
        if (FAILED(hr)) {
            return hr;
        }
    }

    std::uint64_t cursor = 4ull + static_cast<std::uint64_t>(items.size()) * 54ull;
    std::vector<std::uint64_t> sizes(items.size());
    for (std::size_t i = 0; i < items.size(); ++i) {
        const OutputItem& item = items[i];
        std::uint64_t size = 0;
        if (item.source == OutputItem::Source::Archive) {
            if (item.archiveIndex >= source.entries.size()) {
                return E_INVALIDARG;
            }
            size = source.entries[item.archiveIndex].size;
        } else if (item.source == OutputItem::Source::Memory) {
            size = item.bytes.size();
        } else {
            bool ok = false;
            FileStamp stamp = StatFile(item.filePath, ok);
            if (!ok) {
                return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
            }
            size = stamp.size;
        }
        if (cursor > kMaxArchiveBytes || size > kMaxArchiveBytes - cursor) {
            return HRESULT_FROM_WIN32(ERROR_FILE_TOO_LARGE);
        }
        sizes[i] = size;
        cursor += size;
    }

    ArchiveLock lock(archivePath);
    if (!lock.held()) {
        return E_FAIL;
    }

    std::wstring tempPath = archivePath + L".writing";
    wchar_t tempShort[MAX_PATH] = {};
    std::wstring parent = ParentDir(archivePath);
    if (parent.size() < MAX_PATH && GetTempFileNameW(parent.c_str(), L"cob", 0, tempShort)) {
        tempPath = tempShort;
    }

    HANDLE out = CreateFileW(tempPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
    if (out == INVALID_HANDLE_VALUE) {
        return FailWin();
    }

    HRESULT hr = S_OK;
    HANDLE src = INVALID_HANDLE_VALUE;
    do {
        std::int32_t count = static_cast<std::int32_t>(items.size());
        hr = WriteExact(out, &count, sizeof(count));
        if (FAILED(hr)) {
            break;
        }
        for (const OutputItem& item : items) {
            char field[kNameBytes] = {};
            memcpy(field, item.storedName.data(), item.storedName.size());
            hr = WriteExact(out, field, kNameBytes);
            if (FAILED(hr)) {
                break;
            }
        }
        if (FAILED(hr)) {
            break;
        }

        std::uint64_t offset = 4ull + static_cast<std::uint64_t>(items.size()) * 54ull;
        for (std::size_t i = 0; i < items.size(); ++i) {
            std::int32_t off = static_cast<std::int32_t>(offset);
            hr = WriteExact(out, &off, sizeof(off));
            if (FAILED(hr)) {
                break;
            }
            offset += sizes[i];
        }
        if (FAILED(hr)) {
            break;
        }

        if (needSource) {
            src = CreateFileW(source.path.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (src == INVALID_HANDLE_VALUE) {
                hr = FailWin();
                break;
            }
        }

        for (std::size_t i = 0; i < items.size(); ++i) {
            const OutputItem& item = items[i];
            if (item.source == OutputItem::Source::Archive) {
                const Entry& entry = source.entries[item.archiveIndex];
                hr = CopyRange(src, entry.offset, entry.size, out);
            } else if (item.source == OutputItem::Source::Memory) {
                if (!item.bytes.empty()) {
                    hr = WriteExact(out, item.bytes.data(), static_cast<DWORD>(item.bytes.size()));
                }
            } else {
                std::uint64_t copied = 0;
                hr = CopyFileTo(item.filePath, out, copied);
            }
            if (FAILED(hr)) {
                break;
            }
        }
    } while (false);

    if (src != INVALID_HANDLE_VALUE) {
        CloseHandle(src);
    }
    if (SUCCEEDED(hr)) {
        FlushFileBuffers(out);
    }
    CloseHandle(out);

    if (FAILED(hr)) {
        DeleteFileW(tempPath.c_str());
        return hr;
    }

    DWORD attrs = GetFileAttributesW(archivePath.c_str());
    bool clearedReadonly = false;
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_READONLY)) {
        clearedReadonly = SetFileAttributesW(archivePath.c_str(), attrs & ~FILE_ATTRIBUTE_READONLY) != 0;
    }

    BOOL replaced = ReplaceFileW(archivePath.c_str(), tempPath.c_str(), nullptr,
                                 REPLACEFILE_IGNORE_MERGE_ERRORS | REPLACEFILE_WRITE_THROUGH,
                                 nullptr, nullptr);
    if (!replaced) {
        DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND) {
            replaced = MoveFileExW(tempPath.c_str(), archivePath.c_str(), MOVEFILE_REPLACE_EXISTING);
            err = replaced ? 0 : GetLastError();
        }
        if (!replaced) {
            if (clearedReadonly) {
                SetFileAttributesW(archivePath.c_str(), attrs);
            }
            DeleteFileW(tempPath.c_str());
            return HRESULT_FROM_WIN32(err == 0 ? ERROR_GEN_FAILURE : err);
        }
    }
    DeleteFileW(tempPath.c_str());
    return S_OK;
}

HRESULT AddFiles(const std::wstring& archivePath, const std::wstring& destPrefixDisplay,
                 const std::vector<IncomingFile>& incoming, ConflictFn prompt, void* promptContext,
                 WriteReport& report)
{
    report = {};
    Archive archive;
    archive.path = archivePath;
    HRESULT hr = archive.Reload();
    if (FAILED(hr)) {
        return hr;
    }

    std::string prefixStored;
    if (!destPrefixDisplay.empty() && !NarrowLatin1(destPrefixDisplay, prefixStored)) {
        return HRESULT_FROM_WIN32(ERROR_INVALID_NAME);
    }

    struct Planned {
        bool isNew = false;
        std::size_t existingIndex = 0;
        std::string storedName;
        std::string key;
        std::wstring sourceFile;
    };
    std::vector<Planned> planned;
    bool replaceAll = false;
    bool skipAll = false;

    for (const IncomingFile& file : incoming) {
        std::string stored = prefixStored.empty() ? file.relativeStored : prefixStored + "\\" + file.relativeStored;
        for (char& ch : stored) {
            if (ch == '/') {
                ch = '\\';
            }
        }
        if (stored.size() > static_cast<std::size_t>(kNameBytes)) {
            report.skippedTooLong.push_back(stored);
            continue;
        }
        std::string key = NormalizeKey(stored);
        if (key.empty()) {
            report.skippedTooLong.push_back(stored);
            continue;
        }

        auto already = std::find_if(planned.begin(), planned.end(),
                                    [&](const Planned& item) { return item.key == key; });
        if (already != planned.end()) {
            already->sourceFile = file.sourceFile;
            if (already->isNew) {
                already->storedName = stored;
            }
            continue;
        }

        std::size_t existing = archive.FindKey(key);
        if (existing != npos) {
            if (skipAll) {
                continue;
            }
            if (!replaceAll) {
                if (prompt == nullptr) {
                    continue;
                }
                Conflict choice = prompt(promptContext, WidenLatin1(archive.entries[existing].storedName).c_str());
                if (choice == Conflict::Cancel) {
                    report.cancelled = true;
                    return HRESULT_FROM_WIN32(ERROR_CANCELLED);
                }
                if (choice == Conflict::SkipAll) {
                    skipAll = true;
                    continue;
                }
                if (choice == Conflict::Skip) {
                    continue;
                }
                if (choice == Conflict::ReplaceAll) {
                    replaceAll = true;
                }
            }
            planned.push_back({false, existing, archive.entries[existing].storedName, key, file.sourceFile});
        } else {
            planned.push_back({true, 0, stored, key, file.sourceFile});
        }
    }

    if (planned.empty()) {
        return S_OK;
    }

    std::vector<bool> replaced(archive.entries.size(), false);
    std::vector<std::wstring> replaceSource(archive.entries.size());
    std::vector<OutputItem> items;
    items.reserve(archive.entries.size() + planned.size());

    for (const Planned& plan : planned) {
        if (!plan.isNew) {
            replaced[plan.existingIndex] = true;
            replaceSource[plan.existingIndex] = plan.sourceFile;
        }
    }
    for (std::size_t i = 0; i < archive.entries.size(); ++i) {
        OutputItem item;
        item.storedName = archive.entries[i].storedName;
        if (replaced[i]) {
            item.source = OutputItem::Source::File;
            item.filePath = replaceSource[i];
        } else {
            item.source = OutputItem::Source::Archive;
            item.archiveIndex = i;
        }
        items.push_back(std::move(item));
    }
    for (const Planned& plan : planned) {
        if (!plan.isNew) {
            continue;
        }
        OutputItem item;
        item.storedName = plan.storedName;
        item.source = OutputItem::Source::File;
        item.filePath = plan.sourceFile;
        items.push_back(std::move(item));
    }
    return Rewrite(archivePath, archivePath, items);
}

HRESULT DeleteKeys(const std::wstring& archivePath, const std::vector<std::string>& keys)
{
    Archive archive;
    archive.path = archivePath;
    HRESULT hr = archive.Reload();
    if (FAILED(hr)) {
        return hr;
    }

    std::vector<OutputItem> items;
    bool removed = false;
    for (std::size_t i = 0; i < archive.entries.size(); ++i) {
        bool drop = false;
        for (const std::string& key : keys) {
            if (InTree(archive.entries[i].key, key, true)) {
                drop = true;
                break;
            }
        }
        if (drop) {
            removed = true;
            continue;
        }
        OutputItem item;
        item.storedName = archive.entries[i].storedName;
        item.source = OutputItem::Source::Archive;
        item.archiveIndex = i;
        items.push_back(std::move(item));
    }
    if (!removed) {
        return S_OK;
    }
    return Rewrite(archivePath, archivePath, items);
}

HRESULT RenameLeaf(const std::wstring& archivePath, const std::string& parentPrefixKey,
                   const std::wstring& oldLeaf, const std::wstring& newLeaf, bool isDirectory)
{
    std::string oldBytes;
    std::string newBytes;
    if (!NarrowLatin1(oldLeaf, oldBytes) || !NarrowLatin1(newLeaf, newBytes) || !ValidLeafBytes(newBytes)) {
        return HRESULT_FROM_WIN32(ERROR_INVALID_NAME);
    }
    std::string oldLeafKey = NormalizeKey(oldBytes);
    std::string newLeafKey = NormalizeKey(newBytes);
    if (oldLeafKey.empty() || newLeafKey.empty() || newLeafKey.find('\\') != std::string::npos) {
        return HRESULT_FROM_WIN32(ERROR_INVALID_NAME);
    }

    Archive archive;
    archive.path = archivePath;
    HRESULT hr = archive.Reload();
    if (FAILED(hr)) {
        return hr;
    }

    std::string oldPrefix = parentPrefixKey.empty() ? oldLeafKey : parentPrefixKey + "\\" + oldLeafKey;
    std::string newPrefix = parentPrefixKey.empty() ? newLeafKey : parentPrefixKey + "\\" + newLeafKey;
    int segment = PrefixDepth(parentPrefixKey);

    for (const Entry& entry : archive.entries) {
        bool was = InTree(entry.key, oldPrefix, isDirectory);
        bool will = InTree(entry.key, newPrefix, isDirectory);
        if (will && !was) {
            return HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS);
        }
    }

    std::vector<OutputItem> items;
    bool any = false;
    for (std::size_t i = 0; i < archive.entries.size(); ++i) {
        OutputItem item;
        item.source = OutputItem::Source::Archive;
        item.archiveIndex = i;
        const Entry& entry = archive.entries[i];
        if (!InTree(entry.key, oldPrefix, isDirectory)) {
            item.storedName = entry.storedName;
        } else {
            any = true;
            StoredPath stored = SplitStored(entry.storedName);
            if (segment < 0 || segment >= static_cast<int>(stored.segments.size())) {
                return E_FAIL;
            }
            stored.segments[static_cast<std::size_t>(segment)] = newBytes;
            item.storedName = JoinStored(stored);
            if (item.storedName.size() > static_cast<std::size_t>(kNameBytes)) {
                return HRESULT_FROM_WIN32(ERROR_FILENAME_EXCED_RANGE);
            }
        }
        items.push_back(std::move(item));
    }
    if (!any) {
        return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    }
    return Rewrite(archivePath, archivePath, items);
}

HRESULT ExtractTree(const std::wstring& archivePath, const std::string& prefixKey,
                    const std::wstring& destDir)
{
    Archive archive;
    archive.path = archivePath;
    HRESULT hr = archive.Reload();
    if (FAILED(hr)) {
        return hr;
    }
    if (destDir.empty()) {
        return E_INVALIDARG;
    }

    int depth = PrefixDepth(prefixKey);
    bool any = false;
    for (std::size_t i = 0; i < archive.entries.size(); ++i) {
        const Entry& entry = archive.entries[i];
        if (!prefixKey.empty() && !InTree(entry.key, prefixKey, true)) {
            continue;
        }
        StoredPath stored = SplitStored(entry.storedName);
        int start = depth;
        if (!prefixKey.empty() && entry.key == prefixKey && start > 0) {
            start -= 1;
        }
        if (static_cast<int>(stored.segments.size()) <= start) {
            continue;
        }
        std::wstring relative;
        for (std::size_t seg = static_cast<std::size_t>(start); seg < stored.segments.size(); ++seg) {
            if (!relative.empty()) {
                relative.push_back(L'\\');
            }
            relative += WidenLatin1(stored.segments[seg]);
        }
        if (!IsSafeRelative(relative)) {
            return HRESULT_FROM_WIN32(ERROR_INVALID_NAME);
        }
        hr = archive.ExtractEntryTo(i, destDir + L"\\" + relative);
        if (FAILED(hr)) {
            return hr;
        }
        any = true;
    }
    return any ? S_OK : HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
}

} // namespace cob
