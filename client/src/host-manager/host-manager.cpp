#include "host-manager.h"
#include "host-registry/host-registry-reader.h"

std::string HostManager::runHostAppsString() const
{
    return rapidlink::serializeHostListJson(rapidlink::listLiveHosts(), rapidlink::HostFieldOrder::ClientList);
}

std::string HostManager::emptyHostsJson()
{
    return rapidlink::serializeHostListJson({});
}
