#ifndef FWIN_THREAD_DISPATCH_H
#define FWIN_THREAD_DISPATCH_H

#ifdef _WIN32

#include <windows.h>
#include <atomic>
#include <functional>
#include <mutex>
#include "thread-dispatch.h"

namespace rapidlink
{

	/** Windows UI 线程任务派发器（基于 HWND_MESSAGE + PostMessage） */
	class FWinThreadDispatch : public FThreadDispatch
	{
	public:
		FWinThreadDispatch();
		~FWinThreadDispatch() override;

		bool start(std::function<void()> handler) override;
		void stop() override;
		void wakeup() override;

		static LRESULT CALLBACK WndProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam);

	private:
		std::mutex m_mtx;
		HWND m_hMsgWnd;
		HINSTANCE m_module;
		std::function<void()> m_handler;
		std::atomic_bool m_wakeupPending;
	};
} // namespace rapidlink

#endif

#endif
