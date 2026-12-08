#pragma once

#include "hybridworld_scene_delivery.h"
#include "hybridworld_scene_package.h"

#include <cstdint>
#include <filesystem>
#include <string>

namespace hybridworld
{

class HybridWorldScenePackageDownloader
{
public:
    enum class State
    {
        Idle,
        DownloadingManifest,
        DownloadingScene,
        DownloadingCollision,
        DownloadingHeightmap,
        Complete,
        Failed
    };

    HybridWorldScenePackageDownloader(std::string trusted_scene_origin,
                                      std::filesystem::path cache_root);
    ~HybridWorldScenePackageDownloader();

    HybridWorldScenePackageDownloader(const HybridWorldScenePackageDownloader&) = delete;
    HybridWorldScenePackageDownloader& operator=(const HybridWorldScenePackageDownloader&) = delete;

    // Call only after the authenticated Runtime API returns a fresh download
    // grant. The InRealm session token is deliberately not accepted here.
    bool begin(const std::string& world_id,
               const std::string& package_id,
               const std::string& version,
               const std::string& manifest_sha256,
               const std::string& grant,
               std::string& error);

    // Call on the Viewer thread. Returns true when a state transition occurred.
    bool poll(std::string& error);

    void cancel();
    State state() const { return mState; }
    bool isComplete() const { return mState == State::Complete; }
    const std::filesystem::path& packagePath() const { return mFinalPath; }
    const HybridWorldScenePackageManifest& manifest() const { return mManifest; }

private:
    bool requestManifest(std::string& error);
    bool requestNextAsset(std::string& error);
    bool writeAsset(const std::string& relative_path,
                    const std::vector<std::uint8_t>& bytes,
                    std::string& error);
    bool finalize(std::string& error);
    void fail(const std::string& message);
    std::string makeRoute(const std::string& suffix) const;

    std::string mWorldId;
    std::string mPackageId;
    std::string mVersion;
    std::string mManifestSha256;
    std::string mGrant;
    std::filesystem::path mCacheRoot;
    std::filesystem::path mStagingPath;
    std::filesystem::path mFinalPath;
    HybridWorldSceneDeliveryClient mDelivery;
    HybridWorldScenePackageManifest mManifest;
    State mState = State::Idle;
    std::uint64_t mRequestId = 0;
    std::string mPendingAsset;
    std::string mPendingAssetDigest;
};

} // namespace hybridworld
