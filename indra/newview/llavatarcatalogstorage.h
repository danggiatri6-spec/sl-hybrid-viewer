/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

/**
 * @file llavatarcatalogstorage.h
 * @brief Account-scoped local metadata for the Avatar Catalog.
 *
 * Outfit contents and permissions remain in Second Life Inventory. This
 * store contains presentation metadata and references to native FT_OUTFIT
 * folders only; it never copies wearable assets.
 */

#ifndef LL_LLAVATARCATALOGSTORAGE_H
#define LL_LLAVATARCATALOGSTORAGE_H

#include "llsd.h"
#include "lluuid.h"

class LLAvatarCatalogStorage
{
public:
    // Returns false until a logged-in account and its Inventory root exist.
    static bool load(LLSD& entries);

    // Adds or updates presentation metadata for a native Outfit folder.
    // The caller must validate that outfit_id is a current-account FT_OUTFIT.
    static bool upsert(const LLUUID& outfit_id,
                       const std::string& title,
                       const std::string& description = std::string(),
                       const std::string& tags = std::string(),
                       bool favorite = false);

    static bool remove(const LLUUID& outfit_id);

private:
    static bool readDocument(LLSD& document);
    static bool writeDocument(const LLSD& document);
    static bool getAccountScope(LLUUID& owner_id, LLUUID& inventory_root_id,
                                std::string& filename);
};

#endif // LL_LLAVATARCATALOGSTORAGE_H
