#include "windows-thread-dispatch.h"

#ifdef _WIN32

namespace runtime
{

namespace
{
	/** 跨线程投递到隐藏消息窗口的自定义唤醒消息号 */
	const UINT WM_FWinThreadDispatch_INVOKE = WM_USER + 0x101;
	const wchar_t *FWinThreadDispatch_CLASS = L"FWinThreadDispatch_MsgWnd";

	/** 获取当前函数所在 DLL/EXE 的模块句柄（兼容静态链接与动态库场景） */
	HINSTANCE currentModuleHandle()
	{
		HMODULE module = NULL;
		if (::GetModuleHandleExW(
				GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
				reinterpret_cast<LPCWSTR>(&currentModuleHandle),
				&module))
		{
			return module;
		}
		return ::GetModuleHandleW(NULL);
	}

	/** 确保仅消息窗口类已在当前模块注册 */
	bool ensureClassRegistered()
	{
		static bool s_registered = false;
		if (s_registered)
		{
			return true;
		}
		WNDCLASSEXW wc = {};
		wc.cbSize = sizeof(wc);
		wc.lpfnWndProc = &FWinThreadDispatch::WndProc;
		wc.hInstance = currentModuleHandle();
		wc.lpszClassName = FWinThreadDispatch_CLASS;
		ATOM atom = ::RegisterClassExW(&wc);
		if (atom == 0 && ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
		{
			return false;
		}
		s_registered = true;
		return true;
	}
}

FWinThreadDispatch::FWinThreadDispatch()
	: m_hMsgWnd(NULL), m_wakeupPending(false)
{
}

FWinThreadDispatch::~FWinThreadDispatch()
{
	this->stop();
}

bool FWinThreadDispatch::start(std::function<void()> handler)
{
	if (this->m_hMsgWnd != NULL)
	{
		return true;
	}
	if (!handler || !ensureClassRegistered())
	{
		return false;
	}

	// 在调用线程（宿主 UI 主线程）创建 HWND_MESSAGE 隐藏窗口以挂载到该线程的消息队列
	this->m_handler = std::move(handler);
	this->m_hMsgWnd = ::CreateWindowExW(0, FWinThreadDispatch_CLASS, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, currentModuleHandle(), NULL);
	if (this->m_hMsgWnd == NULL)
	{
		this->m_handler = nullptr;
		return false;
	}

	::SetWindowLongPtrW(this->m_hMsgWnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
	return true;
}

void FWinThreadDispatch::stop()
{
	HWND wnd = NULL;
	{
		std::lock_guard<std::mutex> lock(this->m_mtx);
		wnd = this->m_hMsgWnd;
		this->m_hMsgWnd = NULL;
	}
	if (wnd == NULL)
	{
		return;
	}
	::DestroyWindow(wnd);
	this->m_handler = nullptr;
}

void FWinThreadDispatch::wakeup()
{
	// 原子去重：主线程尚未消费前合并并发唤醒，减少 PostMessageW 系统调用
	if (this->m_wakeupPending.exchange(true))
	{
		return;
	}
	std::lock_guard<std::mutex> lock(this->m_mtx);
	if (this->m_hMsgWnd == NULL || !::PostMessageW(this->m_hMsgWnd, WM_FWinThreadDispatch_INVOKE, 0, 0))
	{
		this->m_wakeupPending.store(false);
	}
}

/** 隐藏消息窗口过程：在主线程消息泵收到唤醒消息时先清标志再排空任务队列 */
LRESULT CALLBACK FWinThreadDispatch::WndProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
	if (uMsg == WM_FWinThreadDispatch_INVOKE)
	{
		auto *self = reinterpret_cast<FWinThreadDispatch *>(::GetWindowLongPtrW(hWnd, GWLP_USERDATA));
		if (self != NULL)
		{
			self->m_wakeupPending.store(false);
			if (self->m_handler)
			{
				try
				{
					self->m_handler();
				}
				catch (...)
				{
				}
			}
		}
		return 0;
	}
	return ::DefWindowProcW(hWnd, uMsg, wParam, lParam);
}
} // namespace runtime


#endif
