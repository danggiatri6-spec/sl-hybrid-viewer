/**
 * @file sl_avatar_appearance_snapshot.h
 * @brief Device-local snapshot of the current user's worn SL appearance.
 *
 * This snapshot is an internal Viewer cache descriptor. It is not an
 * inventory export and must never be sent to InRealm presence/network APIs.
 */

#ifndef LL_SL_AVATAR_APPEARANCE_SNAPSHOT_H
#define LL_SL_AVATAR_APPEARANCE_SNAPSHOT_H

#include "llsd.h"

#include <string>

class LLSlAvatarAppearanceSnapshot
{
public:
    // Captures only the current user's worn wearable asset references and
    // currently available baked texture references. All identifiers in the
    // returned LLSD are device-local cache lookup keys, not network fields.
    static bool capture(LLSD& snapshot, std::string& error);
};

#endif // LL_SL_AVATAR_APPEARANCE_SNAPSHOT_H
