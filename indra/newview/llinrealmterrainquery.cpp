/**
 * @file llinrealmterrainquery.cpp
 * @brief Scene-local InRealm terrain query primitives
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer integration for the Second Life Viewer.
 * Copyright (C) 2026, InRealm contributors.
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
 * $/LicenseInfo$
 */
/**
 * @file llinrealmterrainquery.cpp
 * @brief InRealm scene-local terrain query primitives.
 *
 * The implementation is intentionally header-only so the value/query contract
 * can be reused by scene adapters without linking LLWorld or SL region code.
 */
#include "llviewerprecompiledheaders.h"
#include "llinrealmterrainquery.h"
