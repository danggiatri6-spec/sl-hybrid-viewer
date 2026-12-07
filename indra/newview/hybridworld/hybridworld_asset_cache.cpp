#include "hybridworld_asset_cache.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <atomic>
#include <fstream>
#include <limits>
#include <system_error>
#include <vector>
#include <utility>

namespace hybridworld
{
namespace
{
std::atomic<uint64_t> sTemporarySequence{0};
constexpr size_t STREAM_CHUNK_SIZE = 256 * 1024;

bool isRegularFileNoFollow(const std::filesystem::directory_entry& entry)
{
    std::error_code ec;
    const auto status = entry.symlink_status(ec);
    return !ec && std::filesystem::is_regular_file(status);
}
}

HybridWorldAssetCache::Lease::Lease(std::shared_ptr<SharedState> state, std::string hash,
                                    std::filesystem::path path)
    : mState(std::move(state)), mHash(std::move(hash)), mPath(std::move(path))
{
}

HybridWorldAssetCache::Lease::Lease(Lease&& other) noexcept
    : mState(std::move(other.mState)), mHash(std::move(other.mHash)), mPath(std::move(other.mPath))
{
}

HybridWorldAssetCache::Lease& HybridWorldAssetCache::Lease::operator=(Lease&& other) noexcept
{
    if (this != &other)
    {
        reset();
        mState = std::move(other.mState);
        mHash = std::move(other.mHash);
        mPath = std::move(other.mPath);
    }
    return *this;
}

HybridWorldAssetCache::Lease::~Lease()
{
    reset();
}

void HybridWorldAssetCache::Lease::reset()
{
    if (mState && !mHash.empty())
    {
        std::lock_guard<std::mutex> lock(mState->mutex);
        auto it = mState->active.find(mHash);
        if (it != mState->active.end())
        {
            if (it->second > 1) --it->second;
            else mState->active.erase(it);
        }
    }
    mState.reset();
    mHash.clear();
    mPath.clear();
}

HybridWorldAssetCache::HybridWorldAssetCache(std::filesystem::path root, uint64_t budget_bytes,
                                             Sha256File sha256_file)
    : mRoot(std::move(root)),
      mObjectRoot(mRoot / "sha256"),
      mBudgetBytes(budget_bytes),
      mSha256File(std::move(sha256_file)),
      mLeaseState(std::make_shared<SharedState>())
{
}

HybridWorldAssetCache::~HybridWorldAssetCache() = default;

bool HybridWorldAssetCache::isValidSha256(const std::string& value)
{
    if (value.size() != 64) return false;
    for (unsigned char ch : value)
    {
        if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) return false;
    }
    return true;
}

std::filesystem::path HybridWorldAssetCache::pathForHash(const std::string& hash) const
{
    return mObjectRoot / hash.substr(0, 2) / hash;
}

bool HybridWorldAssetCache::initialize(std::string& out_error)
{
    std::lock_guard<std::mutex> lock(mMutex);
    mVerified.clear(); // Re-verify disk contents after every process start.
    if (mRoot.empty())
    {
        out_error = "HybridWorld cache root path is empty";
        return false;
    }
    if (!mSha256File)
    {
        out_error = "A vetted SHA-256 provider is required before cache initialization";
        return false;
    }
    try
    {
        std::error_code ec;
        if (std::filesystem::exists(mRoot, ec) && !ec)
        {
            const auto existing_status = std::filesystem::symlink_status(mRoot, ec);
            if (ec || std::filesystem::is_symlink(existing_status) || !std::filesystem::is_directory(existing_status))
            {
                out_error = "HybridWorld cache root must be a real directory, not a symlink";
                return false;
            }
        }
        ec.clear();
        std::filesystem::create_directories(mObjectRoot, ec);
        if (ec)
        {
            out_error = "Unable to create HybridWorld cache directory: " + ec.message();
            return false;
        }
        const auto status = std::filesystem::symlink_status(mRoot, ec);
        if (ec || std::filesystem::is_symlink(status) || !std::filesystem::is_directory(status))
        {
            out_error = "HybridWorld cache root must be a real directory, not a symlink";
            return false;
        }
        return enforceBudget(out_error);
    }
    catch (const std::filesystem::filesystem_error& error)
    {
        out_error = error.what();
        return false;
    }
}

bool HybridWorldAssetCache::verifyFile(const std::filesystem::path& path,
                                       const std::string& expected_hash, uint64_t expected_size,
                                       std::string& out_error) const
{
    if (!mSha256File)
    {
        out_error = "No SHA-256 provider is configured";
        return false;
    }

    std::error_code ec;
    const auto root_status = std::filesystem::symlink_status(mRoot, ec);
    if (ec || std::filesystem::is_symlink(root_status) || !std::filesystem::is_directory(root_status))
    {
        out_error = "HybridWorld cache root is unavailable or unsafe";
        return false;
    }
    const auto object_root_status = std::filesystem::symlink_status(mObjectRoot, ec);
    if (ec || std::filesystem::is_symlink(object_root_status) || !std::filesystem::is_directory(object_root_status))
    {
        out_error = "HybridWorld object directory is unavailable or unsafe";
        return false;
    }
    const auto shard_status = std::filesystem::symlink_status(path.parent_path(), ec);
    if (ec || std::filesystem::is_symlink(shard_status) || !std::filesystem::is_directory(shard_status))
    {
        out_error = "HybridWorld cache shard is unavailable or unsafe";
        return false;
    }
    const auto status = std::filesystem::symlink_status(path, ec);
    if (ec || std::filesystem::is_symlink(status) || !std::filesystem::is_regular_file(status))
    {
        out_error = "Cache object is missing or is not a regular file";
        return false;
    }
    const uint64_t size = std::filesystem::file_size(path, ec);
    if (ec || size != expected_size)
    {
        out_error = "Cached object size does not match the manifest";
        return false;
    }

    std::string actual_hash;
    if (!mSha256File(path, actual_hash) || actual_hash != expected_hash)
    {
        out_error = "Cached object SHA-256 verification failed";
        return false;
    }
    return true;
}

bool HybridWorldAssetCache::touch(const std::filesystem::path& path, std::string& out_error) const
{
    std::error_code ec;
    std::filesystem::last_write_time(path, std::filesystem::file_time_type::clock::now(), ec);
    if (ec)
    {
        out_error = "Unable to update HybridWorld cache access time: " + ec.message();
        return false;
    }
    return true;
}

bool HybridWorldAssetCache::acquire(const std::string& sha256, Lease& out_lease,
                                    std::string& out_error)
{
    out_lease.reset();
    if (!isValidSha256(sha256))
    {
        out_error = "Invalid SHA-256 cache key";
        return false;
    }

    std::lock_guard<std::mutex> lock(mMutex);
    const auto path = pathForHash(sha256);
    std::error_code ec;
    const auto root_status = std::filesystem::symlink_status(mRoot, ec);
    if (ec || std::filesystem::is_symlink(root_status) || !std::filesystem::is_directory(root_status))
    {
        out_error = "HybridWorld cache root is unavailable or unsafe";
        return false;
    }
    const auto object_root_status = std::filesystem::symlink_status(mObjectRoot, ec);
    if (ec || std::filesystem::is_symlink(object_root_status) || !std::filesystem::is_directory(object_root_status))
    {
        out_error = "HybridWorld object directory is unavailable or unsafe";
        return false;
    }
    const auto shard_status = std::filesystem::symlink_status(path.parent_path(), ec);
    if (ec || std::filesystem::is_symlink(shard_status) || !std::filesystem::is_directory(shard_status))
    {
        out_error = "HybridWorld cache shard is unavailable or unsafe";
        return false;
    }
    const auto file_status = std::filesystem::symlink_status(path, ec);
    if (ec || std::filesystem::is_symlink(file_status) || !std::filesystem::is_regular_file(file_status))
    {
        out_error = "HybridWorld asset is not cached as a regular file";
        return false;
    }
    const uint64_t size = std::filesystem::file_size(path, ec);
    const auto write_time = std::filesystem::last_write_time(path, ec);
    if (ec)
    {
        out_error = "Unable to inspect cached HybridWorld asset";
        return false;
    }
    auto verified = mVerified.find(sha256);
    const bool already_verified = verified != mVerified.end() &&
        verified->second.size == size && verified->second.write_time == write_time;
    if (!already_verified && !verifyFile(path, sha256, size, out_error))
    {
        mVerified.erase(sha256);
        std::error_code remove_error;
        std::filesystem::remove(path, remove_error);
        return false;
    }
    if (!already_verified) mVerified[sha256] = VerifiedFile{size, write_time};
    if (!touch(path, out_error)) return false;
    const auto touched_time = std::filesystem::last_write_time(path, ec);
    if (!ec) mVerified[sha256] = VerifiedFile{size, touched_time};
    {
        std::lock_guard<std::mutex> lease_lock(mLeaseState->mutex);
        ++mLeaseState->active[sha256];
    }
    out_lease = Lease(mLeaseState, sha256, path);
    return true;
}

bool HybridWorldAssetCache::store(const std::string& sha256, std::istream& input,
                                  uint64_t expected_size, uint64_t max_size,
                                  Lease& out_lease, std::string& out_error)
{
    out_lease.reset();
    if (!isValidSha256(sha256))
    {
        out_error = "Invalid SHA-256 cache key";
        return false;
    }
    if (expected_size > max_size)
    {
        out_error = "Asset exceeds the configured maximum size";
        return false;
    }

    std::lock_guard<std::mutex> lock(mMutex);
    const auto final_path = pathForHash(sha256);
    const auto shard = final_path.parent_path();
    std::error_code ec;
    std::filesystem::create_directories(shard, ec);
    if (ec)
    {
        out_error = "Unable to create cache shard: " + ec.message();
        return false;
    }
    const auto shard_status = std::filesystem::symlink_status(shard, ec);
    if (ec || std::filesystem::is_symlink(shard_status) || !std::filesystem::is_directory(shard_status))
    {
        out_error = "Cache shard is not a safe directory";
        return false;
    }

    const uint64_t sequence = sTemporarySequence.fetch_add(1);
    const auto nonce = static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
    const auto temp_path = shard / (sha256 + ".part." + std::to_string(nonce) + "." + std::to_string(sequence));
    std::ofstream output(temp_path, std::ios::binary | std::ios::out | std::ios::trunc);
    if (!output)
    {
        out_error = "Unable to create temporary cache object";
        return false;
    }

    std::array<char, STREAM_CHUNK_SIZE> buffer{};
    uint64_t total = 0;
    while (input)
    {
        input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const std::streamsize count = input.gcount();
        if (count <= 0) break;
        const uint64_t chunk = static_cast<uint64_t>(count);
        if (chunk > max_size - total || chunk > expected_size - std::min(expected_size, total))
        {
            output.close();
            std::filesystem::remove(temp_path, ec);
            out_error = "Asset stream exceeds its declared or configured size";
            return false;
        }
        output.write(buffer.data(), count);
        if (!output)
        {
            output.close();
            std::filesystem::remove(temp_path, ec);
            out_error = "Failed while writing temporary cache object";
            return false;
        }
        total += chunk;
    }
    if (input.bad() || total != expected_size)
    {
        output.close();
        std::filesystem::remove(temp_path, ec);
        out_error = "Asset stream was interrupted or did not match its declared size";
        return false;
    }
    output.flush();
    if (!output)
    {
        output.close();
        std::filesystem::remove(temp_path, ec);
        out_error = "Unable to flush temporary cache object";
        return false;
    }
    output.close();

    if (!verifyFile(temp_path, sha256, expected_size, out_error))
    {
        std::filesystem::remove(temp_path, ec);
        return false;
    }

    // If a valid object already exists, preserve it and discard the duplicate.
    if (std::filesystem::exists(final_path, ec) && !ec)
    {
        std::string existing_error;
        if (verifyFile(final_path, sha256, expected_size, existing_error))
        {
            std::filesystem::remove(temp_path, ec);
        }
        else
        {
            std::filesystem::remove(final_path, ec);
            ec.clear();
            std::filesystem::rename(temp_path, final_path, ec);
        }
    }
    else
    {
        ec.clear();
        std::filesystem::rename(temp_path, final_path, ec);
    }

    if (ec)
    {
        std::error_code cleanup_error;
        std::filesystem::remove(temp_path, cleanup_error);
        // Another process may have atomically installed the same content.
        std::string winner_error;
        if (!verifyFile(final_path, sha256, expected_size, winner_error))
        {
            out_error = "Unable to atomically install cache object: " + ec.message();
            return false;
        }
    }

    if (!touch(final_path, out_error)) return false;
    const auto installed_size = std::filesystem::file_size(final_path, ec);
    const auto installed_time = std::filesystem::last_write_time(final_path, ec);
    if (ec)
    {
        out_error = "Unable to index installed HybridWorld cache object";
        return false;
    }
    mVerified[sha256] = VerifiedFile{installed_size, installed_time};
    {
        std::lock_guard<std::mutex> lease_lock(mLeaseState->mutex);
        ++mLeaseState->active[sha256];
    }
    out_lease = Lease(mLeaseState, sha256, final_path);

    // Do not evict the object just inserted: its lease is active.
    if (!enforceBudget(out_error))
    {
        // Keep the verified, leased object; quota pressure is reported to caller.
        return true;
    }
    return true;
}

bool HybridWorldAssetCache::scan(Usage& usage, std::unordered_map<std::string, Entry>& entries,
                                 std::string& out_error) const
{
    usage = Usage{};
    usage.budget_bytes = mBudgetBytes;
    entries.clear();
    std::error_code ec;
    if (!std::filesystem::exists(mObjectRoot, ec)) return !ec;
    const auto object_root_status = std::filesystem::symlink_status(mObjectRoot, ec);
    if (ec || std::filesystem::is_symlink(object_root_status) || !std::filesystem::is_directory(object_root_status))
    {
        out_error = "HybridWorld object directory is unavailable or unsafe";
        return false;
    }
    if (ec)
    {
        out_error = "Unable to inspect cache directory: " + ec.message();
        return false;
    }

    for (std::filesystem::directory_iterator shard_it(mObjectRoot, ec), end; !ec && shard_it != end; shard_it.increment(ec))
    {
        const auto shard_status = shard_it->symlink_status(ec);
        if (ec) break;
        const std::string shard_name = shard_it->path().filename().string();
        const bool valid_shard_name = shard_name.size() == 2 &&
            ((shard_name[0] >= '0' && shard_name[0] <= '9') || (shard_name[0] >= 'a' && shard_name[0] <= 'f')) &&
            ((shard_name[1] >= '0' && shard_name[1] <= '9') || (shard_name[1] >= 'a' && shard_name[1] <= 'f'));
        if (!valid_shard_name || std::filesystem::is_symlink(shard_status) ||
            !std::filesystem::is_directory(shard_status)) continue;
        for (std::filesystem::directory_iterator file_it(shard_it->path(), ec), file_end; !ec && file_it != file_end; file_it.increment(ec))
        {
            if (!isRegularFileNoFollow(*file_it)) continue;
            const std::string hash = file_it->path().filename().string();
            if (!isValidSha256(hash) || hash.compare(0, 2, shard_name) != 0) continue;
            const uint64_t size = file_it->file_size(ec);
            if (ec) break;
            const auto access = file_it->last_write_time(ec);
            if (ec) break;
            entries.emplace(hash, Entry{file_it->path(), size, access});
            if (size > std::numeric_limits<uint64_t>::max() - usage.bytes)
            {
                out_error = "HybridWorld cache size accounting overflow";
                return false;
            }
            usage.bytes += size;
            ++usage.entries;
        }
        if (ec) break;
    }
    if (ec)
    {
        out_error = "Unable to scan HybridWorld cache: " + ec.message();
        return false;
    }
    return true;
}

bool HybridWorldAssetCache::enforceBudget(std::string& out_error)
{
    Usage usage;
    std::unordered_map<std::string, Entry> entries;
    if (!scan(usage, entries, out_error)) return false;
    if (usage.bytes <= mBudgetBytes) return true;

    std::vector<std::pair<std::string, Entry>> candidates;
    candidates.reserve(entries.size());
    {
        std::lock_guard<std::mutex> lease_lock(mLeaseState->mutex);
        for (const auto& item : entries)
        {
            auto active = mLeaseState->active.find(item.first);
            if (active == mLeaseState->active.end() || active->second == 0)
                candidates.push_back(item);
        }
    }
    std::sort(candidates.begin(), candidates.end(), [](const auto& a, const auto& b)
    {
        return a.second.last_access < b.second.last_access;
    });

    const uint64_t target = mBudgetBytes - (mBudgetBytes / 10);
    for (const auto& candidate : candidates)
    {
        if (usage.bytes <= target) break;
        std::error_code ec;
        if (std::filesystem::remove(candidate.second.path, ec) && !ec)
        {
            usage.bytes -= candidate.second.size;
            --usage.entries;
            mVerified.erase(candidate.first);
        }
    }
    if (usage.bytes > mBudgetBytes)
    {
        out_error = "HybridWorld cache is over budget; all remaining objects may be in use";
        return false;
    }
    return true;
}

void HybridWorldAssetCache::setBudget(uint64_t budget_bytes)
{
    std::lock_guard<std::mutex> lock(mMutex);
    mBudgetBytes = budget_bytes;
    std::string ignored;
    enforceBudget(ignored);
}

HybridWorldAssetCache::Usage HybridWorldAssetCache::getUsage() const
{
    std::lock_guard<std::mutex> lock(mMutex);
    Usage usage;
    std::unordered_map<std::string, Entry> entries;
    std::string ignored;
    scan(usage, entries, ignored);
    return usage;
}

bool HybridWorldAssetCache::clearUnused(std::string& out_error)
{
    std::lock_guard<std::mutex> lock(mMutex);
    Usage usage;
    std::unordered_map<std::string, Entry> entries;
    if (!scan(usage, entries, out_error)) return false;
    for (const auto& item : entries)
    {
        bool active = false;
        {
            std::lock_guard<std::mutex> lease_lock(mLeaseState->mutex);
            auto it = mLeaseState->active.find(item.first);
            active = it != mLeaseState->active.end() && it->second > 0;
        }
        if (!active)
        {
            std::error_code ec;
            std::filesystem::remove(item.second.path, ec);
            if (!ec) mVerified.erase(item.first);
            if (ec)
            {
                out_error = "Unable to clear unused cache object: " + ec.message();
                return false;
            }
        }
    }
    return true;
}

} // namespace hybridworld
