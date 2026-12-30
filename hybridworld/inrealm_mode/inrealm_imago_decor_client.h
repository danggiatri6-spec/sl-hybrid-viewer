#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace hybridworld::inrealm {

struct ImagoOwnedItem
{
    std::string id;
    std::string asset_id;
    std::string asset_url;
    std::string asset_sha256;
    std::string thumbnail_url;
    std::string name;
    std::string category{"decor"};
    bool allow_copy{true};
    bool allow_modify{true};
    bool allow_transfer{false};
    int32_t deployed_count{0};
};

struct ImagoParcelInstance
{
    std::string id;
    std::string parcel_uuid;
    std::string region_name;
    std::string owned_item_id;
    std::string item_name;
    std::string category{"decor"};
    std::string asset_id;
    std::string asset_url;
    std::string asset_sha256;
    bool allow_copy{true};
    std::array<float, 3> position{128.0f, 128.0f, 25.0f};
    std::array<float, 4> rotation{0.0f, 0.0f, 0.0f, 1.0f};
    std::array<float, 3> scale{1.0f, 1.0f, 1.0f};
    int64_t revision{1};
    int32_t sibling_index{1};
    int32_t sibling_total{1};
};

struct ImagoSLIdentity
{
    std::string avatar_uuid; // lowercase UUID
    std::string username;    // normalized first.last
};

// Client for Imago backend 0-LI Decor Inventory & Parcel Instances (/api/v1/inrealm/*).
// Uses HMAC-SHA256 signing matching backend/internal/inrealmdecor/http.go:
//   payload = METHOD + "|" + PATH + "|" + SHA256_HEX(BODY) + "|" + avUUID + "|" + slName + "|" + unixTs
class InRealmImagoDecorClient
{
public:
    static std::string defaultApiBase();
    static std::string defaultViewerSecret();
    static std::string normalizeSLUsername(const std::string& raw);
    static std::string computeSignature(
        const std::string& secret,
        const std::string& method,
        const std::string& path,
        const std::string& body,
        const ImagoSLIdentity& identity,
        const std::string& timestamp_sec
    );

    static void listInventoryAsync(
        const std::string& api_base,
        const std::string& viewer_secret,
        const ImagoSLIdentity& identity,
        std::function<void(bool, const std::vector<ImagoOwnedItem>&, const std::string&)> callback
    );

    static void listParcelInstancesAsync(
        const std::string& api_base,
        const std::string& viewer_secret,
        const ImagoSLIdentity& identity,
        const std::string& parcel_uuid,
        std::function<void(bool, const std::vector<ImagoParcelInstance>&, const std::string&)> callback
    );

    static void rezInstanceAsync(
        const std::string& api_base,
        const std::string& viewer_secret,
        const ImagoSLIdentity& identity,
        const std::string& parcel_uuid,
        const std::string& region_name,
        const std::string& owned_item_id,
        const std::array<float, 3>& position,
        const std::array<float, 4>& rotation,
        const std::array<float, 3>& scale,
        std::function<void(bool, const ImagoParcelInstance&, const std::string&)> callback
    );

    static void copyInstanceAsync(
        const std::string& api_base,
        const std::string& viewer_secret,
        const ImagoSLIdentity& identity,
        const std::string& parcel_uuid,
        const std::string& instance_id,
        const std::array<float, 3>& offset,
        std::function<void(bool, const ImagoParcelInstance&, const std::string&)> callback
    );

    static void updateInstanceAsync(
        const std::string& api_base,
        const std::string& viewer_secret,
        const ImagoSLIdentity& identity,
        const std::string& parcel_uuid,
        const std::string& instance_id,
        const std::array<float, 3>& position,
        const std::array<float, 4>& rotation,
        const std::array<float, 3>& scale,
        int64_t expected_revision,
        std::function<void(bool, const ImagoParcelInstance&, const std::string&)> callback
    );

    static void removeInstanceAsync(
        const std::string& api_base,
        const std::string& viewer_secret,
        const ImagoSLIdentity& identity,
        const std::string& parcel_uuid,
        const std::string& instance_id,
        std::function<void(bool, const std::string&)> callback
    );

    static void removeSameItemCopiesAsync(
        const std::string& api_base,
        const std::string& viewer_secret,
        const ImagoSLIdentity& identity,
        const std::string& parcel_uuid,
        const std::string& owned_item_id,
        std::function<void(bool, int64_t, const std::string&)> callback
    );
};

} // namespace hybridworld::inrealm
