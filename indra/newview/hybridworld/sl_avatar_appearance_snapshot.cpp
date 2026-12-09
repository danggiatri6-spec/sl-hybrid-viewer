#include "llviewerprecompiledheaders.h"

#include "sl_avatar_appearance_snapshot.h"

#include "llagentwearables.h"
#include "llavatarappearancedefines.h"
#include "llvoavatarself.h"
#include "llviewerwearable.h"

bool LLSlAvatarAppearanceSnapshot::capture(LLSD& snapshot, std::string& error)
{
    snapshot = LLSD();
    error.clear();

    if (!isAgentAvatarValid())
    {
        error = "The current SL avatar is not ready.";
        return false;
    }

    snapshot = LLSD::emptyMap();
    snapshot["schema_version"] = 1;
    snapshot["scope"] = "device_private_only";
    snapshot["wearables"] = LLSD::emptyArray();
    snapshot["baked_textures"] = LLSD::emptyArray();

    for (S32 type_index = 0; type_index < LLWearableType::WT_COUNT; ++type_index)
    {
        const auto type = static_cast<LLWearableType::EType>(type_index);
        const U32 count = gAgentWearables.getWearableCount(type);

        for (U32 wearable_index = 0; wearable_index < count; ++wearable_index)
        {
            const LLViewerWearable* wearable =
                gAgentWearables.getViewerWearable(type, wearable_index);
            if (!wearable || wearable->getAssetID().isNull())
            {
                continue;
            }

            LLSD entry = LLSD::emptyMap();
            entry["wearable_type"] = type_index;
            entry["wearable_index"] = wearable_index;
            entry["source_asset_id"] = wearable->getAssetID().asString();
            snapshot["wearables"].append(entry);
        }
    }

    for (S32 baked_index = 0;
         baked_index < LLAvatarAppearanceDefines::BAKED_NUM_INDICES;
         ++baked_index)
    {
        const auto baked_type =
            static_cast<LLAvatarAppearanceDefines::EBakedTextureIndex>(baked_index);
        const LLUUID& texture_id = gAgentAvatarp->grabBakedTexture(baked_type);
        if (texture_id.isNull())
        {
            continue;
        }

        LLSD entry = LLSD::emptyMap();
        entry["baked_index"] = baked_index;
        entry["source_texture_id"] = texture_id.asString();
        snapshot["baked_textures"].append(entry);
    }

    snapshot["wearable_count"] = snapshot["wearables"].size();
    snapshot["baked_texture_count"] = snapshot["baked_textures"].size();
    return true;
}
