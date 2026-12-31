#include "windows-thread-dispatch.h"

#ifdef _WIN32
#include <cassert>
#include <chrono>
#include <utility>

namespace rapidlink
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
            if (::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                         GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                     reinterpret_cast<LPCWSTR>(&currentModuleHandle), &module))
            {
                return module;
            }
            return NULL;
        }
    } // namespace

    FWinThreadDispatch::FWinThreadDispatch()
        : m_hMsgWnd(NULL), m_module(NULL), m_ownerThreadId(0U), m_retryPending(false), m_stopping(false),
          m_wakeupPending(false)
    {
    }

    FWinThreadDispatch::~FWinThreadDispatch()
    {
        this->stop();
    }

    bool FWinThreadDispatch::start(std::function<void()> handler)
    {
        {
            std::lock_guard<std::mutex> lock(this->m_mtx);
            if (this->m_hMsgWnd != NULL)
            {
                return this->m_ownerThreadId == ::GetCurrentThreadId();
            }
        }
        if (!handler)
        {
            return false;
        }

        // 注册与注销由同一实例负责，不能复用其他模块或上次加载遗留的窗口过程。
        WNDCLASSEXW wc = {};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = &FWinThreadDispatch::WndProc;
        wc.hInstance = currentModuleHandle();
        wc.lpszClassName = FWinThreadDispatch_CLASS;
        if (wc.hInstance == NULL || ::RegisterClassExW(&wc) == 0)
        {
            return false;
        }
        HWND wnd = ::CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, wc.hInstance, NULL);
        if (wnd == NULL)
        {
            ::UnregisterClassW(FWinThreadDispatch_CLASS, wc.hInstance);
            return false;
        }

        ::SetLastError(ERROR_SUCCESS);
        if (::SetWindowLongPtrW(wnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this)) == 0 &&
            ::GetLastError() != ERROR_SUCCESS)
        {
            ::DestroyWindow(wnd);
            ::UnregisterClassW(FWinThreadDispatch_CLASS, wc.hInstance);
            return false;
        }

        this->m_handler = std::move(handler);
        this->m_wakeupPending.store(false);
        {
            std::lock_guard<std::mutex> lock(this->m_mtx);
            this->m_module = wc.hInstance;
            this->m_hMsgWnd = wnd;
            this->m_ownerThreadId = ::GetCurrentThreadId();
            this->m_retryPending = false;
            this->m_stopping = false;
        }
        return true;
    }

    void FWinThreadDispatch::stop()
    {
        HWND wnd = NULL;
        HINSTANCE module = NULL;
        std::thread retryThread;
        {
            std::lock_guard<std::mutex> lock(this->m_mtx);
            if (this->m_hMsgWnd == NULL && this->m_module == NULL && !this->m_retryThread.joinable())
            {
                this->m_wakeupPending.store(false);
                return;
            }
            // Release 防御：禁止跨线程销毁消息窗口并保留原线程所有权。
            if (this->m_hMsgWnd != NULL && this->m_ownerThreadId != ::GetCurrentThreadId())
            {
                assert(false && "FWinThreadDispatch::stop must run on owner thread");
                return;
            }
            this->m_stopping = true;
            this->m_retryPending = false;
            wnd = this->m_hMsgWnd;
            this->m_hMsgWnd = NULL;
            module = this->m_module;
            this->m_module = NULL;
            this->m_ownerThreadId = 0U;
            retryThread = std::move(this->m_retryThread);
        }
        // 释放 m_mtx 后再唤醒并等待补唤醒线程退出，确保无锁反转且可安全卸载 DLL。
        this->m_retryCv.notify_all();
        if (retryThread.joinable())
        {
            retryThread.join();
        }
        this->m_wakeupPending.store(false);
        this->m_handler = nullptr;
        if (wnd != NULL)
        {
            ::SetWindowLongPtrW(wnd, GWLP_USERDATA, 0);
            ::DestroyWindow(wnd);
        }
        if (module != NULL)
        {
            ::UnregisterClassW(FWinThreadDispatch_CLASS, module);
        }
    }

    void FWinThreadDispatch::retryLoop()
    {
        std::unique_lock<std::mutex> lock(this->m_mtx);
        unsigned int delayMs = 1U;
        while (!this->m_stopping)
        {
            this->m_retryCv.wait(lock, [this]() { return this->m_stopping || this->m_retryPending; });
            if (this->m_stopping)
            {
                break;
            }
            if (this->m_retryCv.wait_for(lock, std::chrono::milliseconds(delayMs),
                                         [this]() { return this->m_stopping; }))
            {
                break;
            }
            if (this->m_hMsgWnd == NULL)
            {
                this->m_retryPending = false;
                this->m_wakeupPending.store(false);
                delayMs = 1U;
                continue;
            }
            ::SetLastError(ERROR_SUCCESS);
            if (::PostMessageW(this->m_hMsgWnd, WM_FWinThreadDispatch_INVOKE, 0, 0))
            {
                this->m_retryPending = false;
                delayMs = 1U;
                continue;
            }
            if (::GetLastError() != ERROR_NOT_ENOUGH_QUOTA)
            {
                this->m_retryPending = false;
                this->m_wakeupPending.store(false);
                delayMs = 1U;
                continue;
            }
            if (delayMs < 16U)
            {
                delayMs *= 2U;
            }
        }
    }

    void FWinThreadDispatch::wakeup()
    {
        // 原子去重：主线程尚未消费前合并并发唤醒，减少 PostMessageW 系统调用
        if (this->m_wakeupPending.exchange(true))
        {
            return;
        }
        std::lock_guard<std::mutex> lock(this->m_mtx);
        if (this->m_hMsgWnd == NULL || this->m_stopping)
        {
            this->m_wakeupPending.store(false);
            return;
        }
        ::SetLastError(ERROR_SUCCESS);
        if (::PostMessageW(this->m_hMsgWnd, WM_FWinThreadDispatch_INVOKE, 0, 0))
        {
            return;
        }
        if (::GetLastError() != ERROR_NOT_ENOUGH_QUOTA)
        {
            this->m_wakeupPending.store(false);
            return;
        }
        // 队列配额耗尽时保留 m_wakeupPending 合并后续唤醒，按需启动后台补唤醒线程。
        this->m_retryPending = true;
        if (!this->m_retryThread.joinable())
        {
            try
            {
                this->m_retryThread = std::thread(&FWinThreadDispatch::retryLoop, this);
            }
            catch (...)
            {
                this->m_retryPending = false;
                this->m_wakeupPending.store(false);
            }
        }
        else
        {
            this->m_retryCv.notify_one();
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
                std::function<void()> handler = self->m_handler;
                if (handler)
                {
                    try
                    {
                        handler();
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
} // namespace rapidlink

#endif
