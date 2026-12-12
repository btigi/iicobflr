#include "CobArchive.h"
#include "Archive.h"
#include "Stream.h"

#include <memory>

namespace cob {

class ShellArchive : public arch::Archive {
public:
    std::unique_ptr<arch::Archive> Clone() const override
    {
        auto copy = std::make_unique<ShellArchive>();
        copy->inner_ = inner_;
        return copy;
    }

    HRESULT Open(const std::wstring& path) override
    {
        inner_.path = path;
        return inner_.Reload();
    }

    HRESULT Reload() override { return inner_.Reload(); }

    const std::wstring& Path() const override { return inner_.path; }
    arch::FileStamp Stamp() const override { return {inner_.stamp.size, inner_.stamp.mtime}; }
    bool CanWrite() const override { return true; }

    bool Encode(std::wstring_view text, std::string& stored) const override { return NarrowLatin1(text, stored); }

    std::string Normalize(std::string_view stored) const override { return NormalizeKey(stored); }

    std::wstring Decode(std::string_view stored) const override { return WidenLatin1(stored); }

    std::vector<arch::Child> List(std::string_view prefixKey) const override
    {
        std::vector<arch::Child> children;
        for (const Child& child : inner_.List(prefixKey)) {
            arch::Child item;
            item.leaf = child.leaf;
            item.leafKey = child.leafKey;
            item.isDirectory = child.isDirectory;
            item.size = child.size;
            children.push_back(std::move(item));
        }
        return children;
    }

    std::size_t FindKey(std::string_view key) const override { return inner_.FindKey(key); }

    bool TrySize(std::string_view key, std::uint64_t& size) const override
    {
        const std::size_t index = inner_.FindKey(key);
        if (index == npos) {
            return false;
        }
        size = inner_.entries[index].size;
        return true;
    }

    bool HasPrefix(std::string_view key) const override
    {
        const std::string prefix(key);
        const std::string nested = prefix + "\\";
        for (const Entry& entry : inner_.entries) {
            if (entry.key == prefix || entry.key.starts_with(nested)) {
                return true;
            }
        }
        return false;
    }

    std::vector<arch::StoredFile> FilesUnder(std::string_view folderKey) const override
    {
        std::vector<arch::StoredFile> files;
        const std::string prefix = std::string(folderKey) + "\\";
        for (const Entry& entry : inner_.entries) {
            if (!entry.key.starts_with(prefix)) {
                continue;
            }
            arch::StoredFile file;
            file.key = entry.key;
            file.relativeDisplay = WidenLatin1(entry.key.substr(prefix.size()));
            file.size = entry.size;
            files.push_back(std::move(file));
        }
        return files;
    }

    HRESULT OpenStream(std::string_view key, REFIID riid, void** ppv) const override
    {
        const std::size_t index = inner_.FindKey(key);
        if (index == npos) {
            return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
        }
        const Entry& entry = inner_.entries[index];
        return arch::CreateRangeStream(inner_.path, entry.offset, entry.size, riid, ppv);
    }

    HRESULT ExtractEntryTo(std::string_view key, const std::wstring& destFile) const override
    {
        const std::size_t index = inner_.FindKey(key);
        if (index == npos) {
            return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
        }
        return inner_.ExtractEntryTo(index, destFile);
    }

    HRESULT ExtractTree(const std::string& prefixKey, const std::wstring& destDir) override
    {
        return cob::ExtractTree(inner_.path, prefixKey, destDir);
    }

    HRESULT AddFiles(const std::wstring& destPrefixDisplay, const std::vector<arch::IncomingFile>& incoming,
                     arch::ConflictFn prompt, void* promptContext, arch::WriteReport& report) override
    {
        struct Bridge {
            arch::ConflictFn fn;
            void* context;
        } bridge{prompt, promptContext};
        auto adapt = [](void* context, const wchar_t* name) -> Conflict {
            auto* state = static_cast<Bridge*>(context);
            return static_cast<Conflict>(state->fn(state->context, name));
        };
        std::vector<IncomingFile> files;
        files.reserve(incoming.size());
        for (const arch::IncomingFile& file : incoming) {
            files.push_back({file.relativeStored, file.sourceFile});
        }
        WriteReport inner;
        HRESULT hr = cob::AddFiles(inner_.path, destPrefixDisplay, files, prompt != nullptr ? adapt : nullptr,
                                   prompt != nullptr ? &bridge : nullptr, inner);
        report.cancelled = inner.cancelled;
        report.skipped.clear();
        for (const std::string& name : inner.skippedTooLong) {
            report.skipped.push_back(WidenLatin1(name));
        }
        return hr;
    }

    HRESULT DeleteKeys(const std::vector<std::string>& keys) override { return cob::DeleteKeys(inner_.path, keys); }

    HRESULT RenameLeaf(const std::string& parentPrefixKey, const std::wstring& oldLeaf, const std::wstring& newLeaf,
                       bool isDirectory) override
    {
        return cob::RenameLeaf(inner_.path, parentPrefixKey, oldLeaf, newLeaf, isDirectory);
    }

    int CountConflicts(const std::wstring& destPrefixDisplay, const std::vector<arch::IncomingFile>& incoming) const override
    {
        std::string prefixBytes;
        if (!destPrefixDisplay.empty() && !NarrowLatin1(destPrefixDisplay, prefixBytes)) {
            return 0;
        }
        int count = 0;
        for (const arch::IncomingFile& file : incoming) {
            std::string stored = prefixBytes.empty() ? file.relativeStored : prefixBytes + "\\" + file.relativeStored;
            if (stored.size() > static_cast<std::size_t>(kNameBytes)) {
                continue;
            }
            if (inner_.FindKey(NormalizeKey(stored)) != npos) {
                ++count;
            }
        }
        return count;
    }

private:
    ::cob::Archive inner_;
};

} // namespace cob
