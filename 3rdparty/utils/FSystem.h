#ifndef FSYSTEM_H
#define FSYSTEM_H

#if WIN32
#include <windows.h>
#include <atltypes.h>
#else
#include <unistd.h>
#endif
#include <cstdint>
#include <string>
#include <vector>

class FSystem
{
public:
	/** 获得进程 id */
	static uint32_t GetCurrentProcessId()
	{
		uint32_t processId = 0U;
#ifdef _WIN32
		processId = static_cast<uint32_t>(::GetCurrentProcessId());
#else
		processId = static_cast<uint32_t>(::getpid());
#endif
		return processId;
	}
};

/** windows */
#if WIN32

class FWindowsSystem : public FSystem
{
public:
	/** 获得所有窗口 */
	static BOOL CALLBACK EnumWindowsProc(HWND hwnd, LPARAM lParam)
	{
		std::vector<HWND> *pListWindows = (std::vector<HWND> *)lParam;
		pListWindows->push_back(hwnd);
		return TRUE;
	}
	static std::vector<HWND> GetWindows(HWND _Hwnd = NULL)
	{
		std::vector<HWND> ListWindows;

		// 枚举所有窗口
		if (_Hwnd == NULL)
		{
			::EnumWindows(EnumWindowsProc, (__int64)&ListWindows);
		}
		else
		{
			::EnumChildWindows(_Hwnd, EnumWindowsProc, (__int64)&ListWindows);
		}

		return ListWindows;
	}

	/** 获得窗口名称 */
	static std::wstring GetWindowName(HWND _Hwnd)
	{
		std::wstring String;

		do
		{
			wchar_t *pName = new wchar_t[1024];
			::GetWindowTextW(_Hwnd, pName, 1024);
			String = std::wstring(pName);
			delete pName;

		} while (false);

		return String;
	}

	/** 获得窗口尺寸 */
	static CSize GetWindowSize(HWND _Hwnd)
	{
		CRect Rect;
		::GetWindowRect(_Hwnd, Rect);

		return CSize(Rect.right - Rect.left, Rect.bottom - Rect.top);
	}

	/** 获得窗口Rect */
	static CRect GetWindowRect(HWND _Hwnd)
	{
		CRect Rect;
		::GetWindowRect(_Hwnd, Rect);
		return Rect;
	}

	/** 获得窗口类名 */
	static std::wstring GetHwndClassName(HWND _Hwnd)
	{
		std::wstring String;

		do
		{
			wchar_t *pName = new wchar_t[1024];
			::GetClassNameW(_Hwnd, pName, 1024);
			String = std::wstring(pName);
			delete pName;

		} while (false);

		return String;
	}

	/** 窗口前置 */
	static void SetForegroundWindow(HWND _Hwnd)
	{
		DWORD CurId = ::GetCurrentThreadId();
		DWORD ForId = ::GetWindowThreadProcessId(::GetForegroundWindow(), NULL);
		::AttachThreadInput(ForId, CurId, TRUE);
		::SetForegroundWindow(_Hwnd);
		::AttachThreadInput(ForId, CurId, FALSE);
	}
};

#endif

/** macos */
#if __APPLE__

class FMacosSystem : public FSystem
{
public:
};

#endif

#endif
