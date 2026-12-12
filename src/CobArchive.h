#pragma once

// Ascendancy COB archive: count, 50-byte names, offsets, then packed payloads.
// Names are Latin-1. Directories are path prefixes, not stored records.

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>
#include <windows.h>

namespace cob {

inline constexpr int kNameBytes = 50;
inline constexpr std::uint32_t kMaxEntries = 1000000;
inline constexpr std::size_t npos = static_cast<std::size_t>(-1);

struct Entry {
    std::string storedName;
    std::string key;
    std::uint64_t offset = 0;
    std::uint64_t size = 0;
};

struct Child {
    std::wstring leaf;
    std::string leafKey;
    bool isDirectory = false;
    std::size_t entryIndex = npos;
    std::uint64_t size = 0;
};

struct FileStamp {
    std::uint64_t size = 0;
    std::uint64_t mtime = 0;
    bool operator==(const FileStamp& other) const = default;
};

struct OutputItem {
    std::string storedName;
    enum class Source { Archive, File, Memory } source = Source::Archive;
    std::size_t archiveIndex = 0;
    std::wstring filePath;
    std::vector<std::uint8_t> bytes;
};

struct IncomingFile {
    std::string relativeStored;
    std::wstring sourceFile;
};

enum class Conflict { Replace, ReplaceAll, Skip, SkipAll, Cancel };

using ConflictFn = Conflict (*)(void* context, const wchar_t* existingDisplayName);

struct WriteReport {
    std::vector<std::string> skippedTooLong;
    bool cancelled = false;
};

class Archive {
public:
    std::wstring path;
    FileStamp stamp{};
    std::vector<Entry> entries;

    HRESULT Reload();
    std::vector<Child> List(std::string_view prefixKey) const;
    std::size_t FindKey(std::string_view key) const;

    HRESULT ReadEntry(std::size_t index, std::uint8_t* dest, std::size_t capacity,
                      std::uint64_t offsetInEntry, std::size_t& bytesRead) const;
    HRESULT ExtractEntryTo(std::size_t index, const std::wstring& destFile) const;
};

std::string NormalizeKey(std::string_view stored);
std::wstring WidenLatin1(std::string_view bytes);
bool NarrowLatin1(std::wstring_view text, std::string& bytes);
FileStamp StatFile(const std::wstring& path, bool& ok);
int PrefixDepth(std::string_view key);

HRESULT Rewrite(const std::wstring& archivePath, const std::wstring& sourcePath,
                const std::vector<OutputItem>& items);

HRESULT AddFiles(const std::wstring& archivePath, const std::wstring& destPrefixDisplay,
                 const std::vector<IncomingFile>& incoming, ConflictFn prompt, void* promptContext,
                 WriteReport& report);

HRESULT DeleteKeys(const std::wstring& archivePath, const std::vector<std::string>& keys);

HRESULT RenameLeaf(const std::wstring& archivePath, const std::string& parentPrefixKey,
                   const std::wstring& oldLeaf, const std::wstring& newLeaf, bool isDirectory);

HRESULT ExtractTree(const std::wstring& archivePath, const std::string& prefixKey,
                    const std::wstring& destDir);

bool IsSafeRelative(const std::wstring& relative);

} // namespace cob
