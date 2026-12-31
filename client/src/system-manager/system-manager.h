#pragma once

#ifdef RAPIDLINK_CLIENT_NODE
#include "node-binding/uv-dispatch.h"
#else
#include "external-loop.h"
#endif

class SystemManager
{
  public:
#ifndef RAPIDLINK_CLIENT_NODE
    SystemManager(runtime_wakeup_callback_t wake, void *user) : m_dispatch(wake, user) {}
#endif
    ThreadDispatchService *threadDispatchService() { return &m_dispatch; }

  private:
    ThreadDispatchService m_dispatch;
};
