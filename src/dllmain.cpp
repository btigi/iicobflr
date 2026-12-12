#include "CobStore.cpp"

#include "CobGuids.h"
#include "Host.h"
#include "ModuleApi.h"

#include <memory>

namespace {

const wchar_t* kExtensions[] = {L".cob", nullptr};

std::unique_ptr<arch::Archive> CreateCobArchive()
{
    return std::make_unique<cob::ShellArchive>();
}

void InstallHost()
{
    arch::HostSpec spec;
    spec.folderClsid = &CLSID_CobFolder;
    spec.handlerClsid = &CLSID_CobFileExt;
    spec.extensions = kExtensions;
    spec.progId = L"CobArchive";
    spec.friendlyName = L"COB Archive";
    spec.menuHandlerKey = L"CobExtract";
    spec.canWrite = true;
    spec.nameTooLong = L"That name does not fit in a COB path. Names are limited to 50 bytes.";
    spec.invalidName = L"That name is not valid in a COB archive.";
    spec.skipMessage = L"Some files were not added. A COB path must fit in 50 Latin-1 bytes.";
    spec.create = CreateCobArchive;
    arch::SetHost(spec);
}

struct HostInit {
    HostInit() { InstallHost(); }
};

HostInit g_hostInit;

} // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) {
        InstallHost();
        arch::OnAttach(module);
    }
    return TRUE;
}

STDAPI DllGetClassObject(REFCLSID clsid, REFIID riid, void** ppv)
{
    return arch::GetClassObject(clsid, riid, ppv);
}

STDAPI DllCanUnloadNow()
{
    return arch::CanUnloadNow();
}

STDAPI DllRegisterServer()
{
    return arch::RegisterServer();
}

STDAPI DllUnregisterServer()
{
    return arch::UnregisterServer();
}
