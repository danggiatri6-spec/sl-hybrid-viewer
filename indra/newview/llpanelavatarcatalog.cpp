/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

/**
 * @file llpanelavatarcatalog.cpp
 * @brief Local, offline-capable avatar catalog tab.
 */

#include "llviewerprecompiledheaders.h"

#include "llpanelavatarcatalog.h"

#include "llavatarcatalogstorage.h"
#include "llinventorymodel.h"
#include "llstring.h"
#include "llviewerfoldertype.h"
#include "lltextbox.h"
#include "llui.h"

#include <string>

static LLPanelInjector<LLPanelAvatarCatalog> t_avatar_catalog("avatar_catalog");

LLPanelAvatarCatalog::LLPanelAvatarCatalog()
{
}

bool LLPanelAvatarCatalog::postBuild()
{
    return getChild<LLTextBox>("catalog_empty_state") != nullptr;
}

void LLPanelAvatarCatalog::onOpen(const LLSD& key)
{
    LLPanel::onOpen(key);
    refreshStatus();
}

void LLPanelAvatarCatalog::refreshStatus()
{
    LLSD entries;
    LLTextBox* status = getChild<LLTextBox>("catalog_empty_state");
    if (!status)
    {
        return;
    }

    if (!LLAvatarCatalogStorage::load(entries))
    {
        status->setText(LLStringExplicit("The local catalog is unavailable until your Inventory is loaded, "
                        "or its saved account data could not be read."));
        return;
    }

    if (entries.size() == 0)
    {
        status->setText(LLStringExplicit("Your local catalog is empty. Add a saved Outfit folder to begin."));
        return;
    }

    // The local catalog stores folder IDs, not wearable assets. Revalidate each
    // binding against the live SL Inventory every time the tab is opened so
    // deleted, moved to trash, or otherwise unavailable folders are not offered
    // as wearable catalog entries.
    const LLUUID trash_id = gInventory.findCategoryUUIDForType(LLFolderType::FT_TRASH);
    S32 valid_outfits = 0;
    S32 unavailable_outfits = 0;
    for (S32 index = 0; index < entries.size(); ++index)
    {
        const LLUUID outfit_id = entries[index]["outfit_id"].asUUID();
        LLViewerInventoryCategory* category =
            outfit_id.isNull() ? nullptr : gInventory.getCategory(outfit_id);

        const bool is_in_trash = category && trash_id.notNull() &&
                                 gInventory.isObjectDescendentOf(outfit_id, trash_id);
        if (category && category->getPreferredType() == LLFolderType::FT_OUTFIT &&
            !is_in_trash)
        {
            ++valid_outfits;
        }
        else
        {
            ++unavailable_outfits;
        }
    }

    std::string message = std::to_string(valid_outfits) +
                         " available Outfit folders in your local catalog.";
    if (unavailable_outfits > 0)
    {
        message += " " + std::to_string(unavailable_outfits) +
                   " saved entr" + (unavailable_outfits == 1 ? "y is" : "ies are") +
                   " unavailable in the current Inventory; remove or restore the "
                   "corresponding folder to resolve it.";
    }
    status->setText(message);
}

void LLPanelAvatarCatalog::onFilterSubStringChanged(
    const std::string& new_string, const std::string& old_string)
{
    // Local catalog filtering is added with the catalog data provider.
}

bool LLPanelAvatarCatalog::isActionEnabled(const LLSD& userdata)
{
    // No catalog actions are exposed until an entry has a verified
    // account/grid-scoped Inventory binding.
    return false;
}

void LLPanelAvatarCatalog::updateMenuItemsVisibility()
{
}

LLToggleableMenu* LLPanelAvatarCatalog::getGearMenu()
{
    return nullptr;
}

LLToggleableMenu* LLPanelAvatarCatalog::getSortMenu()
{
    return nullptr;
}

bool LLPanelAvatarCatalog::getTrashMenuVisible()
{
    return false;
}
