/**
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * Second Life Viewer Source Code
 * Copyright (C) 2026, SL Hybrid Viewer contributors.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation;
 * version 2.1 of the License only.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 *
 * $/LicenseInfo$
 */

#include "../llviewerprecompiledheaders.h"

#include "hybridworld_scene_package_downloader.h"

#include <algorithm>
#include <atomic>
#include <fstream>
#include <iterator>
#include <regex>
#include <system_error>
#include <utility>

namespace hybridworld
{

namespace
{
std::atomic<std::uint64_t> sStagingSequence{1};

bool isSha256(const std::string& value)
{
    return value.size() == 64 &&
        std::all_of(value.begin(), value.end(), [](unsigned char ch) {
            return (ch >= '0' && ch <= '9') ||
                   (ch >= 'a' && ch <= 'f') ||
                   (ch >= 'A' && ch <= 'F');
        });
}

bool isUuid(const std::string& value)
{
    static const std::regex pattern(
        "^[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-"
        "[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$");
    return std::regex_match(value, pattern);
}

bool isSafeVersion(const std::string& value)
{
    static const std::regex pattern("^[A-Za-z0-9][A-Za-z0-9._+-]{0,63}$");
    return std::regex_match(value, pattern);
}

bool safeRelativePath(const std::string& value)
{
    if (value.empty() || value.size() > 240 || value.front() == '/' ||
        value.find('\\') != std::string::npos ||
        value.find(':') != std::string::npos ||
        value.find('%') != std::string::npos ||
        value.find(' ') != std::string::npos ||
        value.find('\0') != std::string::npos)
        return false;

    const std::filesystem::path path(value);
    if (path.is_absolute() || path.has_root_name() || path.has_root_directory())
        return false;
    for (const auto& part : path)
    {
        if (part.empty() || part == "." || part == "..")
            return false;
        for (unsigned char ch : part.string())
        {
            if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                  (ch >= '0' && ch <= '9') || ch == '.' || ch == '_' ||
                  ch == '+' || ch == '-'))
                return false;
        }
    }
    return true;
}

bool writeBytes(const std::filesystem::path& path,
                const std::vector<std::uint8_t>& bytes,
                std::string& error)
{
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec)
    {
        error = "Could not create scene package staging directory: " + ec.message();
        return false;
    }

    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output)
    {
        error = "Could not open scene package staging file";
        return false;
    }
    if (!bytes.empty())
    {
        output.write(reinterpret_cast<const char*>(bytes.data()),
                     static_cast<std::streamsize>(bytes.size()));
    }
    output.flush();
    if (!output)
    {
        error = "Could not write complete scene package asset";
        return false;
    }
    return true;
}
} // namespace

HybridWorldScenePackageDownloader::HybridWorldScenePackageDownloader(
    std::string trusted_scene_origin,
    std::filesystem::path cache_root)
    : mCacheRoot(std::move(cache_root)),
      mDelivery(std::move(trusted_scene_origin))
{
}

HybridWorldScenePackageDownloader::~HybridWorldScenePackageDownloader()
{
    cancel();
}

bool HybridWorldScenePackageDownloader::begin(
    const std::string& world_id,
    const std::string& package_id,
    const std::string& version,
    const std::string& manifest_sha256,
    const std::string& grant,
    std::string& error)
{
    error.clear();
    if (mState == State::DownloadingManifest || mState == State::DownloadingScene ||
        mState == State::DownloadingCollision || mState == State::DownloadingHeightmap)
    {
        error = "A scene package download is already active";
        return false;
    }
    if (!mDelivery.isConfigured() || !isUuid(world_id) || !isUuid(package_id) ||
        !isSafeVersion(version) || !isSha256(manifest_sha256) ||
        grant.empty() || grant.size() > 4096 || mCacheRoot.empty())
    {
        error = "Invalid trusted origin, package identity, manifest digest, grant or cache root";
        return false;
    }

    mWorldId = world_id;
    mPackageId = package_id;
    mVersion = version;
    mManifestSha256 = manifest_sha256;
    mGrant = grant;
    mManifest = HybridWorldScenePackageManifest{};
    mFinalPath = mCacheRoot / mWorldId / mPackageId / mVersion / mManifestSha256;

    std::error_code ec;
    if (std::filesystem::is_directory(mFinalPath, ec) && !ec)
    {
        // A cache hit still requires integrity validation. Authorization comes
        // from the newly issued grant supplied to begin(), not from disk state.
        const auto cached_manifest_path = mFinalPath / "scene_manifest.json";
        std::string cache_error;
        if (verifyScenePackageFileSha256(cached_manifest_path.string(),
                                         mManifestSha256, cache_error))
        {
            std::ifstream input(cached_manifest_path, std::ios::binary);
            const std::string json((std::istreambuf_iterator<char>(input)),
                                   std::istreambuf_iterator<char>());
            if (input.good() || input.eof())
            {
                HybridWorldScenePackageManifest cached;
                if (parseScenePackageManifest(json, cached, cache_error) &&
                    cached.scene_version == mVersion)
                {
                    const auto verify_cached = [&](const std::string& relative,
                                                   const std::string& digest) {
                        if (relative.empty()) return true;
                        std::string resolved;
                        if (!resolveScenePackagePath(mFinalPath.string(), relative,
                                                     resolved, cache_error))
                            return false;
                        return verifyScenePackageFileSha256(resolved, digest, cache_error);
                    };
                    if (verify_cached(cached.scene_file, cached.scene_sha256) &&
                        verify_cached(cached.collision_file, cached.collision_sha256) &&
                        verify_cached(cached.heightmap_file, cached.heightmap_sha256))
                    {
                        mManifest = std::move(cached);
                        mGrant.clear();
                        mState = State::Complete;
                        return true;
                    }
                }
            }
        }
        // Corrupt or incomplete cache entries are never loaded. Remove and
        // repopulate them through the verified staging path below.
        std::filesystem::remove_all(mFinalPath, ec);
        ec.clear();
    }

    const auto sequence = sStagingSequence.fetch_add(1);
    mStagingPath = mFinalPath.parent_path() /
        (mManifestSha256 + ".staging-" + std::to_string(sequence));
    std::filesystem::remove_all(mStagingPath, ec);
    ec.clear();
    std::filesystem::create_directories(mStagingPath, ec);
    if (ec)
    {
        fail("Could not create scene package cache staging directory: " + ec.message());
        error = "Could not create scene package cache staging directory";
        return false;
    }

    if (!mDelivery.start())
    {
        fail("Scene delivery transport could not start");
        error = "Scene delivery transport could not start";
        return false;
    }

    return requestManifest(error);
}

std::string HybridWorldScenePackageDownloader::makeRoute(const std::string& suffix) const
{
    return "/v1/worlds/" + mWorldId + "/packages/" + mPackageId + "/" +
           mVersion + "/" + suffix;
}

bool HybridWorldScenePackageDownloader::requestManifest(std::string& error)
{
    mRequestId = mDelivery.get(makeRoute("manifest"), mGrant, 64u * 1024u);
    if (mRequestId == 0)
    {
        error = "Could not enqueue scene manifest download";
        fail(error);
        return false;
    }
    mState = State::DownloadingManifest;
    return true;
}

bool HybridWorldScenePackageDownloader::requestNextAsset(std::string& error)
{
    if (mState == State::DownloadingScene)
    {
        if (!mManifest.collision_file.empty())
        {
            mPendingAsset = mManifest.collision_file;
            mPendingAssetDigest = mManifest.collision_sha256;
            mState = State::DownloadingCollision;
        }
        else if (!mManifest.heightmap_file.empty())
        {
            mPendingAsset = mManifest.heightmap_file;
            mPendingAssetDigest = mManifest.heightmap_sha256;
            mState = State::DownloadingHeightmap;
        }
        else
        {
            return finalize(error);
        }
    }
    else if (mState == State::DownloadingCollision)
    {
        if (!mManifest.heightmap_file.empty())
        {
            mPendingAsset = mManifest.heightmap_file;
            mPendingAssetDigest = mManifest.heightmap_sha256;
            mState = State::DownloadingHeightmap;
        }
        else
        {
            return finalize(error);
        }
    }
    else
    {
        return finalize(error);
    }

    if (!safeRelativePath(mPendingAsset))
    {
        error = "Manifest contains an unsafe asset path";
        fail(error);
        return false;
    }

    const std::string route = makeRoute("assets/" + mPendingAsset);
    mRequestId = mDelivery.get(route, mGrant,
        mPendingAsset == mManifest.scene_file ? 512u * 1024u * 1024u :
        mPendingAsset == mManifest.heightmap_file ? 16u * 1024u * 1024u :
                                                    4u * 1024u * 1024u);
    if (mRequestId == 0)
    {
        error = "Could not enqueue scene package asset download";
        fail(error);
        return false;
    }
    return true;
}

bool HybridWorldScenePackageDownloader::writeAsset(
    const std::string& relative_path,
    const std::vector<std::uint8_t>& bytes,
    std::string& error)
{
    if (!safeRelativePath(relative_path))
    {
        error = "Refusing unsafe scene package asset path";
        return false;
    }
    return writeBytes(mStagingPath / std::filesystem::path(relative_path), bytes, error);
}

bool HybridWorldScenePackageDownloader::finalize(std::string& error)
{
    const auto verify = [&](const std::string& file, const std::string& digest) {
        if (file.empty()) return true;
        const std::filesystem::path full = mStagingPath / std::filesystem::path(file);
        return verifyScenePackageFileSha256(full.string(), digest, error);
    };

    if (!verify(mManifest.scene_file, mManifest.scene_sha256) ||
        !verify(mManifest.collision_file, mManifest.collision_sha256) ||
        !verify(mManifest.heightmap_file, mManifest.heightmap_sha256))
    {
        if (error.empty()) error = "Scene package asset digest verification failed";
        fail(error);
        return false;
    }

    std::error_code ec;
    std::filesystem::create_directories(mFinalPath.parent_path(), ec);
    if (ec)
    {
        error = "Could not create final scene package cache directory";
        fail(error);
        return false;
    }

    if (std::filesystem::exists(mFinalPath, ec) && !ec)
    {
        std::filesystem::remove_all(mFinalPath, ec);
        if (ec)
        {
            error = "Could not replace an existing scene package cache entry";
            fail(error);
            return false;
        }
    }
    std::filesystem::rename(mStagingPath, mFinalPath, ec);
    if (ec)
    {
        error = "Could not atomically promote verified scene package cache: " + ec.message();
        fail(error);
        return false;
    }

    mGrant.clear();
    mRequestId = 0;
    mPendingAsset.clear();
    mPendingAssetDigest.clear();
    mState = State::Complete;
    return true;
}

bool HybridWorldScenePackageDownloader::poll(std::string& error)
{
    error.clear();
    if (mState != State::DownloadingManifest && mState != State::DownloadingScene &&
        mState != State::DownloadingCollision && mState != State::DownloadingHeightmap)
        return false;

    bool changed = false;
    for (auto& result : mDelivery.pollResults())
    {
        if (result.request_id != mRequestId)
            continue;
        changed = true;
        mRequestId = 0;
        if (!result.succeeded())
        {
            error = result.transport_error.empty()
                ? "Scene Origin returned HTTP " + std::to_string(result.http_status)
                : result.transport_error;
            fail(error);
            return true;
        }

        if (mState == State::DownloadingManifest)
        {
            if (result.body.empty())
            {
                error = "Scene Origin returned an empty scene manifest";
                fail(error);
                return true;
            }
            if (!writeAsset("scene_manifest.json", result.body, error) ||
                !verifyScenePackageFileSha256(
                    (mStagingPath / "scene_manifest.json").string(), mManifestSha256, error))
            {
                if (error.empty()) error = "Scene manifest digest verification failed";
                fail(error);
                return true;
            }

            const std::string json(result.body.begin(), result.body.end());
            if (!parseScenePackageManifest(json, mManifest, error))
            {
                fail(error);
                return true;
            }
            if (mManifest.scene_version != mVersion)
            {
                error = "Scene manifest version does not match the signed package grant";
                fail(error);
                return true;
            }

            mPendingAsset = mManifest.scene_file;
            mPendingAssetDigest = mManifest.scene_sha256;
            mRequestId = mDelivery.get(makeRoute("assets/" + mPendingAsset), mGrant,
                                       512u * 1024u * 1024u);
            if (mRequestId == 0)
            {
                error = "Could not enqueue GLB scene asset download";
                fail(error);
                return true;
            }
            mState = State::DownloadingScene;
            return true;
        }

        if (!writeAsset(mPendingAsset, result.body, error) ||
            !verifyScenePackageFileSha256(
                (mStagingPath / std::filesystem::path(mPendingAsset)).string(),
                mPendingAssetDigest, error))
        {
            if (error.empty()) error = "Scene package asset digest verification failed";
            fail(error);
            return true;
        }

        if (!requestNextAsset(error))
        {
            if (error.empty()) error = "Scene package download could not advance";
            return true;
        }
        return true;
    }
    return changed;
}

void HybridWorldScenePackageDownloader::fail(const std::string&)
{
    mGrant.clear();
    mRequestId = 0;
    mPendingAsset.clear();
    mPendingAssetDigest.clear();
    if (!mStagingPath.empty())
    {
        std::error_code ec;
        std::filesystem::remove_all(mStagingPath, ec);
    }
    mState = State::Failed;
}

void HybridWorldScenePackageDownloader::cancel()
{
    if (mState == State::DownloadingManifest || mState == State::DownloadingScene ||
        mState == State::DownloadingCollision || mState == State::DownloadingHeightmap)
    {
        mDelivery.stop();
        fail("Scene package download cancelled");
    }
}

} // namespace hybridworld
