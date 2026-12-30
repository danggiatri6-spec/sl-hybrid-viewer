#include "llviewerprecompiledheaders.h"
#include "inrealm_imago_decor_client.h"

#include "llcorehttputil.h"
#include "llcoros.h"
#include <boost/json.hpp>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <ctime>
#include <iomanip>
#include <sstream>

namespace hybridworld::inrealm {

namespace {

std::string trimRightSlash(std::string s)
{
    while (!s.empty() && s.back() == '/')
    {
        s.pop_back();
    }
    return s;
}

std::string toLowerCopy(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

std::string bytesToHex(const unsigned char* data, unsigned int len)
{
    std::ostringstream oss;
    oss << std::hex << std::setfill('0');
    for (unsigned int i = 0; i < len; ++i)
    {
        oss << std::setw(2) << static_cast<int>(data[i]);
    }
    return oss.str();
}

std::string sha256Hex(const std::string& body)
{
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int len = 0;
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr);
    if (!body.empty())
    {
        EVP_DigestUpdate(ctx, body.data(), body.size());
    }
    EVP_DigestFinal_ex(ctx, digest, &len);
    EVP_MD_CTX_free(ctx);
    return bytesToHex(digest, len);
}

LLCore::HttpHeaders::ptr_t buildSignedHeaders(
    const std::string& viewer_secret,
    const std::string& method,
    const std::string& path,
    const std::string& body,
    const ImagoSLIdentity& identity,
    bool has_json_body)
{
    LLCore::HttpHeaders::ptr_t headers = std::make_shared<LLCore::HttpHeaders>();
    headers->append("Accept", "application/json");
    if (has_json_body)
    {
        headers->append("Content-Type", "application/json");
    }

    const std::string av_uuid = toLowerCopy(identity.avatar_uuid);
    const std::string sl_name = InRealmImagoDecorClient::normalizeSLUsername(identity.username);
    if (!av_uuid.empty())
    {
        headers->append("X-InRealm-SL-Avatar-UUID", av_uuid);
        if (!sl_name.empty())
        {
            headers->append("X-InRealm-SL-Username", sl_name);
        }
        if (!viewer_secret.empty())
        {
            const std::string ts = std::to_string(static_cast<long long>(std::time(nullptr)));
            const std::string sig = InRealmImagoDecorClient::computeSignature(
                viewer_secret, method, path, body, {av_uuid, sl_name}, ts);
            headers->append("X-InRealm-SL-Timestamp", ts);
            headers->append("X-InRealm-SL-Signature", sig);
        }
    }
    return headers;
}

std::string jsonStringField(const boost::json::object& obj, const char* key, const std::string& fallback = "")
{
    if (auto* v = obj.if_contains(key); v && v->is_string())
    {
        return std::string(v->as_string().c_str(), v->as_string().size());
    }
    return fallback;
}

bool jsonBoolField(const boost::json::object& obj, const char* key, bool fallback)
{
    if (auto* v = obj.if_contains(key); v && v->is_bool())
    {
        return v->as_bool();
    }
    return fallback;
}

int64_t jsonIntField(const boost::json::object& obj, const char* key, int64_t fallback = 0)
{
    if (auto* v = obj.if_contains(key))
    {
        if (v->is_int64()) return v->as_int64();
        if (v->is_uint64()) return static_cast<int64_t>(v->as_uint64());
    }
    return fallback;
}

template <size_t N>
std::array<float, N> jsonFloatArray(const boost::json::object& obj, const char* key, const std::array<float, N>& fallback)
{
    std::array<float, N> out = fallback;
    if (auto* v = obj.if_contains(key); v && v->is_array())
    {
        const auto& arr = v->as_array();
        for (size_t i = 0; i < N && i < arr.size(); ++i)
        {
            if (arr[i].is_double()) out[i] = static_cast<float>(arr[i].as_double());
            else if (arr[i].is_int64()) out[i] = static_cast<float>(arr[i].as_int64());
            else if (arr[i].is_uint64()) out[i] = static_cast<float>(arr[i].as_uint64());
        }
    }
    return out;
}

ImagoOwnedItem parseOwnedItem(const boost::json::object& obj)
{
    ImagoOwnedItem it;
    it.id = jsonStringField(obj, "id");
    it.asset_id = jsonStringField(obj, "assetId");
    it.asset_url = jsonStringField(obj, "assetUrl");
    it.asset_sha256 = jsonStringField(obj, "assetSha256");
    it.thumbnail_url = jsonStringField(obj, "thumbnailUrl");
    it.name = jsonStringField(obj, "name");
    it.category = jsonStringField(obj, "category", "decor");
    it.allow_copy = jsonBoolField(obj, "allowCopy", true);
    it.allow_modify = jsonBoolField(obj, "allowModify", true);
    it.allow_transfer = jsonBoolField(obj, "allowTransfer", false);
    it.deployed_count = static_cast<int32_t>(jsonIntField(obj, "deployedCount", 0));
    return it;
}

ImagoParcelInstance parseParcelInstance(const boost::json::object& obj)
{
    ImagoParcelInstance inst;
    inst.id = jsonStringField(obj, "id");
    inst.parcel_uuid = jsonStringField(obj, "parcelUuid");
    inst.region_name = jsonStringField(obj, "regionName");
    inst.owned_item_id = jsonStringField(obj, "ownedItemId");
    inst.item_name = jsonStringField(obj, "itemName");
    inst.category = jsonStringField(obj, "category", "decor");
    inst.asset_id = jsonStringField(obj, "assetId");
    inst.asset_url = jsonStringField(obj, "assetUrl");
    inst.asset_sha256 = jsonStringField(obj, "assetSha256");
    inst.allow_copy = jsonBoolField(obj, "allowCopy", true);
    inst.position = jsonFloatArray<3>(obj, "position", {128.0f, 128.0f, 25.0f});
    inst.rotation = jsonFloatArray<4>(obj, "rotation", {0.0f, 0.0f, 0.0f, 1.0f});
    inst.scale = jsonFloatArray<3>(obj, "scale", {1.0f, 1.0f, 1.0f});
    inst.revision = jsonIntField(obj, "revision", 1);
    inst.sibling_index = static_cast<int32_t>(jsonIntField(obj, "siblingIndex", 1));
    inst.sibling_total = static_cast<int32_t>(jsonIntField(obj, "siblingTotal", 1));
    return inst;
}

std::string extractRawBody(const LLSD& result)
{
    if (!result.has(LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW))
    {
        return {};
    }
    const LLSD::Binary& bin = result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW].asBinary();
    return std::string(reinterpret_cast<const char*>(bin.data()), bin.size());
}

std::string extractHttpError(const LLCore::HttpStatus& status, const std::string& raw_body)
{
    if (!raw_body.empty())
    {
        try
        {
            auto parsed = boost::json::parse(raw_body);
            if (parsed.is_object())
            {
                std::string msg = jsonStringField(parsed.as_object(), "error");
                if (!msg.empty())
                {
                    return msg + " (" + status.toString() + ")";
                }
            }
        }
        catch (...) {}
    }
    return status.toString();
}

} // namespace

std::string InRealmImagoDecorClient::defaultApiBase()
{
    if (const char* env_base = std::getenv("IMAGO_API_BASE_URL"); env_base && *env_base)
    {
        return trimRightSlash(env_base);
    }
    return "https://api.inrealm.cc";
}

std::string InRealmImagoDecorClient::defaultViewerSecret()
{
    if (const char* env_secret = std::getenv("IMAGO_INREALM_VIEWER_SECRET"); env_secret && *env_secret)
    {
        return std::string(env_secret);
    }
    return {};
}

std::string InRealmImagoDecorClient::normalizeSLUsername(const std::string& raw)
{
    std::string lower = toLowerCopy(raw);
    std::istringstream iss(lower);
    std::string first, second;
    if (!(iss >> first))
    {
        return {};
    }
    if (iss >> second)
    {
        return first + "." + second;
    }
    if (first.find('.') == std::string::npos)
    {
        return first + ".resident";
    }
    return first;
}

std::string InRealmImagoDecorClient::computeSignature(
    const std::string& secret,
    const std::string& method,
    const std::string& path,
    const std::string& body,
    const ImagoSLIdentity& identity,
    const std::string& timestamp_sec)
{
    const std::string payload = method + "|" + path + "|" + sha256Hex(body) + "|"
        + toLowerCopy(identity.avatar_uuid) + "|" + normalizeSLUsername(identity.username) + "|" + timestamp_sec;
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int len = 0;
    HMAC(EVP_sha256(),
         secret.data(), static_cast<int>(secret.size()),
         reinterpret_cast<const unsigned char*>(payload.data()), payload.size(),
         digest, &len);
    return bytesToHex(digest, len);
}

void InRealmImagoDecorClient::listInventoryAsync(
    const std::string& api_base,
    const std::string& viewer_secret,
    const ImagoSLIdentity& identity,
    std::function<void(bool, const std::vector<ImagoOwnedItem>&, const std::string&)> callback)
{
    const std::string base = trimRightSlash(api_base);
    LLCoros::instance().launch("InRealmImagoListInv", [base, viewer_secret, identity, callback]() {
        const std::string path = "/api/v1/inrealm/inventory";
        auto adapter = std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>("InRealmImagoListInv", LLCore::HttpRequest::DEFAULT_POLICY_ID);
        auto req = std::make_shared<LLCore::HttpRequest>();
        auto opts = std::make_shared<LLCore::HttpOptions>();
        opts->setFollowRedirects(false);
        auto headers = buildSignedHeaders(viewer_secret, "GET", path, "", identity, false);
        LLSD result = adapter->getRawAndSuspend(req, base + path, opts, headers);
        auto status = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS]);
        const std::string raw = extractRawBody(result);
        if (!status)
        {
            if (callback) callback(false, {}, extractHttpError(status, raw));
            return;
        }
        try
        {
            std::vector<ImagoOwnedItem> items;
            auto parsed = boost::json::parse(raw);
            if (parsed.is_object())
            {
                if (auto* arr = parsed.as_object().if_contains("items"); arr && arr->is_array())
                {
                    for (const auto& entry : arr->as_array())
                    {
                        if (entry.is_object()) items.push_back(parseOwnedItem(entry.as_object()));
                    }
                }
            }
            if (callback) callback(true, items, "");
        }
        catch (const std::exception& e)
        {
            if (callback) callback(false, {}, std::string("Invalid inventory JSON: ") + e.what());
        }
    });
}

void InRealmImagoDecorClient::listParcelInstancesAsync(
    const std::string& api_base,
    const std::string& viewer_secret,
    const ImagoSLIdentity& identity,
    const std::string& parcel_uuid,
    std::function<void(bool, const std::vector<ImagoParcelInstance>&, const std::string&)> callback)
{
    const std::string base = trimRightSlash(api_base);
    LLCoros::instance().launch("InRealmImagoListInst", [base, viewer_secret, identity, parcel_uuid, callback]() {
        const std::string path = "/api/v1/inrealm/parcels/" + parcel_uuid + "/instances";
        auto adapter = std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>("InRealmImagoListInst", LLCore::HttpRequest::DEFAULT_POLICY_ID);
        auto req = std::make_shared<LLCore::HttpRequest>();
        auto opts = std::make_shared<LLCore::HttpOptions>();
        opts->setFollowRedirects(false);
        auto headers = buildSignedHeaders(viewer_secret, "GET", path, "", identity, false);
        LLSD result = adapter->getRawAndSuspend(req, base + path, opts, headers);
        auto status = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS]);
        const std::string raw = extractRawBody(result);
        if (!status)
        {
            if (callback) callback(false, {}, extractHttpError(status, raw));
            return;
        }
        try
        {
            std::vector<ImagoParcelInstance> instances;
            auto parsed = boost::json::parse(raw);
            if (parsed.is_object())
            {
                if (auto* arr = parsed.as_object().if_contains("instances"); arr && arr->is_array())
                {
                    for (const auto& entry : arr->as_array())
                    {
                        if (entry.is_object()) instances.push_back(parseParcelInstance(entry.as_object()));
                    }
                }
            }
            if (callback) callback(true, instances, "");
        }
        catch (const std::exception& e)
        {
            if (callback) callback(false, {}, std::string("Invalid instances JSON: ") + e.what());
        }
    });
}

void InRealmImagoDecorClient::rezInstanceAsync(
    const std::string& api_base,
    const std::string& viewer_secret,
    const ImagoSLIdentity& identity,
    const std::string& parcel_uuid,
    const std::string& region_name,
    const std::string& owned_item_id,
    const std::array<float, 3>& position,
    const std::array<float, 4>& rotation,
    const std::array<float, 3>& scale,
    std::function<void(bool, const ImagoParcelInstance&, const std::string&)> callback)
{
    boost::json::object payload;
    payload["ownedItemId"] = owned_item_id;
    payload["regionName"] = region_name;
    payload["position"] = boost::json::array{position[0], position[1], position[2]};
    payload["rotation"] = boost::json::array{rotation[0], rotation[1], rotation[2], rotation[3]};
    payload["scale"] = boost::json::array{scale[0], scale[1], scale[2]};
    const std::string body = boost::json::serialize(payload);
    const std::string base = trimRightSlash(api_base);

    LLCoros::instance().launch("InRealmImagoRez", [base, viewer_secret, identity, parcel_uuid, body, callback]() {
        const std::string path = "/api/v1/inrealm/parcels/" + parcel_uuid + "/instances";
        auto adapter = std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>("InRealmImagoRez", LLCore::HttpRequest::DEFAULT_POLICY_ID);
        auto req = std::make_shared<LLCore::HttpRequest>();
        auto opts = std::make_shared<LLCore::HttpOptions>();
        opts->setFollowRedirects(false);
        auto headers = buildSignedHeaders(viewer_secret, "POST", path, body, identity, true);
        LLCore::BufferArray::ptr_t buf = LLCore::BufferArray::ptr_t(new LLCore::BufferArray());
        buf->append(body.data(), body.size());
        LLSD result = adapter->postRawAndSuspend(req, base + path, buf, opts, headers);
        auto status = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS]);
        const std::string raw = extractRawBody(result);
        if (!status)
        {
            if (callback) callback(false, {}, extractHttpError(status, raw));
            return;
        }
        try
        {
            auto parsed = boost::json::parse(raw);
            if (parsed.is_object())
            {
                if (callback) callback(true, parseParcelInstance(parsed.as_object()), "");
                return;
            }
            if (callback) callback(false, {}, "Unexpected rez response");
        }
        catch (const std::exception& e)
        {
            if (callback) callback(false, {}, std::string("Invalid rez JSON: ") + e.what());
        }
    });
}

void InRealmImagoDecorClient::copyInstanceAsync(
    const std::string& api_base,
    const std::string& viewer_secret,
    const ImagoSLIdentity& identity,
    const std::string& parcel_uuid,
    const std::string& instance_id,
    const std::array<float, 3>& offset,
    std::function<void(bool, const ImagoParcelInstance&, const std::string&)> callback)
{
    boost::json::object payload;
    payload["offset"] = boost::json::array{offset[0], offset[1], offset[2]};
    const std::string body = boost::json::serialize(payload);
    const std::string base = trimRightSlash(api_base);

    LLCoros::instance().launch("InRealmImagoCopy", [base, viewer_secret, identity, parcel_uuid, instance_id, body, callback]() {
        const std::string path = "/api/v1/inrealm/parcels/" + parcel_uuid + "/instances/" + instance_id + "/copy";
        auto adapter = std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>("InRealmImagoCopy", LLCore::HttpRequest::DEFAULT_POLICY_ID);
        auto req = std::make_shared<LLCore::HttpRequest>();
        auto opts = std::make_shared<LLCore::HttpOptions>();
        opts->setFollowRedirects(false);
        auto headers = buildSignedHeaders(viewer_secret, "POST", path, body, identity, true);
        LLCore::BufferArray::ptr_t buf = LLCore::BufferArray::ptr_t(new LLCore::BufferArray());
        buf->append(body.data(), body.size());
        LLSD result = adapter->postRawAndSuspend(req, base + path, buf, opts, headers);
        auto status = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS]);
        const std::string raw = extractRawBody(result);
        if (!status)
        {
            if (callback) callback(false, {}, extractHttpError(status, raw));
            return;
        }
        try
        {
            auto parsed = boost::json::parse(raw);
            if (parsed.is_object())
            {
                if (callback) callback(true, parseParcelInstance(parsed.as_object()), "");
                return;
            }
            if (callback) callback(false, {}, "Unexpected copy response");
        }
        catch (const std::exception& e)
        {
            if (callback) callback(false, {}, std::string("Invalid copy JSON: ") + e.what());
        }
    });
}

void InRealmImagoDecorClient::updateInstanceAsync(
    const std::string& api_base,
    const std::string& viewer_secret,
    const ImagoSLIdentity& identity,
    const std::string& parcel_uuid,
    const std::string& instance_id,
    const std::array<float, 3>& position,
    const std::array<float, 4>& rotation,
    const std::array<float, 3>& scale,
    int64_t expected_revision,
    std::function<void(bool, const ImagoParcelInstance&, const std::string&)> callback)
{
    boost::json::object payload;
    payload["position"] = boost::json::array{position[0], position[1], position[2]};
    payload["rotation"] = boost::json::array{rotation[0], rotation[1], rotation[2], rotation[3]};
    payload["scale"] = boost::json::array{scale[0], scale[1], scale[2]};
    if (expected_revision > 0)
    {
        payload["expectedRevision"] = expected_revision;
    }
    const std::string body = boost::json::serialize(payload);
    const std::string base = trimRightSlash(api_base);

    LLCoros::instance().launch("InRealmImagoPatch", [base, viewer_secret, identity, parcel_uuid, instance_id, body, callback]() {
        const std::string path = "/api/v1/inrealm/parcels/" + parcel_uuid + "/instances/" + instance_id;
        auto req = std::make_shared<LLCore::HttpRequest>();
        auto opts = std::make_shared<LLCore::HttpOptions>();
        opts->setFollowRedirects(false);
        auto headers = buildSignedHeaders(viewer_secret, "PATCH", path, body, identity, true);
        LLCore::BufferArray::ptr_t buf = LLCore::BufferArray::ptr_t(new LLCore::BufferArray());
        buf->append(body.data(), body.size());

        struct RawPatchHandler : public LLCore::HttpHandler
        {
            LLEventStream& replyPump;
            LLCore::HttpStatus status;
            std::string responseBody;
            explicit RawPatchHandler(LLEventStream& pump) : replyPump(pump) {}
            void onCompleted(LLCore::HttpHandle, LLCore::HttpResponse* response) override
            {
                if (response)
                {
                    status = response->getStatus();
                    if (LLCore::BufferArray* bodyBuf = response->getBody())
                    {
                        const size_t len = bodyBuf->size();
                        if (len > 0)
                        {
                            responseBody.resize(len);
                            bodyBuf->read(0, responseBody.data(), len);
                        }
                    }
                }
                replyPump.post(LLSD());
            }
        };

        LLEventStream replyPump("InRealmImagoPatchReply", true);
        auto handler = std::make_shared<RawPatchHandler>(replyPump);
        LLCore::HttpHandle h = req->requestPatch(
            LLCore::HttpRequest::DEFAULT_POLICY_ID,
            base + path,
            buf.get(),
            opts,
            headers,
            handler);
        if (h == LLCORE_HTTP_HANDLE_INVALID)
        {
            if (callback) callback(false, {}, "Failed to enqueue PATCH request");
            return;
        }
        LLTempBoundListener mainloopPump = LLEventPumps::instance().obtain("mainloop").listen(
            "InRealmImagoPatchPump",
            [req](const LLSD&) {
                if (req) req->update(0);
                return false;
            });
        llcoro::suspendUntilEventOn(replyPump);
        const LLCore::HttpStatus& status = handler->status;
        const std::string& raw = handler->responseBody;
        if (!status)
        {
            if (callback) callback(false, {}, extractHttpError(status, raw));
            return;
        }
        try
        {
            auto parsed = boost::json::parse(raw);
            if (parsed.is_object())
            {
                if (callback) callback(true, parseParcelInstance(parsed.as_object()), "");
                return;
            }
            if (callback) callback(false, {}, "Unexpected update response");
        }
        catch (const std::exception& e)
        {
            if (callback) callback(false, {}, std::string("Invalid update JSON: ") + e.what());
        }
    });
}

void InRealmImagoDecorClient::removeInstanceAsync(
    const std::string& api_base,
    const std::string& viewer_secret,
    const ImagoSLIdentity& identity,
    const std::string& parcel_uuid,
    const std::string& instance_id,
    std::function<void(bool, const std::string&)> callback)
{
    const std::string base = trimRightSlash(api_base);
    LLCoros::instance().launch("InRealmImagoDelete", [base, viewer_secret, identity, parcel_uuid, instance_id, callback]() {
        const std::string path = "/api/v1/inrealm/parcels/" + parcel_uuid + "/instances/" + instance_id;
        auto adapter = std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>("InRealmImagoDelete", LLCore::HttpRequest::DEFAULT_POLICY_ID);
        auto req = std::make_shared<LLCore::HttpRequest>();
        auto opts = std::make_shared<LLCore::HttpOptions>();
        opts->setFollowRedirects(false);
        auto headers = buildSignedHeaders(viewer_secret, "DELETE", path, "", identity, false);
        LLSD result = adapter->deleteAndSuspend(req, base + path, opts, headers);
        auto status = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS]);
        if (!status)
        {
            if (callback) callback(false, extractHttpError(status, extractRawBody(result)));
            return;
        }
        if (callback) callback(true, "");
    });
}

void InRealmImagoDecorClient::removeSameItemCopiesAsync(
    const std::string& api_base,
    const std::string& viewer_secret,
    const ImagoSLIdentity& identity,
    const std::string& parcel_uuid,
    const std::string& owned_item_id,
    std::function<void(bool, int64_t, const std::string&)> callback)
{
    const std::string base = trimRightSlash(api_base);
    LLCoros::instance().launch("InRealmImagoDeleteAll", [base, viewer_secret, identity, parcel_uuid, owned_item_id, callback]() {
        const std::string path = "/api/v1/inrealm/parcels/" + parcel_uuid + "/instances";
        const std::string url = base + path + "?ownedItemId=" + owned_item_id;
        auto adapter = std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>("InRealmImagoDeleteAll", LLCore::HttpRequest::DEFAULT_POLICY_ID);
        auto req = std::make_shared<LLCore::HttpRequest>();
        auto opts = std::make_shared<LLCore::HttpOptions>();
        opts->setFollowRedirects(false);
        auto headers = buildSignedHeaders(viewer_secret, "DELETE", path, "", identity, false);
        LLSD result = adapter->deleteAndSuspend(req, url, opts, headers);
        auto status = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(result[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS]);
        const std::string raw = extractRawBody(result);
        if (!status)
        {
            if (callback) callback(false, 0, extractHttpError(status, raw));
            return;
        }
        int64_t removed = 0;
        try
        {
            auto parsed = boost::json::parse(raw);
            if (parsed.is_object())
            {
                removed = jsonIntField(parsed.as_object(), "removed", 0);
            }
        }
        catch (...) {}
        if (callback) callback(true, removed, "");
    });
}

} // namespace hybridworld::inrealm
