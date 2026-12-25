/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

/**
 * @file llpanelavatarcatalog.h
 * @brief Local, offline-capable avatar catalog tab.
 *
 * This panel is a native Appearance tab. Catalog metadata and previews are
 * local presentation data; SL Inventory remains authoritative for wearable
 * assets and permissions.
 */

#ifndef LL_LLPANELAVATARCATALOG_H
#define LL_LLPANELAVATARCATALOG_H

#include "llpanelappearancetab.h"

class LLPanelAvatarCatalog : public LLPanelAppearanceTab
{
public:
    LLPanelAvatarCatalog();
    virtual ~LLPanelAvatarCatalog() = default;

    bool postBuild() override;
    void onOpen(const LLSD& key) override;

private:
    void refreshStatus();
    void onFilterSubStringChanged(const std::string& new_string,
                                  const std::string& old_string) override;
    bool isActionEnabled(const LLSD& userdata) override;
    void updateMenuItemsVisibility() override;

    LLToggleableMenu* getGearMenu() override;
    LLToggleableMenu* getSortMenu() override;
    bool getTrashMenuVisible() override;
};

#endif // LL_LLPANELAVATARCATALOG_H
