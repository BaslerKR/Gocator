#pragma once

#include <memory>
#include <string>

#include <GoPxLSdk/GoJson.h>

#include "Internal/GocatorConnection.h"

namespace gocator
{

class GocatorResourceClient
{
public:
    explicit GocatorResourceClient(GocatorConnection& connection);

    GoPxLSdk::GoJson read(const std::string& path);
    void update(const std::string& path, const GoPxLSdk::GoJson& payload);
    void call(const std::string& path, const GoPxLSdk::GoJson& payload);

    GoPxLSdk::GoJson schema(const std::string& path);
    GoPxLSdk::GoJson data(const std::string& path);
    void setJson(const std::string& path, const GoPxLSdk::GoJson& patch);

    /** @brief The managed (shared, cached) resource for @p path; subscribing it makes remote
     *         changes refresh the cache that schema()/data() read. */
    std::shared_ptr<GoPxLSdk::GoResource> managedResource(const std::string& path);
    /** @brief Drops the cached data and schema of the managed resource at @p path. */
    void invalidateCache(const std::string& path);

private:
    GocatorConnection& connection_;
};

} // namespace gocator
