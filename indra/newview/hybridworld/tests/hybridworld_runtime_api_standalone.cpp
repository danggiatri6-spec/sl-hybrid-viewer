#include "../hybridworld_runtime_api.h"

#include <utility>

namespace hybridworld
{

HybridWorldRuntimeApi::HybridWorldRuntimeApi(std::string https_origin)
    : mHttpsOrigin(std::move(https_origin))
{
}

HybridWorldRuntimeApi::~HybridWorldRuntimeApi() = default;

bool HybridWorldRuntimeApi::isConfigured() const
{
    return false;
}

bool HybridWorldRuntimeApi::start()
{
    return false;
}

void HybridWorldRuntimeApi::stop()
{
}

std::uint64_t HybridWorldRuntimeApi::postJson(
    const std::string&, const std::string&, const std::string&)
{
    return 0;
}

std::uint64_t HybridWorldRuntimeApi::postForm(const std::string&, const std::string&)
{
    return 0;
}

std::vector<HybridWorldRuntimeApi::Result> HybridWorldRuntimeApi::pollResults()
{
    return {};
}

} // namespace hybridworld
