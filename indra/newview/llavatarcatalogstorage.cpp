/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

/**
 * @file llavatarcatalogstorage.cpp
 * @brief Account-scoped local metadata persistence for Avatar Catalog.
 */

#include "llviewerprecompiledheaders.h"

#include "llavatarcatalogstorage.h"

#include "llagent.h"
#include "lldir.h"
#include "llinventorymodel.h"
#include "llfile.h"
#include "llsdserialize.h"

#include <cerrno>
#include <fstream>

bool LLAvatarCatalogStorage::getAccountScope(LLUUID& owner_id,
                                             LLUUID& inventory_root_id,
                                             std::string& filename)
{
    owner_id = gAgent.getID();
    inventory_root_id = gInventory.getRootFolderID();

    if (owner_id.isNull() || inventory_root_id.isNull() || !gDirUtilp)
    {
        return false;
    }

    // LL_PATH_PER_SL_ACCOUNT isolates the file by the logged-in SL account.
    // The owner and Inventory-root UUIDs inside the document provide a second
    // guard against loading stale metadata under a different account/grid.
    filename = gDirUtilp->getExpandedFilename(LL_PATH_PER_SL_ACCOUNT,
                                               "avatar_catalog.xml");
    return !filename.empty();
}

bool LLAvatarCatalogStorage::readDocument(LLSD& document)
{
    LLUUID owner_id;
    LLUUID inventory_root_id;
    std::string filename;
    if (!getAccountScope(owner_id, inventory_root_id, filename))
    {
        return false;
    }

    // A missing file is a valid first-run state. Any other stat/open error
    // must remain an error; treating it as an empty catalog could overwrite
    // metadata after a temporary permissions or filesystem problem.
    llstat file_status;
    errno = 0;
    if (LLFile::stat(filename, &file_status) != 0)
    {
        if (errno != ENOENT)
        {
            return false;
        }

        document = LLSD::emptyMap();
        document["version"] = 1;
        document["owner_id"] = owner_id;
        document["inventory_root_id"] = inventory_root_id;
        document["entries"] = LLSD::emptyArray();
        return true;
    }

    std::ifstream input(filename.c_str(), std::ios::in | std::ios::binary);
    if (!input.is_open())
    {
        return false;
    }

    LLSD loaded;
    if (LLSDSerialize::fromXML(loaded, input) < 0 || !loaded.isMap())
    {
        return false;
    }

    if (loaded["owner_id"].asUUID() != owner_id ||
        loaded["inventory_root_id"].asUUID() != inventory_root_id)
    {
        // Never silently mix catalogs across accounts or Inventory roots.
        return false;
    }

    if (!loaded["entries"].isArray())
    {
        return false;
    }

    document = loaded;
    return true;
}

bool LLAvatarCatalogStorage::writeDocument(const LLSD& document)
{
    LLUUID owner_id;
    LLUUID inventory_root_id;
    std::string filename;
    if (!getAccountScope(owner_id, inventory_root_id, filename))
    {
        return false;
    }

    if (document["owner_id"].asUUID() != owner_id ||
        document["inventory_root_id"].asUUID() != inventory_root_id ||
        !document["entries"].isArray())
    {
        return false;
    }

    // Write beside the destination, then replace it only after the complete
    // XML document has been flushed successfully. This avoids truncating the
    // last good catalog when serialization or disk I/O fails.
    const std::string temporary_filename = filename + ".tmp";
    std::ofstream output(temporary_filename.c_str(),
                         std::ios::out | std::ios::binary | std::ios::trunc);
    if (!output.is_open())
    {
        return false;
    }

    LLSDSerialize::toPrettyXML(document, output);
    output.flush();
    const bool write_succeeded = output.good();
    output.close();
    if (!write_succeeded || output.fail())
    {
        LLFile::remove(temporary_filename);
        return false;
    }

    if (LLFile::rename(temporary_filename, filename) != 0)
    {
        LLFile::remove(temporary_filename);
        return false;
    }

    return true;
}

bool LLAvatarCatalogStorage::load(LLSD& entries)
{
    LLSD document;
    if (!readDocument(document))
    {
        return false;
    }

    entries = document["entries"];
    return true;
}

bool LLAvatarCatalogStorage::upsert(const LLUUID& outfit_id,
                                    const std::string& title,
                                    const std::string& description,
                                    const std::string& tags,
                                    bool favorite)
{
    if (outfit_id.isNull() || title.empty())
    {
        return false;
    }

    LLSD document;
    if (!readDocument(document))
    {
        return false;
    }

    LLSD& entries = document["entries"];
    S32 index = -1;
    for (S32 i = 0; i < entries.size(); ++i)
    {
        if (entries[i]["outfit_id"].asUUID() == outfit_id)
        {
            index = i;
            break;
        }
    }

    LLSD entry = index >= 0 ? entries[index] : LLSD::emptyMap();
    entry["outfit_id"] = outfit_id;
    entry["title"] = title;
    entry["description"] = description;
    entry["tags"] = tags;
    entry["favorite"] = favorite;

    if (index >= 0)
    {
        entries[index] = entry;
    }
    else
    {
        entries.append(entry);
    }

    return writeDocument(document);
}

bool LLAvatarCatalogStorage::remove(const LLUUID& outfit_id)
{
    if (outfit_id.isNull())
    {
        return false;
    }

    LLSD document;
    if (!readDocument(document))
    {
        return false;
    }

    LLSD retained = LLSD::emptyArray();
    const LLSD& entries = document["entries"];
    for (S32 i = 0; i < entries.size(); ++i)
    {
        if (entries[i]["outfit_id"].asUUID() != outfit_id)
        {
            retained.append(entries[i]);
        }
    }

    document["entries"] = retained;
    return writeDocument(document);
}
