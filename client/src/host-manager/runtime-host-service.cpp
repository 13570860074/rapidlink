#include "runtime-host-service.h"
#include "FHostRegistry.h"

std::string RuntimeHostService::readHostsJson() const
{
	return rapidlink::readLiveHostsJson();
}
