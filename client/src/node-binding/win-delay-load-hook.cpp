#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <delayimp.h>
#include <cstring>

namespace
{
	/** Electron 的可执行文件可以改名，延迟加载时从当前宿主解析 Node 导出。 */
	FARPROC WINAPI resolveNodeModule(unsigned int event, PDelayLoadInfo info)
	{
		if (event != dliNotePreLoadLibrary || _stricmp(info->szDll, "node.exe") != 0)
		{
			return nullptr;
		}
		HMODULE module = ::GetModuleHandleW(L"libnode.dll");
		return reinterpret_cast<FARPROC>(module != nullptr ? module : ::GetModuleHandleW(nullptr));
	}
}

decltype(__pfnDliNotifyHook2) __pfnDliNotifyHook2 = resolveNodeModule;
