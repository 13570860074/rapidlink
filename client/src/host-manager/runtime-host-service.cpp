#include "runtime-host-service.h"
#include "FHostRegistry.h"

std::string RuntimeHostService::readHostsJson(const std::string &domain) const
{
	return rapidlink::readLiveHostsJson(domain);
}
