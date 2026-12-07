#include "linden_common.h"
#include "hybridworld_scene_catalog.h"

#include "llsd.h"

#include <algorithm>
#include <cctype>
#include <regex>

namespace hybridworld
{
namespace
{
bool isLowerHexDigest(const std::string& value)
{
    return value.size() == 64 && std::all_of(value.begin(), value.end(), [](unsigned char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

bool isSceneIdentifier(const std::string& value)
{
    static const std::regex pattern(R"(^[a-z0-9][a-z0-9_-]{0,95}$)");
    return std::regex_match(value, pattern);
}

bool isUuid(const std::string& value)
{
    static const std::regex pattern(R"(^[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[1-8][0-9a-fA-F]{3}-[89aAbB][0-9a-fA-F]{3}-[0-9a-fA-F]{12}$)");
    return std::regex_match(value, pattern);
}

bool isHttpsUrl(const std::string& value)
{
    static const std::regex pattern(
        R"(^https://[A-Za-z0-9](?:[A-Za-z0-9-]{0,61}[A-Za-z0-9])?(?:\.[A-Za-z0-9](?:[A-Za-z0-9-]{0,61}[A-Za-z0-9])?)*(?::([0-9]{1,5}))?(?:/[^\s#]*)?(?:\?[^\s#]*)?$)");
    std::smatch match;
    if (!std::regex_match(value, match, pattern) ||
        value.find('@') != std::string::npos)
    {
        return false;
    }

    if (match[1].matched)
    {
        try
        {
            const unsigned long port = std::stoul(match[1].str());
            if (port == 0 || port > 65535)
            {
                return false;
            }
        }
        catch (...)
        {
            return false;
        }
    }
    return true;
}

bool requiredString(const LLSD& map, const char* key, std::string& value)
{
    if (!map.has(key) || !map[key].isString()) return false;
    value = map[key].asString();
    return !value.empty();
}
} // namespace

bool parseSceneCatalogResponse(const LLSD& response,
                               const std::string& expected_world_id,
                               std::vector<HybridWorldSceneCatalogEntry>& out_entries,
                               std::string& out_error)
{
    out_error.clear();
    out_entries.clear();
    if (!isUuid(expected_world_id))
    {
        out_error = "Expected world ID is not a valid UUID";
        return false;
    }
    if (!response.isMap() || !response.has("items") || !response["items"].isArray())
    {
        out_error = "Scene catalog response must contain an items array";
        return false;
    }
    const LLSD& items = response["items"];
    if (items.size() > 500)
    {
        out_error = "Scene catalog response exceeds the 500-item limit";
        return false;
    }

    for (LLSD::array_const_iterator it = items.beginArray(); it != items.endArray(); ++it)
    {
        const LLSD& item = *it;
        HybridWorldSceneCatalogEntry entry;
        if (!item.isMap() ||
            !requiredString(item, "id", entry.id) ||
            !requiredString(item, "world_id", entry.world_id) ||
            !requiredString(item, "scene_id", entry.scene_id) ||
            !requiredString(item, "version", entry.version) ||
            !requiredString(item, "name", entry.name) ||
            !requiredString(item, "manifest_url", entry.manifest_url) ||
            !requiredString(item, "manifest_sha256", entry.manifest_sha256))
        {
            out_error = "Scene catalog item is missing a required string field";
            out_entries.clear();
            return false;
        }
        if (item.has("description"))
        {
            if (!item["description"].isString())
            {
                out_error = "Scene catalog description must be a string when present";
                out_entries.clear();
                return false;
            }
            entry.description = item["description"].asString();
        }

        const bool duplicate_id = std::any_of(
            out_entries.begin(), out_entries.end(),
            [&entry](const HybridWorldSceneCatalogEntry& existing) {
                return existing.id == entry.id;
            });
        if (!isUuid(entry.id) || duplicate_id || entry.world_id != expected_world_id ||
            !isSceneIdentifier(entry.scene_id) || entry.version.empty() || entry.version.size() > 64 ||
            entry.name.size() > 120 || entry.description.size() > 1000 ||
            !isHttpsUrl(entry.manifest_url) || !isLowerHexDigest(entry.manifest_sha256))
        {
            out_error = "Scene catalog item contains invalid metadata or an untrusted URL";
            out_entries.clear();
            return false;
        }
        out_entries.push_back(std::move(entry));
    }
    return true;
}

bool buildSceneCatalogUrl(const std::string& inrealm_base_url,
                          const std::string& world_id,
                          std::string& out_url,
                          std::string& out_error)
{
    out_url.clear();
    out_error.clear();
    static const std::regex base_pattern(R"(^https://[A-Za-z0-9.-]+(?::[0-9]{1,5})?(?:/[^?#]*)?$)");
    if (!std::regex_match(inrealm_base_url, base_pattern) ||
        inrealm_base_url.find('@') != std::string::npos)
    {
        out_error = "InRealm base URL must be an HTTPS origin/path without credentials, query or fragment";
        return false;
    }
    if (!isUuid(world_id))
    {
        out_error = "World ID must be a UUID";
        return false;
    }
    std::string base = inrealm_base_url;
    while (!base.empty() && base.back() == '/') base.pop_back();
    out_url = base + "/api/v1/worlds/" + world_id + "/scenes";
    return true;
}

} // namespace hybridworld
