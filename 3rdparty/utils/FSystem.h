#ifndef FSYSTEM_H
#define FSYSTEM_H

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif
#include <cstdint>

class FSystem
{
public:
	/** 获得进程 id */
	static uint32_t GetCurrentProcessId()
	{
#ifdef _WIN32
		return static_cast<uint32_t>(::GetCurrentProcessId());
#else
		return static_cast<uint32_t>(::getpid());
#endif
	}
};

#endif
