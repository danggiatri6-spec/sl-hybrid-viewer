#pragma once

#include <string>
#include <vector>

class LLSD;

namespace hybridworld
{

struct HybridWorldSceneCatalogEntry
{
    std::string id;
    std::string world_id;
    std::string scene_id;
    std::string version;
    std::string name;
    std::string description;
    std::string manifest_url;
    std::string manifest_sha256;
};

// Parse the InRealm GET /api/v1/worlds/{worldID}/scenes response.
// The caller must attach its authenticated InRealm bearer token to the HTTP request.
bool parseSceneCatalogResponse(const LLSD& response,
                               const std::string& expected_world_id,
                               std::vector<HybridWorldSceneCatalogEntry>& out_entries,
                               std::string& out_error);

// Build a catalog endpoint URL from an operator-configured HTTPS InRealm base URL.
bool buildSceneCatalogUrl(const std::string& inrealm_base_url,
                          const std::string& world_id,
                          std::string& out_url,
                          std::string& out_error);

} // namespace hybridworld
