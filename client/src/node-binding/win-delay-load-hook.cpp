#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#define PSAPI_VERSION 2
#include <windows.h>
#include <delayimp.h>
#include <psapi.h>
#include <cstring>
#include <vector>

namespace
{
    bool exportsNodeApi(HMODULE module)
    {
        return module != nullptr && ::GetProcAddress(module, "napi_get_version") != nullptr;
    }

    /** Electron 或嵌入 Node 的宿主可执行文件可改名，按已知模块名及已加载模块解析 Node-API 导出。 */
    FARPROC WINAPI resolveNodeModule(unsigned int event, PDelayLoadInfo info)
    {
        if (event != dliNotePreLoadLibrary || info == nullptr || info->szDll == nullptr ||
            _stricmp(info->szDll, "node.exe") != 0)
        {
            return nullptr;
        }

        const wchar_t *knownNames[] = {L"node.exe", L"node.dll", L"libnode.dll"};
        for (const wchar_t *name : knownNames)
        {
            HMODULE module = ::GetModuleHandleW(name);
            if (exportsNodeApi(module))
            {
                return reinterpret_cast<FARPROC>(module);
            }
        }

        HMODULE hostExe = ::GetModuleHandleW(nullptr);
        if (exportsNodeApi(hostExe))
        {
            return reinterpret_cast<FARPROC>(hostExe);
        }

        DWORD needed = 0;
        const HANDLE process = ::GetCurrentProcess();
        if (::K32EnumProcessModules(process, nullptr, 0, &needed) && needed >= sizeof(HMODULE))
        {
            std::vector<HMODULE> modules(needed / sizeof(HMODULE));
            if (::K32EnumProcessModules(process, modules.data(), needed, &needed))
            {
                const size_t count = needed / sizeof(HMODULE);
                for (size_t i = 0; i < count && i < modules.size(); ++i)
                {
                    if (exportsNodeApi(modules[i]))
                    {
                        return reinterpret_cast<FARPROC>(modules[i]);
                    }
                }
            }
        }

        return reinterpret_cast<FARPROC>(hostExe);
    }
} // namespace

decltype(__pfnDliNotifyHook2) __pfnDliNotifyHook2 = resolveNodeModule;
