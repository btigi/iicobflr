#include "CobArchive.h"
#include "CobGuids.h"
#include "Pidl.h"

#include <objbase.h>
#include <ole2.h>
#include <propkey.h>
#include <shlwapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <stdio.h>
#include <wrl/client.h>

#include <cstdint>
#include <string>
#include <vector>

namespace {

int g_fails = 0;

void Check(bool cond, const char* expr, int line)
{
    if (!cond) {
        printf("FAIL %s:%d %s\n", "cobfldr_tests.cpp", line, expr);
        ++g_fails;
    }
}

#define CHECK(cond) Check(static_cast<bool>(cond), #cond, __LINE__)
#define CHECK_HR(hr) CHECK(SUCCEEDED(hr))

std::wstring TempCobPath()
{
    wchar_t dir[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, dir);
    wchar_t file[MAX_PATH] = {};
    GetTempFileNameW(dir, L"cob", 0, file);
    DeleteFileW(file);
    return std::wstring(file) + L".cob";
}

HRESULT WriteMem(const std::wstring& path,
                 const std::vector<std::pair<std::string, std::vector<std::uint8_t>>>& files)
{
    std::vector<cob::OutputItem> items;
    for (const auto& file : files) {
        cob::OutputItem item;
        item.storedName = file.first;
        item.source = cob::OutputItem::Source::Memory;
        item.bytes = file.second;
        items.push_back(std::move(item));
    }
    return cob::Rewrite(path, L"", items);
}

std::vector<std::uint8_t> ReadAll(const cob::Archive& archive, std::size_t index)
{
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(archive.entries[index].size));
    std::size_t got = 0;
    if (!bytes.empty()) {
        archive.ReadEntry(index, bytes.data(), bytes.size(), 0, got);
    }
    bytes.resize(got);
    return bytes;
}

bool HasChild(const std::vector<cob::Child>& children, const wchar_t* leaf, bool isDir)
{
    for (const cob::Child& child : children) {
        if (child.isDirectory == isDir && child.leaf == leaf) {
            return true;
        }
    }
    return false;
}

std::uint64_t FileSize(const std::wstring& path)
{
    bool ok = false;
    return cob::StatFile(path, ok).size;
}

void TestRoundTrip()
{
    std::wstring path = TempCobPath();
    HRESULT writeHr = WriteMem(path, {
        {"root.txt", {'r', 'o', 'o', 't'}},
        {"data\\readme.txt", {'h', 'i'}},
        {"data\\gfx\\ship.shp", {'s', 'h', 'p'}},
    });
    CHECK(SUCCEEDED(writeHr));
    if (FAILED(writeHr)) {
        return;
    }

    cob::Archive archive;
    archive.path = path;
    CHECK_HR(archive.Reload());
    CHECK(archive.entries.size() == 3);
    CHECK(archive.entries[2].size == 3);
    CHECK(ReadAll(archive, 0) == std::vector<std::uint8_t>({'r', 'o', 'o', 't'}));
    CHECK(ReadAll(archive, 2) == std::vector<std::uint8_t>({'s', 'h', 'p'}));

    auto root = archive.List("");
    CHECK(root.size() == 2);
    CHECK(HasChild(root, L"root.txt", false));
    CHECK(HasChild(root, L"data", true));
    auto data = archive.List("data");
    CHECK(HasChild(data, L"readme.txt", false));
    CHECK(HasChild(data, L"gfx", true));
    auto gfx = archive.List("data\\gfx");
    CHECK(HasChild(gfx, L"ship.shp", false));
    CHECK(FileSize(path) == 4 + 3 * 50 + 3 * 4 + 4 + 2 + 3);

    DeleteFileW(path.c_str());
}

void TestLeadingSlashAndCase()
{
    std::wstring path = TempCobPath();
    CHECK_HR(WriteMem(path, {
        {"\\Data\\X.bin", {1, 2, 3}},
        {"data\\y.bin", {4}},
    }));
    cob::Archive archive;
    archive.path = path;
    CHECK_HR(archive.Reload());
    auto root = archive.List("");
    CHECK(root.size() == 1);
    CHECK(HasChild(root, L"Data", true));
    auto data = archive.List("data");
    CHECK(HasChild(data, L"X.bin", false));
    CHECK(HasChild(data, L"y.bin", false));
    CHECK(archive.FindKey("data\\x.bin") != cob::npos);
    DeleteFileW(path.c_str());
}

void TestLastEntryRunsToEof()
{
    std::wstring path = TempCobPath();
    CHECK_HR(WriteMem(path, {{"a.txt", {'h', 'e', 'l', 'l', 'o'}}}));
    HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(file != INVALID_HANDLE_VALUE);
    DWORD wrote = 0;
    CHECK(WriteFile(file, "EXTRA", 5, &wrote, nullptr));
    CloseHandle(file);

    cob::Archive archive;
    archive.path = path;
    CHECK_HR(archive.Reload());
    CHECK(archive.entries.size() == 1);
    CHECK(archive.entries[0].size == 10);
    CHECK(ReadAll(archive, 0) == std::vector<std::uint8_t>({'h', 'e', 'l', 'l', 'o', 'E', 'X', 'T', 'R', 'A'}));
    DeleteFileW(path.c_str());
}

void TestAddReplaceDelete()
{
    std::wstring path = TempCobPath();
    CHECK_HR(WriteMem(path, {
        {"root.txt", std::vector<std::uint8_t>(100, 'A')},
        {"data\\b.txt", {'b', 'b'}},
        {"e.txt", {'e'}},
    }));

    wchar_t dir[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, dir);
    wchar_t extra[MAX_PATH] = {};
    GetTempFileNameW(dir, L"cbf", 0, extra);
    HANDLE file = CreateFileW(extra, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD wrote = 0;
    WriteFile(file, "ccc", 3, &wrote, nullptr);
    CloseHandle(file);

    wchar_t replaced[MAX_PATH] = {};
    GetTempFileNameW(dir, L"cbr", 0, replaced);
    file = CreateFileW(replaced, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    WriteFile(file, "Z", 1, &wrote, nullptr);
    CloseHandle(file);

    cob::WriteReport report;
    auto skip = [](void*, const wchar_t*) { return cob::Conflict::Skip; };
    CHECK_HR(cob::AddFiles(path, L"data", {{"c.txt", extra}}, skip, nullptr, report));

    auto replace = [](void*, const wchar_t*) { return cob::Conflict::Replace; };
    CHECK_HR(cob::AddFiles(path, L"", {{"root.txt", replaced}}, replace, nullptr, report));

    cob::Archive archive;
    archive.path = path;
    CHECK_HR(archive.Reload());
    CHECK(archive.FindKey("data\\c.txt") != cob::npos);
    std::size_t root = archive.FindKey("root.txt");
    CHECK(root != cob::npos);
    if (root != cob::npos) {
        CHECK(archive.entries[root].size == 1);
        CHECK(archive.entries[root].storedName == "root.txt");
    }
    CHECK(FileSize(path) == 4 + static_cast<std::uint64_t>(archive.entries.size()) * 54 + 1 + 2 + 3 + 1);

    CHECK_HR(cob::DeleteKeys(path, {"data"}));
    CHECK_HR(archive.Reload());
    CHECK(archive.entries.size() == 2);
    CHECK(archive.FindKey("data\\b.txt") == cob::npos);
    CHECK(archive.FindKey("data\\c.txt") == cob::npos);
    CHECK(archive.FindKey("e.txt") != cob::npos);
    CHECK(archive.FindKey("root.txt") != cob::npos);

    DeleteFileW(extra);
    DeleteFileW(replaced);
    DeleteFileW(path.c_str());
}

void TestNameLimit()
{
    std::wstring path = TempCobPath();
    CHECK_HR(WriteMem(path, {{"keep.txt", {'k'}}}));
    std::uint64_t before = FileSize(path);

    wchar_t dir[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, dir);
    wchar_t extra[MAX_PATH] = {};
    GetTempFileNameW(dir, L"cbl", 0, extra);
    HANDLE file = CreateFileW(extra, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD wrote = 0;
    WriteFile(file, "x", 1, &wrote, nullptr);
    CloseHandle(file);

    std::string longName(51, 'n');
    cob::WriteReport report;
    CHECK_HR(cob::AddFiles(path, L"", {{longName, extra}}, nullptr, nullptr, report));
    CHECK(report.skippedTooLong.size() == 1);
    CHECK(FileSize(path) == before);

    cob::Archive archive;
    archive.path = path;
    CHECK_HR(archive.Reload());
    CHECK(archive.entries.size() == 1);

    DeleteFileW(extra);
    DeleteFileW(path.c_str());
}

void TestRename()
{
    std::wstring path = TempCobPath();
    CHECK_HR(WriteMem(path, {
        {"\\Data\\Gfx\\Ship.shp", {'s'}},
        {"\\Data\\note.txt", {'n'}},
        {"other.txt", {'o'}},
    }));
    CHECK_HR(cob::RenameLeaf(path, "data\\gfx", L"Ship.shp", L"Boat.shp", false));
    CHECK_HR(cob::RenameLeaf(path, "data", L"Gfx", L"Pictures", true));

    cob::Archive archive;
    archive.path = path;
    CHECK_HR(archive.Reload());
    CHECK(archive.FindKey("data\\pictures\\boat.shp") != cob::npos);
    CHECK(archive.FindKey("data\\note.txt") != cob::npos);
    std::size_t boat = archive.FindKey("data\\pictures\\boat.shp");
    std::size_t note = archive.FindKey("data\\note.txt");
    CHECK(boat != cob::npos);
    CHECK(note != cob::npos);
    if (boat != cob::npos && note != cob::npos) {
        CHECK(archive.entries[boat].storedName == "\\Data\\Pictures\\Boat.shp");
        CHECK(archive.entries[note].storedName == "\\Data\\note.txt");
        CHECK(ReadAll(archive, boat) == std::vector<std::uint8_t>({'s'}));
    }

    HRESULT hr = cob::RenameLeaf(path, "", L"other.txt", std::wstring(51, L'z'), false);
    CHECK(hr == HRESULT_FROM_WIN32(ERROR_FILENAME_EXCED_RANGE));
    DeleteFileW(path.c_str());
}

void TestEmptyAndReject()
{
    std::wstring path = TempCobPath();
    CHECK_HR(WriteMem(path, {}));
    CHECK(FileSize(path) == 4);
    cob::Archive archive;
    archive.path = path;
    CHECK_HR(archive.Reload());
    CHECK(archive.entries.empty());

    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    std::int32_t count = 5;
    DWORD wrote = 0;
    WriteFile(file, &count, sizeof(count), &wrote, nullptr);
    CloseHandle(file);
    CHECK(FAILED(archive.Reload()));
    DeleteFileW(path.c_str());
}

void TestExtractTree()
{
    std::wstring path = TempCobPath();
    CHECK_HR(WriteMem(path, {{"data\\a.txt", {'a', 'b'}}}));
    wchar_t dir[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, dir);
    wchar_t dest[MAX_PATH] = {};
    GetTempFileNameW(dir, L"cbx", 0, dest);
    DeleteFileW(dest);
    CreateDirectoryW(dest, nullptr);
    CHECK_HR(cob::ExtractTree(path, "", dest));
    std::wstring out = std::wstring(dest) + L"\\data\\a.txt";
    HANDLE file = CreateFileW(out.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(file != INVALID_HANDLE_VALUE);
    char buf[2] = {};
    DWORD got = 0;
    ReadFile(file, buf, 2, &got, nullptr);
    CloseHandle(file);
    CHECK(got == 2 && buf[0] == 'a' && buf[1] == 'b');
    DeleteFileW(out.c_str());
    RemoveDirectoryW((std::wstring(dest) + L"\\data").c_str());
    RemoveDirectoryW(dest);
    DeleteFileW(path.c_str());
}

int VerbOffset(IContextMenu* menu, HMENU popup, UINT first, const char* verb, UINT* state)
{
    int count = GetMenuItemCount(popup);
    for (int i = 0; i < count; ++i) {
        UINT id = GetMenuItemID(popup, i);
        if (id < first) {
            continue;
        }
        char name[32] = {};
        if (FAILED(menu->GetCommandString(id - first, GCS_VERBA, nullptr, name, 32))) {
            continue;
        }
        if (_stricmp(name, verb) == 0) {
            if (state != nullptr) {
                *state = GetMenuState(popup, id, MF_BYCOMMAND);
            }
            return static_cast<int>(id - first);
        }
    }
    return -1;
}

HRESULT InvokeVerb(IContextMenu* menu, const char* ansi, const wchar_t* wide)
{
    CMINVOKECOMMANDINFOEX info{};
    info.cbSize = sizeof(info);
    info.fMask = CMIC_MASK_UNICODE;
    info.lpVerb = ansi;
    info.lpVerbW = wide;
    info.nShow = SW_HIDE;
    return menu->InvokeCommand(reinterpret_cast<CMINVOKECOMMANDINFO*>(&info));
}

HRESULT FileDataObject(const std::wstring& file, Microsoft::WRL::ComPtr<IDataObject>& data)
{
    PIDLIST_ABSOLUTE pidl = nullptr;
    SFGAOF attrs = 0;
    HRESULT hr = SHParseDisplayName(file.c_str(), nullptr, &pidl, 0, &attrs);
    if (FAILED(hr)) {
        return hr;
    }
    Microsoft::WRL::ComPtr<IShellFolder> parent;
    PCUITEMID_CHILD child = nullptr;
    hr = SHBindToParent(pidl, IID_PPV_ARGS(&parent), &child);
    if (SUCCEEDED(hr)) {
        hr = parent->GetUIObjectOf(nullptr, 1, &child, IID_IDataObject, nullptr, reinterpret_cast<void**>(data.GetAddressOf()));
    }
    CoTaskMemFree(pidl);
    return hr;
}

struct PromptWatch {
    volatile LONG seen = 0;
    volatile LONG stop = 0;
};

DWORD WINAPI WatchReplacePrompt(void* param)
{
    auto* watch = static_cast<PromptWatch*>(param);
    for (int i = 0; i < 60 && InterlockedCompareExchange(&watch->stop, 0, 0) == 0; ++i) {
        HWND hwnd = FindWindowW(L"#32770", L"COB Archive");
        if (hwnd != nullptr) {
            InterlockedExchange(&watch->seen, 1);
            PostMessageW(hwnd, WM_COMMAND, MAKEWPARAM(IDNO, BN_CLICKED),
                         reinterpret_cast<LPARAM>(GetDlgItem(hwnd, IDNO)));
        }
        Sleep(50);
    }
    return 0;
}

bool FileByte(const std::wstring& file, char expected)
{
    HANDLE handle = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        return false;
    }
    char byte = 0;
    DWORD got = 0;
    ReadFile(handle, &byte, 1, &got, nullptr);
    CloseHandle(handle);
    return got == 1 && byte == expected;
}

void TestClipboardVerbs(IShellFolder* root, IShellFolder* dataFolder, PCUITEMID_CHILD fileChild, const std::wstring& archivePath)
{
    CHECK(root != nullptr && dataFolder != nullptr && fileChild != nullptr);
    if (root == nullptr || dataFolder == nullptr || fileChild == nullptr) {
        return;
    }

    HRESULT oleHr = OleInitialize(nullptr);
    const bool oleInit = oleHr == S_OK;
    CHECK(oleInit || oleHr == S_FALSE);

    Microsoft::WRL::ComPtr<IDataObject> savedClipboard;
    OleGetClipboard(&savedClipboard);

    Microsoft::WRL::ComPtr<IContextMenu> itemMenu;
    PCUITEMID_CHILD items[] = {fileChild};
    CHECK_HR(root->GetUIObjectOf(nullptr, 1, items, IID_IContextMenu, nullptr, reinterpret_cast<void**>(itemMenu.GetAddressOf())));

    HMENU popup = CreatePopupMenu();
    if (itemMenu != nullptr && popup != nullptr) {
        CHECK_HR(itemMenu->QueryContextMenu(popup, 0, 1, 0x7FFF, CMF_NORMAL));
        UINT state = 0;
        int copy = VerbOffset(itemMenu.Get(), popup, 1, "copy", &state);
        int open = VerbOffset(itemMenu.Get(), popup, 1, "open", nullptr);
        CHECK(copy >= 0);
        CHECK(open == 0);
        UINT def = GetMenuDefaultItem(popup, FALSE, 0);
        CHECK(def == 1);
        CHECK_HR(InvokeVerb(itemMenu.Get(), "copy", L"copy"));
    }
    DestroyMenu(popup);

    HMENU verbsOnly = CreatePopupMenu();
    Microsoft::WRL::ComPtr<IContextMenu> verbMenu;
    CHECK_HR(root->GetUIObjectOf(nullptr, 1, items, IID_IContextMenu, nullptr, reinterpret_cast<void**>(verbMenu.GetAddressOf())));
    if (verbMenu != nullptr && verbsOnly != nullptr) {
        CHECK_HR(verbMenu->QueryContextMenu(verbsOnly, 0, 1, 0x7FFF, CMF_DEFAULTONLY | CMF_VERBSONLY));
        CHECK(VerbOffset(verbMenu.Get(), verbsOnly, 1, "copy", nullptr) >= 0);
    }
    DestroyMenu(verbsOnly);

    HMENU defaultOnly = CreatePopupMenu();
    Microsoft::WRL::ComPtr<IContextMenu> defaultMenu;
    CHECK_HR(root->GetUIObjectOf(nullptr, 1, items, IID_IContextMenu, nullptr, reinterpret_cast<void**>(defaultMenu.GetAddressOf())));
    if (defaultMenu != nullptr && defaultOnly != nullptr) {
        CHECK_HR(defaultMenu->QueryContextMenu(defaultOnly, 0, 1, 0x7FFF, CMF_DEFAULTONLY));
        CHECK(VerbOffset(defaultMenu.Get(), defaultOnly, 1, "copy", nullptr) < 0);
        CHECK(VerbOffset(defaultMenu.Get(), defaultOnly, 1, "open", nullptr) == 0);
    }
    DestroyMenu(defaultOnly);

    Microsoft::WRL::ComPtr<IDataObject> copied;
    CHECK_HR(OleGetClipboard(&copied));
    if (copied != nullptr) {
        FORMATETC contents{static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_FILECONTENTS)), nullptr, DVASPECT_CONTENT, 0,
                           TYMED_ISTREAM};
        STGMEDIUM medium{};
        CHECK_HR(copied->GetData(&contents, &medium));
        if (medium.pstm != nullptr) {
            char byte = 0;
            ULONG read = 0;
            CHECK_HR(medium.pstm->Read(&byte, 1, &read));
            CHECK(read == 1 && byte == 'r');
            ReleaseStgMedium(&medium);
        }
        FORMATETC drop{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        STGMEDIUM hdrop{};
        CHECK_HR(copied->GetData(&drop, &hdrop));
        if (hdrop.hGlobal != nullptr) {
            wchar_t staged[MAX_PATH] = {};
            CHECK(DragQueryFileW(static_cast<HDROP>(hdrop.hGlobal), 0, staged, MAX_PATH) > 0);
            CHECK(FileByte(staged, 'r'));
            ReleaseStgMedium(&hdrop);
        }
    }

    std::wstring other = TempCobPath();
    CHECK_HR(WriteMem(other, {{"keep.txt", {'k'}}}));
    PIDLIST_ABSOLUTE otherPidl = nullptr;
    SFGAOF attrs = 0;
    Microsoft::WRL::ComPtr<IShellFolder> otherFolder;
    Microsoft::WRL::ComPtr<IPersistFolder> otherPersist;
    CHECK_HR(SHParseDisplayName(other.c_str(), nullptr, &otherPidl, 0, &attrs));
    CHECK_HR(CoCreateInstance(CLSID_CobFolder, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&otherFolder)));
    if (otherFolder != nullptr && otherPidl != nullptr) {
        CHECK_HR(otherFolder.As(&otherPersist));
    }
    if (otherPersist != nullptr) {
        CHECK_HR(otherPersist->Initialize(otherPidl));
        Microsoft::WRL::ComPtr<IContextMenu> otherMenu;
        CHECK_HR(otherFolder->CreateViewObject(nullptr, IID_PPV_ARGS(&otherMenu)));
        HMENU otherPopup = CreatePopupMenu();
        if (otherMenu != nullptr && otherPopup != nullptr) {
            CHECK_HR(otherMenu->QueryContextMenu(otherPopup, 0, 1, 0x7FFF, CMF_NORMAL));
            UINT pasteState = 0;
            CHECK(VerbOffset(otherMenu.Get(), otherPopup, 1, "paste", &pasteState) >= 0);
            CHECK((pasteState & MF_GRAYED) == 0);
            CHECK_HR(InvokeVerb(otherMenu.Get(), "paste", L"paste"));
        }
        DestroyMenu(otherPopup);
    }
    cob::Archive pasted;
    pasted.path = other;
    CHECK_HR(pasted.Reload());
    std::size_t rootIndex = pasted.FindKey("root.txt");
    std::size_t keepIndex = pasted.FindKey("keep.txt");
    CHECK(rootIndex != cob::npos);
    CHECK(keepIndex != cob::npos);
    if (rootIndex != cob::npos) {
        std::uint8_t byte = 0;
        std::size_t got = 0;
        CHECK_HR(pasted.ReadEntry(rootIndex, &byte, 1, 0, got));
        CHECK(got == 1 && byte == 'r');
    }

    CHECK_HR(OleSetClipboard(nullptr));
    Microsoft::WRL::ComPtr<IContextMenu> emptyMenu;
    CHECK_HR(dataFolder->CreateViewObject(nullptr, IID_PPV_ARGS(&emptyMenu)));
    HMENU emptyPopup = CreatePopupMenu();
    if (emptyMenu != nullptr && emptyPopup != nullptr) {
        CHECK_HR(emptyMenu->QueryContextMenu(emptyPopup, 0, 1, 0x7FFF, CMF_NORMAL));
        UINT pasteState = 0;
        CHECK(VerbOffset(emptyMenu.Get(), emptyPopup, 1, "paste", &pasteState) >= 0);
        CHECK((pasteState & MF_GRAYED) != 0);
    }
    DestroyMenu(emptyPopup);

    wchar_t tempDir[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, tempDir);
    wchar_t incoming[MAX_PATH] = {};
    GetTempFileNameW(tempDir, L"cbi", 0, incoming);
    HANDLE incomingFile = CreateFileW(incoming, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(incomingFile != INVALID_HANDLE_VALUE);
    if (incomingFile != INVALID_HANDLE_VALUE) {
        DWORD wrote = 0;
        WriteFile(incomingFile, "xy", 2, &wrote, nullptr);
        CloseHandle(incomingFile);
    }
    Microsoft::WRL::ComPtr<IDataObject> incomingData;
    CHECK_HR(FileDataObject(incoming, incomingData));
    if (incomingData != nullptr) {
        CHECK_HR(OleSetClipboard(incomingData.Get()));
    }
    Microsoft::WRL::ComPtr<IContextMenu> dataMenu;
    CHECK_HR(dataFolder->CreateViewObject(nullptr, IID_PPV_ARGS(&dataMenu)));
    HMENU dataPopup = CreatePopupMenu();
    if (dataMenu != nullptr && dataPopup != nullptr && incomingData != nullptr) {
        CHECK_HR(dataMenu->QueryContextMenu(dataPopup, 0, 1, 0x7FFF, CMF_NORMAL));
        UINT pasteState = 0;
        CHECK(VerbOffset(dataMenu.Get(), dataPopup, 1, "paste", &pasteState) >= 0);
        CHECK((pasteState & MF_GRAYED) == 0);
        CHECK_HR(InvokeVerb(dataMenu.Get(), "paste", L"paste"));
    }
    DestroyMenu(dataPopup);

    cob::Archive archive;
    archive.path = archivePath;
    CHECK_HR(archive.Reload());
    std::wstring incomingName = incoming;
    std::size_t slash = incomingName.find_last_of(L'\\');
    if (slash != std::wstring::npos) {
        incomingName.erase(0, slash + 1);
    }
    std::string incomingLeaf;
    for (wchar_t ch : incomingName) {
        incomingLeaf.push_back(static_cast<char>(ch));
    }
    std::string incomingKey = cob::NormalizeKey(std::string("data\\") + incomingLeaf);
    std::size_t incomingIndex = archive.FindKey(incomingKey);
    CHECK(incomingIndex != cob::npos);
    if (incomingIndex != cob::npos) {
        std::uint8_t bytes[2] = {};
        std::size_t got = 0;
        CHECK_HR(archive.ReadEntry(incomingIndex, bytes, 2, 0, got));
        CHECK(got == 2 && bytes[0] == 'x' && bytes[1] == 'y');
    }

    wchar_t conflictDir[MAX_PATH] = {};
    GetTempFileNameW(tempDir, L"cbc", 0, conflictDir);
    DeleteFileW(conflictDir);
    CreateDirectoryW(conflictDir, nullptr);
    std::wstring readme = std::wstring(conflictDir) + L"\\readme.txt";
    HANDLE readmeFile = CreateFileW(readme.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(readmeFile != INVALID_HANDLE_VALUE);
    if (readmeFile != INVALID_HANDLE_VALUE) {
        DWORD wrote = 0;
        WriteFile(readmeFile, "Z", 1, &wrote, nullptr);
        CloseHandle(readmeFile);
    }
    Microsoft::WRL::ComPtr<IDataObject> conflictData;
    CHECK_HR(FileDataObject(readme, conflictData));
    if (conflictData != nullptr) {
        CHECK_HR(OleSetClipboard(conflictData.Get()));
    }
    PromptWatch watch;
    HANDLE watcher = CreateThread(nullptr, 0, WatchReplacePrompt, &watch, 0, nullptr);
    Microsoft::WRL::ComPtr<IContextMenu> conflictMenu;
    CHECK_HR(dataFolder->CreateViewObject(nullptr, IID_PPV_ARGS(&conflictMenu)));
    HMENU conflictPopup = CreatePopupMenu();
    if (conflictMenu != nullptr && conflictPopup != nullptr && conflictData != nullptr) {
        CHECK_HR(conflictMenu->QueryContextMenu(conflictPopup, 0, 1, 0x7FFF, CMF_NORMAL));
        CHECK_HR(InvokeVerb(conflictMenu.Get(), "paste", L"paste"));
    }
    DestroyMenu(conflictPopup);
    InterlockedExchange(&watch.stop, 1);
    if (watcher != nullptr) {
        WaitForSingleObject(watcher, 3000);
        CloseHandle(watcher);
    }
    CHECK(watch.seen != 0);
    archive.Reload();
    std::size_t readmeIndex = archive.FindKey("data\\readme.txt");
    CHECK(readmeIndex != cob::npos);
    if (readmeIndex != cob::npos) {
        std::uint8_t bytes[2] = {};
        std::size_t got = 0;
        CHECK_HR(archive.ReadEntry(readmeIndex, bytes, 2, 0, got));
        CHECK(got == 2 && bytes[0] == 'h' && bytes[1] == 'i');
    }
    conflictData.Reset();
    conflictMenu.Reset();
    DeleteFileW(readme.c_str());
    RemoveDirectoryW(conflictDir);

    if (savedClipboard != nullptr) {
        OleSetClipboard(savedClipboard.Get());
    } else {
        OleSetClipboard(nullptr);
    }
    savedClipboard.Reset();
    copied.Reset();
    incomingData.Reset();
    itemMenu.Reset();
    verbMenu.Reset();
    defaultMenu.Reset();
    emptyMenu.Reset();
    dataMenu.Reset();
    otherPersist.Reset();
    otherFolder.Reset();
    CoTaskMemFree(otherPidl);
    DeleteFileW(incoming);
    DeleteFileW(other.c_str());
    if (oleInit) {
        OleUninitialize();
    }
}

void TestShellSmoke()
{
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    wchar_t* slash = wcsrchr(exe, L'\\');
    CHECK(slash != nullptr);
    if (slash == nullptr) {
        return;
    }
    *(slash + 1) = 0;
    wcscat_s(exe, L"iicobflr.dll");
    HMODULE dll = LoadLibraryW(exe);
    CHECK(dll != nullptr);
    if (dll == nullptr) {
        printf("shell smoke skipped, DLL missing: %ls\n", exe);
        return;
    }

    using GetClassFn = HRESULT(STDAPICALLTYPE*)(REFCLSID, REFIID, LPVOID*);
    auto getClass = reinterpret_cast<GetClassFn>(GetProcAddress(dll, "DllGetClassObject"));
    CHECK(getClass != nullptr);

    std::wstring path = TempCobPath();
    HRESULT writeHr = WriteMem(path, {
        {"root.txt", {'r'}},
        {"data\\readme.txt", {'h', 'i'}},
        {"data\\gfx\\ship.shp", {'s'}},
    });
    CHECK(SUCCEEDED(writeHr));

    HRESULT coHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool coInit = coHr == S_OK || coHr == S_FALSE;
    CHECK(coInit || coHr == RPC_E_CHANGED_MODE);

    if (getClass != nullptr && SUCCEEDED(writeHr)) {
        Microsoft::WRL::ComPtr<IClassFactory> factory;
        Microsoft::WRL::ComPtr<IShellFolder> folder;
        Microsoft::WRL::ComPtr<IPersistFolder> persist;
        Microsoft::WRL::ComPtr<IPersistFolder2> persist2;
        Microsoft::WRL::ComPtr<IEnumIDList> enumerator;
        Microsoft::WRL::ComPtr<IShellFolder> sub;
        Microsoft::WRL::ComPtr<IEnumIDList> subEnum;
        Microsoft::WRL::ComPtr<IDataObject> dataObject;
        PIDLIST_ABSOLUTE pidl = nullptr;

        CHECK_HR(getClass(CLSID_CobFolder, IID_PPV_ARGS(&factory)));
        if (factory != nullptr) {
            CHECK_HR(factory->CreateInstance(nullptr, IID_PPV_ARGS(&folder)));
        }
        if (folder != nullptr) {
            CHECK_HR(folder.As(&persist));
        }
        if (persist != nullptr) {
            SFGAOF attrs = 0;
            CHECK_HR(SHParseDisplayName(path.c_str(), nullptr, &pidl, 0, &attrs));
        }
        if (persist != nullptr && pidl != nullptr) {
            CHECK_HR(persist->Initialize(pidl));
            CHECK_HR(folder.As(&persist2));
        }
        if (persist2 != nullptr) {
            PIDLIST_ABSOLUTE current = nullptr;
            CHECK_HR(persist2->GetCurFolder(&current));
            CHECK(current != nullptr);
            CoTaskMemFree(current);
            CHECK_HR(folder->EnumObjects(nullptr, SHCONTF_FOLDERS | SHCONTF_NONFOLDERS, &enumerator));
        }

        PITEMID_CHILD dataPidl = nullptr;
        PITEMID_CHILD filePidl = nullptr;
        if (enumerator != nullptr) {
            PITEMID_CHILD child = nullptr;
            ULONG fetched = 0;
            int count = 0;
            while (enumerator->Next(1, &child, &fetched) == S_OK && child != nullptr) {
                std::wstring leaf;
                bool isDir = false;
                CHECK(arch::TryDecode(child, leaf, isDir));
                if (isDir && _wcsicmp(leaf.c_str(), L"data") == 0 && dataPidl == nullptr) {
                    dataPidl = child;
                } else if (!isDir && _wcsicmp(leaf.c_str(), L"root.txt") == 0 && filePidl == nullptr) {
                    filePidl = child;
                } else {
                    CoTaskMemFree(child);
                }
                ++count;
            }
            CHECK(count == 2);
        }
        CHECK(dataPidl != nullptr);
        CHECK(filePidl != nullptr);

        if (folder != nullptr && filePidl != nullptr) {
            PCUITEMID_CHILD items[] = {filePidl};
            CHECK_HR(folder->GetUIObjectOf(nullptr, 1, items, IID_IDataObject, nullptr,
                                          reinterpret_cast<void**>(dataObject.GetAddressOf())));
        }
        if (dataObject != nullptr) {
            FORMATETC descriptor{static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_FILEDESCRIPTORW)), nullptr,
                                 DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
            STGMEDIUM medium{};
            CHECK_HR(dataObject->GetData(&descriptor, &medium));
            if (medium.hGlobal != nullptr) {
                auto* group = static_cast<FILEGROUPDESCRIPTORW*>(GlobalLock(medium.hGlobal));
                CHECK(group != nullptr && group->cItems == 1);
                if (group != nullptr && group->cItems == 1) {
                    CHECK(_wcsicmp(group->fgd[0].cFileName, L"root.txt") == 0);
                    CHECK(group->fgd[0].nFileSizeLow == 1);
                }
                if (group != nullptr) {
                    GlobalUnlock(medium.hGlobal);
                }
                ReleaseStgMedium(&medium);
            }

            FORMATETC contents{static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_FILECONTENTS)), nullptr,
                               DVASPECT_CONTENT, 0, TYMED_ISTREAM};
            STGMEDIUM streamMedium{};
            CHECK_HR(dataObject->GetData(&contents, &streamMedium));
            if (streamMedium.pstm != nullptr) {
                char byte = 0;
                ULONG read = 0;
                CHECK_HR(streamMedium.pstm->Read(&byte, 1, &read));
                CHECK(read == 1 && byte == 'r');
                ReleaseStgMedium(&streamMedium);
            }
        }

        if (folder != nullptr && filePidl != nullptr) {
            PCUITEMID_CHILD items[] = {filePidl};
            Microsoft::WRL::ComPtr<IQueryAssociations> assoc;
            CHECK_HR(folder->GetUIObjectOf(nullptr, 1, items, IID_IQueryAssociations, nullptr,
                                          reinterpret_cast<void**>(assoc.GetAddressOf())));
            if (assoc != nullptr) {
                wchar_t handler[64] = {};
                DWORD chars = 64;
                CHECK_HR(assoc->GetString(0, ASSOCSTR_SHELLEXTENSION, L"{8895b1c6-b41f-4c1c-a562-0d564250836f}", handler,
                                         &chars));
                CHECK(handler[0] == L'{');
            }
            Microsoft::WRL::ComPtr<IShellFolder2> details;
            CHECK_HR(folder.As(&details));
            if (details != nullptr) {
                VARIANT extension{};
                CHECK_HR(details->GetDetailsEx(filePidl, &PKEY_FileExtension, &extension));
                CHECK(extension.vt == VT_BSTR && extension.bstrVal != nullptr && _wcsicmp(extension.bstrVal, L".txt") == 0);
                VariantClear(&extension);
                VARIANT name{};
                CHECK_HR(details->GetDetailsEx(filePidl, &PKEY_FileName, &name));
                CHECK(name.vt == VT_BSTR && name.bstrVal != nullptr && _wcsicmp(name.bstrVal, L"root.txt") == 0);
                VariantClear(&name);
            }
            Microsoft::WRL::ComPtr<IStream> stream;
            CHECK_HR(folder->GetUIObjectOf(nullptr, 1, items, IID_IStream, nullptr,
                                          reinterpret_cast<void**>(stream.GetAddressOf())));
            if (stream != nullptr) {
                Microsoft::WRL::ComPtr<IStream> clone;
                CHECK_HR(stream->Clone(&clone));
                char copied = 0;
                ULONG read = 0;
                if (clone != nullptr) {
                    CHECK_HR(clone->Read(&copied, 1, &read));
                    CHECK(read == 1 && copied == 'r');
                }
                char original = 0;
                read = 0;
                CHECK_HR(stream->Read(&original, 1, &read));
                CHECK(read == 1 && original == 'r');
            }
        }

        if (folder != nullptr && dataPidl != nullptr) {
            CHECK_HR(folder->BindToObject(dataPidl, nullptr, IID_PPV_ARGS(&sub)));
        }
        if (sub != nullptr) {
            CHECK_HR(sub->EnumObjects(nullptr, SHCONTF_FOLDERS | SHCONTF_NONFOLDERS | SHCONTF_STORAGE, &subEnum));
        }
        bool sawReadme = false;
        bool sawGfx = false;
        if (subEnum != nullptr) {
            PITEMID_CHILD child = nullptr;
            ULONG fetched = 0;
            while (subEnum->Next(1, &child, &fetched) == S_OK && child != nullptr) {
                std::wstring leaf;
                bool isDir = false;
                CHECK(arch::TryDecode(child, leaf, isDir));
                if (!isDir && _wcsicmp(leaf.c_str(), L"readme.txt") == 0) {
                    sawReadme = true;
                }
                if (isDir && _wcsicmp(leaf.c_str(), L"gfx") == 0) {
                    sawGfx = true;
                }
                CoTaskMemFree(child);
            }
        }
        CHECK(sawReadme);
        CHECK(sawGfx);

        if (factory != nullptr && pidl != nullptr && dataPidl != nullptr) {
            PIDLIST_ABSOLUTE nested = ILCombine(pidl, dataPidl);
            CHECK(nested != nullptr);
            Microsoft::WRL::ComPtr<IShellFolder> reopened;
            Microsoft::WRL::ComPtr<IPersistFolder> nestedPersist;
            Microsoft::WRL::ComPtr<IEnumIDList> nestedEnum;
            if (nested != nullptr) {
                CHECK_HR(factory->CreateInstance(nullptr, IID_PPV_ARGS(&reopened)));
            }
            if (reopened != nullptr) {
                CHECK_HR(reopened.As(&nestedPersist));
            }
            if (nestedPersist != nullptr) {
                CHECK_HR(nestedPersist->Initialize(nested));
                CHECK_HR(reopened->EnumObjects(nullptr, SHCONTF_FOLDERS | SHCONTF_NONFOLDERS, &nestedEnum));
            }
            bool nestedReadme = false;
            bool nestedGfx = false;
            bool nestedRoot = false;
            if (nestedEnum != nullptr) {
                PITEMID_CHILD child = nullptr;
                ULONG fetched = 0;
                while (nestedEnum->Next(1, &child, &fetched) == S_OK && child != nullptr) {
                    std::wstring leaf;
                    bool isDir = false;
                    CHECK(arch::TryDecode(child, leaf, isDir));
                    if (!isDir && _wcsicmp(leaf.c_str(), L"readme.txt") == 0) {
                        nestedReadme = true;
                    }
                    if (isDir && _wcsicmp(leaf.c_str(), L"gfx") == 0) {
                        nestedGfx = true;
                    }
                    if (!isDir && _wcsicmp(leaf.c_str(), L"root.txt") == 0) {
                        nestedRoot = true;
                    }
                    CoTaskMemFree(child);
                }
            }
            CHECK(nestedReadme);
            CHECK(nestedGfx);
            CHECK(!nestedRoot);
            nestedEnum.Reset();
            nestedPersist.Reset();
            reopened.Reset();
            CoTaskMemFree(nested);
        }

        if (folder != nullptr && sub != nullptr && filePidl != nullptr) {
            TestClipboardVerbs(folder.Get(), sub.Get(), filePidl, path);
        }

        CoTaskMemFree(dataPidl);
        CoTaskMemFree(filePidl);
        CoTaskMemFree(pidl);
        dataObject.Reset();
        subEnum.Reset();
        sub.Reset();
        enumerator.Reset();
        persist2.Reset();
        persist.Reset();
        folder.Reset();
        factory.Reset();
    }

    if (coInit) {
        CoUninitialize();
    }
    FreeLibrary(dll);
    DeleteFileW(path.c_str());
}

} // namespace

int wmain()
{
    TestRoundTrip();
    TestLeadingSlashAndCase();
    TestLastEntryRunsToEof();
    TestAddReplaceDelete();
    TestNameLimit();
    TestRename();
    TestEmptyAndReject();
    TestExtractTree();
    TestShellSmoke();
    if (g_fails == 0) {
        printf("ok\n");
        return 0;
    }
    printf("%d failed\n", g_fails);
    return 1;
}
