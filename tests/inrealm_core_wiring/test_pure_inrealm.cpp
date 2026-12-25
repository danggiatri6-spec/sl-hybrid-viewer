/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#include "../../hybridworld/inrealm_mode/inrealm_parcel_filter.h"
#include "../../hybridworld/inrealm_mode/inrealm_asset_limits_policy.h"
#include <cassert>
#include <cmath>
#include <iostream>
#include <limits>

using namespace hybridworld::inrealm;
using namespace hybridworld::inrealm::policy;

static std::vector<std::uint8_t> makeFakePng(std::uint32_t w, std::uint32_t h)
{
    std::vector<std::uint8_t> b(33, 0);
    const std::uint8_t sig[8] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
    for (int i = 0; i < 8; ++i) b[i] = sig[i];
    b[11] = 13; // chunk len = 13
    b[12] = 'I'; b[13] = 'H'; b[14] = 'D'; b[15] = 'R';
    b[16] = static_cast<std::uint8_t>(w >> 24); b[17] = static_cast<std::uint8_t>(w >> 16);
    b[18] = static_cast<std::uint8_t>(w >> 8); b[19] = static_cast<std::uint8_t>(w);
    b[20] = static_cast<std::uint8_t>(h >> 24); b[21] = static_cast<std::uint8_t>(h >> 16);
    b[22] = static_cast<std::uint8_t>(h >> 8); b[23] = static_cast<std::uint8_t>(h);
    return b;
}

int main()
{
    // --- Parcel filter tests (compiles real inrealm_parcel_filter.cpp) ---
    InRealmParcelFilter filter;
    ParcelIsolationConfig cfg;
    cfg.enabled = false;
    cfg.self_avatar_uuid = "self-uuid";
    cfg.hide_outside_objects = true;
    cfg.hide_outside_avatars = true;
    cfg.active_parcel_local_id = -1;
    cfg.active_parcel_uuid.clear();
    filter.setConfig(cfg);

    // Standard SL: never filter anything even with unresolved parcel.
    assert(filter.shouldRenderSlObject("o1", "other", 99, "", false));
    assert(filter.shouldRenderSlAvatar("other-av", 99, ""));

    // InRealm mode with unresolved parcel: fail-closed for others, preserve self/HUD/attachments.
    cfg.enabled = true;
    filter.setConfig(cfg);
    assert(!filter.shouldRenderSlObject("o1", "other", 99, "", false));
    assert(!filter.shouldRenderSlAvatar("other-av", -1, ""));
    assert(!filter.shouldRenderSlAvatar("other-av", 7, ""));
    assert(filter.shouldRenderSlAvatar("self-uuid", -1, ""));
    assert(filter.shouldRenderSlObject("hud", "self-uuid", -1, "", true));
    assert(filter.shouldRenderSlObject("worn", "self-uuid", 99, "", true));
    // Unrelated object claiming is_hud_or_attachment owned by other user is NOT exempted:
    assert(!filter.shouldRenderSlObject("other-att", "other-av", -1, "", true));

    // Resolved active parcel by local id:
    cfg.active_parcel_local_id = 5;
    filter.setConfig(cfg);
    assert(filter.shouldRenderSlObject("o1", "other", 5, "", false));
    assert(!filter.shouldRenderSlObject("o2", "other", -1, "", false)); // unresolved object parcel id hidden
    assert(!filter.shouldRenderSlObject("o3", "other", 7, "", false));
    assert(filter.shouldRenderSlAvatar("av-in", 5, ""));
    assert(!filter.shouldRenderSlAvatar("av-out", 7, ""));
    assert(filter.shouldRenderSlAvatar("self-uuid", 7, ""));

    // UUID matching when both parcel uuids supplied:
    cfg.active_parcel_uuid = "parcel-uuid-A";
    filter.setConfig(cfg);
    assert(filter.shouldRenderSlObject("o4", "other", 5, "parcel-uuid-A", false));
    assert(!filter.shouldRenderSlObject("o5", "other", 5, "parcel-uuid-B", false)); // uuid mismatch even same local_id

    // hide_outside flags respected:
    cfg.hide_outside_avatars = false;
    filter.setConfig(cfg);
    assert(filter.shouldRenderSlAvatar("av-out", 99, ""));
    assert(!filter.shouldRenderSlObject("o5", "other", 7, "", false));

    // --- Asset limits policy tests ---
    assert(isValidSha256Hex(std::string(64, 'a')));
    assert(isValidSha256Hex(std::string(64, 'A')));
    assert(!isValidSha256Hex(std::string(63, 'a')));
    assert(!isValidSha256Hex(std::string(64, 'g')));

    std::string err;
    assert(!validateDownloadSize(0, 1024, err));
    assert(validateDownloadSize(512, 1024, err));
    assert(!validateDownloadSize(2048, 1024, err));

    uint32_t w = 0, h = 0;
    assert(validateHeightmapPngHeader(makeFakePng(512, 256), w, h, err));
    assert(w == 512 && h == 256);
    assert(!validateHeightmapPngHeader(makeFakePng(100000, 100000), w, h, err)); // decompression bomb
    assert(!validateHeightmapPngHeader(makeFakePng(4096, 1), w, h, err)); // bad aspect / 4096 side too large & 1<min2
    assert(!validateHeightmapPngHeader(makeFakePng(1, 256), w, h, err)); // below min dim 2
    auto bad_sig = makeFakePng(64, 64);
    bad_sig[0] = 0x00;
    assert(!validateHeightmapPngHeader(bad_sig, w, h, err));

    assert(validateSplatmapPngHeader(makeFakePng(512, 256), 512, 256, err));
    assert(!validateSplatmapPngHeader(makeFakePng(512, 128), 512, 256, err)); // mismatch expected dims

    assert(isFiniteInRange(0.5f, 0.0f, 1.0f));
    assert(isFiniteInRange(0.0f, 0.0f, 1.0f) && isFiniteInRange(1.0f, 0.0f, 1.0f));
    assert(!isFiniteInRange(std::numeric_limits<float>::quiet_NaN(), 0.0f, 1.0f));
    assert(!isFiniteInRange(std::numeric_limits<float>::infinity(), 0.0f, 1.0f));
    assert(!isFiniteInRange(-0.01f, 0.0f, 1.0f));

    // GLB model summary limits
    std::vector<std::pair<std::uint32_t, std::uint32_t>> small_imgs = {{1024, 1024}, {2048, 2048}};
    assert(validateGlbModelLimits(1024 * 1024, 50, 20, 80, 50000, small_imgs, err));
    assert(!validateGlbModelLimits(kMaxGlbBytes + 1, 10, 5, 10, 100, {}, err));
    assert(!validateGlbModelLimits(1024, kMaxGlbNodes + 1, 5, 10, 100, {}, err));
    assert(!validateGlbModelLimits(1024, 10, 5, 10, kMaxGlbVertices + 1, {}, err));
    assert(!validateGlbModelLimits(1024, 10, 5, 10, 100, {{8192, 8192}}, err)); // oversized texture side
    std::vector<std::pair<std::uint32_t, std::uint32_t>> vram_bomb(10, {4096, 4096}); // 160MP total > 128MP
    assert(!validateGlbModelLimits(1024, 10, 5, 10, 100, vram_bomb, err));

    std::cout << "Parcel fail-closed & asset limits policy unit tests OK\n";
    return 0;
}
