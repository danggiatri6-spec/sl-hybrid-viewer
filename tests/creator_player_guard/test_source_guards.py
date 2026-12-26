# $LicenseInfo:firstyear=2026&license=viewerlgpl$
# InRealm Viewer Source Code
# Copyright (C) 2026, InRealm contributors.
# Licensed under the GNU Lesser General Public License, version 2.1.
# $/LicenseInfo$

"""Static source checks that Player guards remain attached to C++ entry points.

This complements test_policy.cpp (which compiles and runs the pure policy).
It does NOT substitute for an MSVC build or live Viewer session test.
"""
from __future__ import annotations

import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
NEWVIEW = ROOT / "indra" / "newview"


def read(name: str) -> str:
    return (NEWVIEW / name).read_text(encoding="utf-8")


def body_from(text: str, start_pos: int) -> str:
    brace = text.index("{", start_pos)
    depth = 0
    for i in range(brace, len(text)):
        ch = text[i]
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                return text[brace : i + 1]
    raise AssertionError("Unbalanced braces in extracted body")


def func_body(text: str, signature: str) -> str:
    # Skip forward declarations: the first matching signature may end in ';'.
    # Extract the body only when its opening brace precedes the next semicolon.
    search_from = 0
    while True:
        idx = text.find(signature, search_from)
        if idx < 0:
            raise ValueError(f"Function definition not found: {signature}")
        brace = text.find("{", idx + len(signature))
        semicolon = text.find(";", idx + len(signature))
        if brace >= 0 and (semicolon < 0 or brace < semicolon):
            return body_from(text, idx)
        search_from = idx + len(signature)


def class_body(text: str, cls_name: str) -> str:
    idx = text.index(f"class {cls_name} ")
    return body_from(text, idx)


GUARD = 'inrealm_gate::isCreatorModeActive()'


class SourceGuardTests(unittest.TestCase):
    def test_full_mode_defaults_to_player(self) -> None:
        settings = (NEWVIEW / "app_settings" / "settings.xml").read_text(encoding="utf-8")
        m = re.search(r"<key>InRealmCreatorMode</key>.*?<key>Value</key>\s*<integer>(\d+)</integer>", settings, re.S)
        self.assertIsNotNone(m)
        self.assertEqual(m.group(1), "0")
        self.assertRegex(settings, r"(?s)<key>InRealmCreatorMode</key>.*?<key>HideFromEditor</key>\s*<integer>1</integer>")

    def test_menufile_upload_listeners_and_picker_callbacks_guarded(self) -> None:
        s = read("llviewermenufile.cpp")
        self.assertIn("return true;", class_body(s, "LLFileEnableUpload"))
        self.assertIn("return inrealm_gate::isCreatorModeActive();", class_body(s, "LLFileEnableUploadBulk"))
        self.assertIn('addEnable(new LLFileEnableUploadBulk(), "File.EnableUploadBulk")', s)
        self.assertIn('function="File.EnableUploadBulk"', read("skins/default/xui/en/menu_viewer.xml"))
        self.assertIn('function="File.EnableUploadBulk"', read("skins/default/xui/en/menu_inventory.xml"))

        for cls in ("LLFileEnableUploadModel", "LLFileEnableUploadMaterial"):
            body = class_body(s, cls)
            self.assertIn(GUARD, body)
            self.assertIn("return false;", body)
        for cls in ("LLFileUploadModel", "LLFileUploadMaterial", "LLFileUploadBulk", "LLFileUploadBulkFolder"):
            self.assertIn(GUARD, class_body(s, cls), cls)
        for cls in ("LLFileUploadImage", "LLFileUploadSound", "LLFileUploadAnim"):
            self.assertNotIn(GUARD, class_body(s, cls), cls)
        single_upload = func_body(s, "void upload_single_file(\n")
        self.assertIn("!inrealm_gate::isCreatorModeActive()", single_upload)
        for allowed_type in ("FFLOAD_IMAGE", "FFLOAD_WAV", "FFLOAD_ANIM"):
            self.assertIn(allowed_type, single_upload)
        self.assertIn(GUARD, func_body(s, "void upload_bulk(const std::vector<std::string>& filtered_filenames"))
        self.assertIn(GUARD, func_body(s, "void upload_bulk(const std::vector<std::string>& filenames, LLFilePicker::ELoadFilter"))

    def test_inventory_upload_and_create_item_guarded(self) -> None:
        inv_fn = read("llinventoryfunctions.cpp")
        self.assertIn("isUploadLocationAction(action)", func_body(inv_fn, "void LLInventoryAction::fileUploadLocation("))
        inv_item = read("llviewerinventory.cpp")
        self.assertIn("isInventoryAuthoringType(type_name)", func_body(inv_item, "void menu_create_inventory_item(LLInventoryPanel* panel, LLUUID dest_id"))

    def test_player_personal_appearance_and_attachment_actions_remain_available(self) -> None:
        # Player Mode is read-only for shared scene authoring, not for the
        # avatar's own inventory, outfit, wearable, or attachment state.
        appearance = read("llappearancemgr.cpp")
        for sig in (
            "void LLAppearanceMgr::wearItemsOnAvatar(",
            "void LLAppearanceMgr::wearItemOnAvatar(",
            "void LLAppearanceMgr::changeOutfit(",
            "void LLAppearanceMgr::takeOffOutfit(",
            "void LLAppearanceMgr::removeItemsFromAvatar(",
            "void LLAppearanceMgr::removeItemFromAvatar(",
        ):
            body = func_body(appearance, sig)
            self.assertNotIn("inrealm_gate::isCreatorModeActive()", body, sig)

        avatar = read("llvoavatarself.cpp")
        for sig in (
            "bool LLVOAvatarSelf::detachObject(",
            "bool LLVOAvatarSelf::detachAttachmentIntoInventory(",
        ):
            body = func_body(avatar, sig)
            self.assertNotIn("inrealm_gate::isCreatorModeActive()", body, sig)

        attachments = read("llattachmentsmgr.cpp")
        self.assertNotIn("inrealm_gate::isCreatorModeActive()", attachments)

    def test_model_preview_and_material_editor_entry_points_guarded(self) -> None:
        mp = read("llfloatermodelpreview.cpp")
        for sig in ("void LLFloaterModelPreview::showModelPreview(", "void LLFloaterModelPreview::loadHighLodModel()", "void LLFloaterModelPreview::onOpen("):
            self.assertIn(GUARD, func_body(mp, sig))
        self.assertIn("closeFloater();", func_body(mp, "void LLFloaterModelPreview::onOpen("))

        me_h = read("llmaterialeditor.h")
        self.assertIn("void onOpen(const LLSD& key) override;", me_h)
        me = read("llmaterialeditor.cpp")
        for sig in (
            "void LLMaterialEditor::onOpen(",
            "void LLMaterialEditor::importMaterial(",
            "void LLMaterialEditor::loadLive()",
            "void LLMaterialEditor::applyToSelection()",
            "void LLMaterialEditor::loadMaterialFromFile(",
            "void LLMaterialEditor::uploadMaterialFromModel(",
        ):
            self.assertIn(GUARD, func_body(me, sig), sig)
        for sig in ("bool LLMaterialEditor::canModifyObjectsMaterial()", "bool LLMaterialEditor::canSaveObjectsMaterial()", "bool LLMaterialEditor::capabilitiesAvailable()"):
            body = func_body(me, sig)
            self.assertIn(GUARD, body)
            self.assertIn("return false;", body)

    def test_selectmgr_godlike_object_requests_guarded(self) -> None:
        sel = read("llselectmgr.cpp")
        self.assertIn(GUARD, func_body(sel, "void LLSelectMgr::sendGodlikeRequest("))

    def test_parcel_instance_mutations_send_exact_region_context(self) -> None:
        bridge = (ROOT / "hybridworld" / "inrealm_mode" / "inrealm_sl_host_bridge.cpp").read_text(encoding="utf-8")
        self.assertIn("bool getCurrentViewerRegionContext(", bridge)
        for sig in (
            "void InRealmSlHostBridge::copyParcelInstanceAsync(",
            "void InRealmSlHostBridge::updateParcelInstanceAsync(",
            "void InRealmSlHostBridge::deleteParcelInstanceAsync(",
            "void InRealmSlHostBridge::rezInventoryItemAsync(",
        ):
            body = func_body(bridge, sig)
            self.assertIn("getCurrentViewerRegionContext(region_name, region_corner)", body, sig)
            self.assertIn("region_name", body, sig)
            self.assertIn("region_corner", body, sig)
            self.assertIn("parcel_request_generation_", body, sig)
        delete_body = func_body(bridge, "void InRealmSlHostBridge::deleteParcelInstanceAsync(")
        self.assertIn('LLURI::escape(region_name)', delete_body)
        self.assertIn('LLURI::escape(region_corner)', delete_body)

    def test_scene_builder_export_and_review_apis_guarded(self) -> None:
        builder = (ROOT / "hybridworld" / "inrealm_mode" / "inrealm_scene_builder.cpp").read_text(encoding="utf-8")
        self.assertIn('#include "../../indra/newview/llinrealmcreatorgate.h"', builder)
        for sig in (
            "bool InRealmSceneBuilder::exportLayoutJson(",
            "bool InRealmSceneBuilder::exportLocalPack(",
            "void InRealmSceneBuilder::saveAndSubmitForReviewAsync(",
        ):
            self.assertIn(GUARD, func_body(builder, sig), sig)
        self.assertIn("Review submission requires Full Mode", func_body(builder, "void InRealmSceneBuilder::saveAndSubmitForReviewAsync("))

    def test_godtools_estate_object_deletion_and_region_flag_writes_guarded(self) -> None:
        god = read("llfloatergodtools.cpp")
        for sig in (
            "void LLPanelObjectTools::onClickDeletePublicOwnedBy()",
            "void LLPanelObjectTools::onClickDeleteAllScriptedOwnedBy()",
            "void LLPanelObjectTools::onClickDeleteAllOwnedBy()",
            "void LLPanelObjectTools::onApplyChanges()",
        ):
            self.assertIn(GUARD, func_body(god, sig), sig)
        callback = func_body(god, "bool LLPanelObjectTools::callbackSimWideDeletes(")
        self.assertIn(GUARD, callback)
        self.assertIn("return false;", callback)

    def test_godtools_arbitrary_object_and_region_requests_guarded(self) -> None:
        god = read("llfloatergodtools.cpp")
        self.assertIn('#include "llinrealmcreatorgate.h"', god)
        for sig in (
            "void LLPanelRequestTools::sendRequest(const std::string& request,",
            "void LLPanelRequestTools::onClickRequest()",
        ):
            self.assertIn(GUARD, func_body(god, sig), sig)

    def test_native_script_queue_actions_guarded(self) -> None:
        vm = read("llviewermenu.cpp")
        body = func_body(vm, "bool queue_actions(LLFloaterScriptQueue* q, const std::string& msg)")
        self.assertIn(GUARD, body)
        self.assertIn("return false;", body)

    def test_script_editor_websocket_task_inventory_mutations_guarded(self) -> None:
        ws = read("llscripteditorws.cpp")
        self.assertIn('#include "llinrealmcreatorgate.h"', ws)
        for sig in (
            "LLSD LLScriptEditorWSServer::handleObjectScriptSetRunning(",
            "LLSD LLScriptEditorWSServer::handleObjectScriptReset(",
            "LLSD LLScriptEditorWSServer::handleObjectScriptResetAll(",
            "LLSD LLScriptEditorWSServer::handleObjectScriptRecompileAll(",
            "LLSD LLScriptEditorWSServer::handleObjectModify(",
            "LLSD LLScriptEditorWSServer::handleObjectItemModify(",
            "LLSD LLScriptEditorWSServer::handleSaveBackToObjectContents(",
            "LLSD LLScriptEditorWSServer::handleObjectContentSave(",
            "LLSD LLScriptEditorWSServer::saveScript(",
            "LLSD LLScriptEditorWSServer::saveNotecard(",
            "LLSD LLScriptEditorWSServer::handleObjectItemDelete(",
            "LLSD LLScriptEditorWSServer::handleObjectUnpublish(",
            "LLSD LLScriptEditorWSServer::handleObjectItemCreate(",
        ):
            self.assertIn(GUARD, func_body(ws, sig), sig)
            self.assertIn("ForbiddenError", func_body(ws, sig), sig)

    def test_model_upload_callback_guarded(self) -> None:
        preview = read("llfloatermodelpreview.cpp")
        self.assertIn(GUARD, func_body(preview, "void LLFloaterModelPreview::onUpload(void* user_data)"))
        self.assertIn(GUARD, func_body(preview, "void LLFloaterModelPreview::onClickCalculateBtn()"))

    def test_material_editor_all_save_upload_entrypoints_guarded(self) -> None:
        me = read("llmaterialeditor.cpp")
        for sig in (
            "void LLMaterialEditor::onClickSave()", "bool LLMaterialEditor::saveIfNeeded()",
            "bool LLMaterialEditor::updateInventoryItem(const std::string &buffer",
            "void LLMaterialEditor::createInventoryItem(const std::string &buffer",
            "void LLMaterialEditor::onClickSaveAs()",
            "void LLMaterialEditor::onSaveAsMsgCallback(const LLSD& notification",
            "void LLMaterialEditor::saveObjectsMaterialAs()",
            "void LLMaterialEditor::saveObjectsMaterialAs(const LLGLTFMaterial* render_material",
            "void LLMaterialEditor::saveTexture(LLImageJ2C* img", "S32 LLMaterialEditor::saveTextures()",
        ):
            self.assertIn(GUARD, func_body(me, sig), sig)

    def test_selectmgr_link_unlink_and_delete_guarded_at_central_level(self) -> None:
        sel = read("llselectmgr.cpp")
        for sig in (
            "void LLSelectMgr::selectDuplicate(", "void LLSelectMgr::repeatDuplicate()",
            "void LLSelectMgr::selectDuplicateOnRay(", "void LLSelectMgr::sendMultipleUpdate(U32 type)",
            "void LLSelectMgr::sendSelectionMove()", "void LLSelectMgr::selectionTexScaleAutofit(",
            "void LLSelectMgr::selectionUpdatePhysics(", "void LLSelectMgr::selectionUpdateTemporary(",
            "void LLSelectMgr::selectionUpdatePhantom(", "bool LLSelectMgr::selectionMove("
        ):
            self.assertIn(GUARD, func_body(sel, sig), sig)
        for sig in (
            "bool LLSelectMgr::linkObjects()", "bool LLSelectMgr::unlinkObjects()",
            "void LLSelectMgr::confirmUnlinkObjects(", "void LLSelectMgr::sendLink()", "void LLSelectMgr::sendDelink()",
            "void LLSelectMgr::selectForceDelete()", "void LLSelectMgr::selectDelete()", "void LLSelectMgr::doDelete()",
        ):
            self.assertIn(GUARD, func_body(sel, sig), sig)
        can_del = func_body(sel, "bool LLSelectMgr::canDoDelete() const")
        self.assertIn(GUARD, can_del)
        self.assertIn("return false;", can_del)

    def test_object_edit_owner_and_return_menu_handlers_guarded(self) -> None:
        vm = read("llviewermenu.cpp")
        for sig in (
            "void handle_object_owner_permissive()", "void handle_object_owner_self()",
            "void handle_object_lock()", "void handle_object_edit()",
            "void handle_object_edit_gltf_material()", "void handle_object_return()",
        ):
            self.assertIn(GUARD, func_body(vm, sig), sig)
        for sig in ("bool enable_object_edit()", "bool enable_object_return()"):
            body = func_body(vm, sig)
            self.assertIn(GUARD, body, sig)
            self.assertIn("return false;", body, sig)

    def test_view_menu_delete_and_toolmgr_central_guards(self) -> None:
        vm = read("llviewermenu.cpp")
        sel = read("llselectmgr.cpp")
        self.assertIn(GUARD, func_body(vm, "void handle_object_delete()\n{"))
        self.assertIn(GUARD, func_body(vm, "void handle_force_delete()\n{"))
        self.assertIn("return false;", func_body(vm, "bool enable_object_delete()\n{"))
        # No stray guard inside class LLMenuParcelObserver (regression guard).
        self.assertNotIn(GUARD, class_body(vm, "LLMenuParcelObserver"))
        for sig in ("void handle_link_objects()", "void handle_unlink_objects()"):
            self.assertIn(GUARD, func_body(vm, sig))

        tm = read("lltoolmgr.cpp")
        helper = body_from(tm, tm.index("bool is_inrealm_authoring_tool(const LLTool* tool)"))
        for tool_cls in ("LLToolCompTranslate", "LLToolCompScale", "LLToolCompRotate", "LLToolCompCreate", "LLToolBrushLand", "LLToolFace", "LLToolSelectLand"):
            self.assertIn(f"{tool_cls}::getInstance()", helper)
        self.assertIn("is_inrealm_authoring_tool(tool)", func_body(tm, "void LLToolset::selectTool(LLTool* tool)"))
        self.assertIn("is_inrealm_authoring_tool(tool)", func_body(tm, "void LLToolset::selectToolByIndex("))
        self.assertIn("is_inrealm_authoring_tool(tool)", func_body(tm, "void LLToolMgr::setCurrentTool("))

        for sig in ("void LLViewerObject::sendMaterialUpdate() const", "void LLViewerObject::sendShapeUpdate()", "void LLViewerObject::sendTEUpdate() const"):
            self.assertIn(GUARD, func_body(read("llviewerobject.cpp"), sig), sig)
        self.assertIn("isInRealmAuthoringMessage(message_name)", func_body(sel, "void LLSelectMgr::sendListToRegions(LLObjectSelectionHandle selected_handle"))
        message_guard = body_from(sel, sel.index("static bool isInRealmAuthoringMessage("))
        # ObjectClickAction changes object configuration; Player clicks use grab/touch paths instead.
        for message in ("ObjectClickAction", "ObjectIncludeInSearch", "ObjectDelete", "ObjectDuplicate", "ObjectDuplicateOnRay", "ObjectLink", "ObjectDelink", "DeRezObject", "Undo", "Redo"):
            self.assertIn(f'"{message}"', message_guard)
        self.assertIn('"MultipleObjectUpdate"', message_guard)
        for player_message in ("ObjectBuy", "ObjectAttach", "ObjectDetach", "ObjectGrab", "ObjectDeGrab", "AgentRequestSit"):
            self.assertNotIn(f'message_name == "{player_message}"', message_guard)
        self.assertIn('message_name == "ObjectDrop"', message_guard)

    def test_selection_property_setters_guarded(self) -> None:
        sel = read("llselectmgr.cpp")
        for sig in (
            "bool LLSelectMgr::selectionSetImage(", "bool LLSelectMgr::selectionSetGLTFMaterial(",
            "void LLSelectMgr::selectionSetColor(", "void LLSelectMgr::selectionSetColorOnly(",
            "void LLSelectMgr::selectionSetAlphaOnly(", "void LLSelectMgr::selectionSetBumpmap(",
            "void LLSelectMgr::selectionSetTexGen(", "void LLSelectMgr::selectionSetShiny(",
            "void LLSelectMgr::selectionSetFullbright(", "void LLSelectMgr::selectionSetMedia(",
            "void LLSelectMgr::selectionSetGlow(", "void LLSelectMgr::selectionSetMaterialParams(",
            "void LLSelectMgr::selectionSetPhysicsType(", "void LLSelectMgr::selectionSetFriction(",
            "void LLSelectMgr::selectionSetGravity(", "void LLSelectMgr::selectionSetDensity(",
            "void LLSelectMgr::selectionSetRestitution(", "void LLSelectMgr::selectionSetMaterial(",
            "void LLSelectMgr::selectionSetIncludeInSearch(", "void LLSelectMgr::selectionSetClickAction(",
            "void LLSelectMgr::selectionSetObjectPermissions(", "void LLSelectMgr::selectionSetObjectName(",
            "void LLSelectMgr::selectionSetObjectDescription(", "void LLSelectMgr::selectionSetObjectCategory(",
            "void LLSelectMgr::selectionSetObjectSaleInfo(",
            "void LLSelectMgr::selectionRevertColors(", "void LLSelectMgr::selectionRevertShinyColors(",
            "bool LLSelectMgr::selectionRevertTextures(", "void LLSelectMgr::selectionRevertGLTFMaterials(",
            "void LLSelectMgr::selectionRemoveMaterial(", "void LLSelectMgr::selectDelete(",
            "void LLSelectMgr::selectDuplicate(",
        ):
            body = func_body(sel, sig)
            self.assertIn(GUARD, body, sig)
            self.assertIn("return false;" if sig.startswith("bool ") else "return;", body, sig)

    def test_native_primitive_creation_and_duplicate_guarded(self) -> None:
        placer = read("lltoolplacer.cpp")
        self.assertIn('#include "llinrealmcreatorgate.h"', placer)
        for sig in ("bool LLToolPlacer::addObject(", "bool LLToolPlacer::addDuplicate(", "bool LLToolPlacer::placeObject("):
            body = func_body(placer, sig)
            self.assertIn(GUARD, body, sig)
            self.assertIn("return false;", body, sig)

    def test_scene_save_submits_for_review_without_auto_publishing(self) -> None:
        builder = (ROOT / "hybridworld" / "inrealm_mode" / "inrealm_scene_builder.cpp").read_text(encoding="utf-8")
        self.assertIn("saveAndSubmitForReviewAsync", builder)
        submit = func_body(builder, "void InRealmSceneBuilder::saveAndSubmitForReviewAsync(")
        self.assertIn("/submit-review", submit)
        self.assertIn('st != "pending_review"', submit)
        self.assertNotIn('"/publish"', submit)
        self.assertIn("not live until an InRealm admin approves it", submit)

    def test_world_object_drag_drop_authoring_paths_guarded(self) -> None:
        dnd = read("lltooldraganddrop.cpp")
        self.assertIn('#include "llinrealmcreatorgate.h"', dnd)
        for sig in (
            "bool LLToolDragAndDrop::handleDropMaterialProtections(",
            "void LLToolDragAndDrop::dropTextureAllFaces(", "void LLToolDragAndDrop::dropTextureOneFace(",
            "void LLToolDragAndDrop::dropTexture(", "void LLToolDragAndDrop::dropMesh(",
            "void LLToolDragAndDrop::dropObject(", "void LLToolDragAndDrop::dropInventory(",
        ):
            self.assertIn(GUARD, func_body(dnd, sig), sig)
        for sig in (
            "EAcceptance LLToolDragAndDrop::dad3dRezObjectOnLand(",
            "EAcceptance LLToolDragAndDrop::dad3dRezObjectOnObject(",
            "EAcceptance LLToolDragAndDrop::dad3dRezFromObjectOnLand(",
            "EAcceptance LLToolDragAndDrop::dad3dRezFromObjectOnObject(",
            "EAcceptance LLToolDragAndDrop::dad3dRezScript(",
            "EAcceptance LLToolDragAndDrop::dad3dMeshObject(",
            "EAcceptance LLToolDragAndDrop::dad3dUpdateInventory(",
            "EAcceptance LLToolDragAndDrop::dad3dUpdateInventoryCategory(",
            "EAcceptance LLToolDragAndDrop::dad3dRezCategoryOnObject(",
        ):
            self.assertIn("return ACCEPT_NO;", func_body(dnd, sig), sig)

    def test_gltf_asset_editor_entry_and_transform_guarded(self) -> None:
        editor = read("llfloatergltfasseteditor.cpp")
        self.assertIn('#include "llinrealmcreatorgate.h"', editor)
        for sig in ("void LLFloaterGLTFAssetEditor::onOpen(", "void LLFloaterGLTFAssetEditor::onCommitTransform()"):
            self.assertIn(GUARD, func_body(editor, sig), sig)
        self.assertIn("closeFloater();", func_body(editor, "void LLFloaterGLTFAssetEditor::onOpen("))

    def test_task_inventory_and_media_authoring_paths_guarded(self) -> None:
        obj = read("llviewerobject.cpp")
        for sig in (
            "void LLViewerObject::saveScript(", "void LLViewerObject::createInventoryItem(",
            "void LLViewerObject::moveInventory(", "void LLViewerObject::removeInventory(",
            "void LLViewerObject::updateInventory(", "void LLViewerObject::updateFlags(bool physics_changed)",
        ):
            self.assertIn(GUARD, func_body(obj, sig), sig)
        local_param_change = func_body(obj, "void LLViewerObject::parameterChanged(U16 param_type, LLNetworkData* data")
        self.assertIn(GUARD, local_param_change)
        vol = read("llvovolume.cpp")
        self.assertIn('#include "llinrealmcreatorgate.h"', vol)
        self.assertIn(GUARD, func_body(vol, "void LLVOVolume::sendMediaDataUpdate()"))

    def test_build_floaters_and_startup_restore_use_effective_gate(self) -> None:
        tools = read("llfloatertools.cpp")
        self.assertIn('#include "llinrealmcreatorgate.h"', tools)
        self.assertIn(GUARD, func_body(tools, "void LLFloaterTools::onOpen("))
        self.assertNotIn('gSavedSettings.getBOOL("InRealmCreatorMode")', tools)

        startup = read("llstartup.cpp")
        self.assertIn('#include "llinrealmcreatorgate.h"', startup)
        self.assertIn(GUARD, startup)
        self.assertNotIn('gSavedSettings.getBOOL("InRealmCreatorMode")', startup)
        self.assertIn('gSavedSettings.setBOOL("InRealmCreatorMode", false);', startup)
        self.assertIn("Full-Mode-only tools", startup)

    def test_policy_header_included_where_used(self) -> None:
        for name in ("llviewermenufile.cpp", "llinventoryfunctions.cpp", "llviewerinventory.cpp"):
            self.assertIn('#include "llinrealmauthoringpolicy.h"', read(name), name)

    def test_all_authoring_entrypoints_use_effective_server_gate(self) -> None:
        for name in (
            "llviewermenufile.cpp", "llinventoryfunctions.cpp", "llviewerinventory.cpp",
            "llfloatermodelpreview.cpp", "llmaterialeditor.cpp", "llselectmgr.cpp", "lltoolmgr.cpp",
            "llviewerobject.cpp", "llvovolume.cpp", "lltooldraganddrop.cpp", "lltoolplacer.cpp",
            "llfloatergltfasseteditor.cpp",
        ):
            source = read(name)
            self.assertIn('#include "llinrealmcreatorgate.h"', source, name)
            self.assertNotIn('gSavedSettings.getBOOL("InRealmCreatorMode")', source, name)


    def test_full_mode_starts_fail_closed_and_uses_product_label(self) -> None:
        vm = read("llviewermenu.cpp")
        self.assertIn("bool g_server_gate_active = true;", vm)
        self.assertIn("effectiveCreatorModeEnabled(", func_body(vm, "bool isCreatorModeActive()"))
        menu_xml = (NEWVIEW / "skins" / "default" / "xui" / "en" / "menu_viewer.xml").read_text(encoding="utf-8")
        self.assertIn('label="Full Mode"', menu_xml)
        self.assertNotIn('label="Creator Mode"', menu_xml)
        for locale in ("da", "de", "es", "fr", "it", "ja", "pl", "pt", "ru", "tr", "zh"):
            localized = (NEWVIEW / "skins" / "default" / "xui" / locale / "menu_viewer.xml").read_text(encoding="utf-8")
            self.assertIn('name="Full Mode"', localized, locale)
            self.assertIn('function="InRealm.ToggleCreatorMode"', localized, locale)
            self.assertIn('parameter="InRealmCreatorMode"', localized, locale)

    def test_scene_mutation_bridge_uses_effective_full_mode_gate(self) -> None:
        bridge = (ROOT / "hybridworld" / "inrealm_mode" / "inrealm_sl_host_bridge.cpp").read_text(encoding="utf-8")
        self.assertIn('llinrealmcreatorgate.h"', bridge)
        self.assertEqual(bridge.count("if (!inrealm_gate::isCreatorModeActive())"), 9)
        self.assertNotIn('gSavedSettings.getBOOL("InRealmCreatorMode")', bridge)
        for signature in (
            "void InRealmSlHostBridge::copyParcelInstanceAsync(",
            "void InRealmSlHostBridge::updateParcelInstanceAsync(",
            "void InRealmSlHostBridge::deleteParcelInstanceAsync(",
            "void InRealmSlHostBridge::rezInventoryItemAsync(",
            "bool InRealmSlHostBridge::exportLocalScenePackToFile(",
            "void InRealmSlHostBridge::submitCurrentSceneForReview(",
        ):
            body = func_body(bridge, signature)
            self.assertIn("if (!inrealm_gate::isCreatorModeActive())", body, signature)

        save_scene_start = bridge.index('if (lower_verb == "save_scene")')
        save_scene_end = bridge.index('if (lower_verb == "save_env"', save_scene_start)
        save_scene_block = bridge[save_scene_start:save_scene_end]
        self.assertIn("if (!inrealm_gate::isCreatorModeActive())", save_scene_block)
        self.assertIn("submitting a scene for InRealm admin review requires Full Mode", save_scene_block)

        save_env_start = bridge.index('if (lower_verb == "save_env")')
        save_env_end = bridge.index('if (lower_verb == "aurora"', save_env_start)
        save_env_block = bridge[save_env_start:save_env_end]
        self.assertIn("if (!inrealm_gate::isCreatorModeActive())", save_env_block)
        self.assertIn("saving shared scene environment requires Full Mode", save_env_block)
        self.assertIn("buildSlIdentityHeaders()", save_env_block)
        self.assertIn('/api/v1/inrealm/scenes/" + scene_id + "/placement', save_env_block)
        self.assertIn("active_scene_id_", save_env_block)
        self.assertIn('payload["region_corner"] = corner_ss.str();', save_env_block)
        self.assertIn('payload["parcel_uuid"] = parcel_uuid;', save_env_block)
        self.assertIn("active_parcel_uuid_ != parcel_uuid", save_env_block)
        self.assertNotIn("X-InRealm-Gateway", save_env_block)
        self.assertIn("active_scene_id_ = approved_scene_id;", bridge)
        anchor_command = func_body(bridge, "void InRealmSlHostBridge::applyAnchorChatCommandAsync(")
        self.assertIn("if (!inrealm_gate::isCreatorModeActive())", anchor_command)
        self.assertIn("scene placement commands require Full Mode", anchor_command)
        bootstrap = func_body(bridge, "void InRealmSlHostBridge::fetchAndApplyParcelLayersAsync(")
        self.assertIn("active_scene_id_.clear();", bootstrap)
        bridge_header = (ROOT / "hybridworld" / "inrealm_mode" / "inrealm_sl_host_bridge.h").read_text(encoding="utf-8")
        self.assertIn("std::string active_scene_id_;", bridge_header)
        for message in (
            "requires Full Mode (Player Mode is read-only)",
            "copying scene objects requires Full Mode",
            "editing scene objects requires Full Mode",
            "deleting scene objects requires Full Mode",
            "placing inventory objects requires Full Mode",
        ):
            self.assertIn(message, bridge)

    def test_creator_to_player_teardown_retained(self) -> None:
        vm = read("llviewermenu.cpp")
        teardown = func_body(vm, "void forcePlayerMode()")
        self.assertNotIn('if (!gSavedSettings.getBOOL("InRealmCreatorMode"))', teardown)
        self.assertIn('gSavedSettings.setBOOL("InRealmCreatorMode", false);', teardown)
        self.assertIn("setCurrentToolset(gBasicToolset)", teardown)
        self.assertIn("gBasicToolset->selectTool(LLToolPie::getInstance())", teardown)
        self.assertIn("LLToolPie::getInstance()", teardown)
        self.assertIn('"preview_scriptedit"', teardown)
        for floater in ('"upload_image"', '"upload_sound"', '"upload_anim_anim"', '"upload_anim_bvh"'):
            self.assertNotIn(floater, teardown)
        self.assertIn('LLFloaterReg::hideInstance(floater_name);', teardown)
        toggle = class_body(vm, "LLInRealmToggleCreatorMode")
        self.assertIn("inrealm_gate::toggleCreatorMode()", toggle)

    def test_server_build_permission_gate_wired(self) -> None:
        vm = read("llviewermenu.cpp")
        self.assertIn('#include "llinrealmcreatorgate.h"', vm)
        self.assertIn("bool isCreatorModeActive()", vm)
        self.assertIn("effectiveCreatorModeEnabled(", func_body(vm, "bool isCreatorModeActive()"))
        gate_toggle = func_body(vm, "void toggleCreatorMode()")
        self.assertIn("canEnterAuthoringMode(g_server_gate_active, g_server_permission)", gate_toggle)
        self.assertIn("checking Full Mode access for this parcel", gate_toggle)
        self.assertIn("does not grant your avatar Full Mode permission", gate_toggle)
        self.assertIn("Full Mode enabled", gate_toggle)
        self.assertIn("Player Mode enabled", gate_toggle)
        gate_apply = func_body(vm, "void applyServerPermission(")
        self.assertIn("shouldForceExitAuthoring(", gate_apply)
        self.assertIn("forcePlayerMode();", gate_apply)
        for name in ("applyServerPermission", "reset", "serverPermission", "serverGateActive"):
            self.assertIn(f"void {name}(" if name in ("applyServerPermission", "reset") else name, vm)
        self.assertIn("forcePlayerMode();", func_body(vm, "void reset()"))

        bridge = (ROOT / "hybridworld" / "inrealm_mode" / "inrealm_sl_host_bridge.cpp").read_text(encoding="utf-8")
        # bridge cpp lives outside indra/newview, so it includes the gate header by relative path
        self.assertIn('llinrealmcreatorgate.h"', bridge)
        anchor_cmd = func_body(bridge, "void InRealmSlHostBridge::applyAnchorChatCommandAsync(")
        self.assertIn("if (!inrealm_gate::isCreatorModeActive())", anchor_cmd)
        self.assertIn("scene placement commands require Full Mode", anchor_cmd)
        fetch = func_body(bridge, "void InRealmSlHostBridge::fetchParcelBuildPermissionAsync(")
        self.assertIn('region_name = active_region->getName();', fetch)
        self.assertIn('region_corner = corner_ss.str();', fetch)
        self.assertIn('LLURI::escape(region_name)', fetch)
        self.assertIn('LLURI::escape(region_corner)', fetch)
        self.assertIn('"/api/v1/inrealm/parcels/" + parcel_uuid + "/build-permission?region_name="', fetch)

        self.assertIn("getRawAndSuspend(", fetch)
        self.assertIn("active_parcel_uuid_ != parcel_uuid", fetch)
        self.assertIn("isLifecycleCurrent(lifecycle_generation)", fetch)
        self.assertIn("build_permission_request_generation_ != permission_generation", fetch)
        self.assertIn("const uint64_t permission_generation = ++build_permission_request_generation_;", fetch)
        self.assertIn("inrealm_gate::applyServerPermission(", fetch)
        self.assertIn("ServerBuildPermission::Denied", fetch)
        self.assertIn("ServerBuildPermission::Unknown, true", fetch)
        self.assertIn("ServerBuildPermission::Allowed", fetch)
        self.assertIn('object.if_contains("managed")', fetch)
        self.assertIn("!managed_value || !managed_value->is_bool()", fetch)
        self.assertIn("returned_parcel.empty()", fetch)
        self.assertIn("managed_value->as_bool()", fetch)
        self.assertIn("managed);", fetch)
        self.assertIn("inrealm_gate::reset();", fetch)  # offline path
        change = func_body(bridge, "void InRealmSlHostBridge::onAgentParcelChanged()")
        self.assertIn("++build_permission_request_generation_;", change)
        self.assertIn("fetchParcelBuildPermissionAsync(parcel_uuid)", change)
        self.assertIn("ServerBuildPermission::Unknown, true", change)
        self.assertIn("inrealm_gate::reset();", change)
        init_body = func_body(bridge, "void InRealmSlHostBridge::initialize(")
        self.assertIn("fetchParcelBuildPermissionAsync(active_parcel_uuid_)", init_body)
        shutdown_body = func_body(bridge, "void InRealmSlHostBridge::shutdown()")
        self.assertIn("++build_permission_request_generation_;", shutdown_body)
        self.assertIn("inrealm_gate::reset();", shutdown_body)
        bridge_header = (ROOT / "hybridworld" / "inrealm_mode" / "inrealm_sl_host_bridge.h").read_text(encoding="utf-8")
        self.assertIn("build_permission_request_generation_{0}", bridge_header)
        header = (ROOT / "indra" / "newview" / "llinrealmcreatorgate.h").read_text(encoding="utf-8")
        self.assertIn("void applyServerPermission(", header)
        self.assertIn("void toggleCreatorMode();", header)


    def test_player_native_touch_sit_buy_pay_and_media_click_paths_remain_available(self) -> None:
        # Read-only scene authoring must not disable ordinary Second Life
        # interactions: touch/grab, sit/stand, object purchases, payments,
        # and configured object click actions.
        pie = read("lltoolpie.cpp")
        self.assertNotIn(GUARD, func_body(pie, "bool LLToolPie::handleLeftClickPick()"))
        self.assertNotIn(GUARD, func_body(pie, "void LLToolPie::selectionPropertiesReceived()"))

        menu = read("llviewermenu.cpp")
        for sig in (
            "void handle_object_touch()",
            "void handle_object_sit_or_stand()",
            "void handle_buy()",
            "void handle_give_money_dialog()",
            "void handle_buy_object(LLSaleInfo sale_info)",
        ):
            self.assertNotIn(GUARD, func_body(menu, sig), sig)

        for sig in (
            "bool enable_object_touch(LLUICtrl* ctrl)",
            "bool enable_buy_object()",
            "bool enable_pay_object()",
            "bool enable_object_sit(LLUICtrl* ctrl)",
        ):
            self.assertNotIn(GUARD, func_body(menu, sig), sig)

        buy = read("llfloaterbuy.cpp")
        self.assertNotIn(GUARD, func_body(buy, "void LLFloaterBuy::onClickBuy()"))

        # Native chat and search are player services, not scene-authoring APIs.
        im = read("llfloaterimsession.cpp")
        self.assertNotIn(GUARD, func_body(im, "void LLFloaterIMSession::sendMsg(const std::string& msg)"))

        nearby = read("llfloaterimnearbychat.cpp")
        self.assertNotIn(GUARD, func_body(nearby, "void LLFloaterIMNearbyChat::sendChatFromViewer(const LLWString &wtext, EChatType type, bool animate)"))

        search = read("llfloatersearch.cpp")
        self.assertNotIn(GUARD, func_body(search, "void LLFloaterSearch::initiateSearch(const LLSD& tokens)"))

    def test_login_reset_tears_down_previous_inrealm_session(self) -> None:
        startup = read("llstartup.cpp")
        reset = func_body(startup, "void reset_login()")
        self.assertIn("InRealmSlHostBridge::instanceExists()", reset)
        self.assertIn("InRealmSlHostBridge::instance().shutdown()", reset)
        self.assertLess(reset.index("InRealmSlHostBridge::instance().shutdown()"), reset.index("gAgent.cleanup()"))

    def test_cloud_parcel_permission_fetch_is_fail_closed_and_generation_bound(self) -> None:
        bridge = (ROOT / "hybridworld" / "inrealm_mode" / "inrealm_sl_host_bridge.cpp").read_text(encoding="utf-8")
        fetch = func_body(bridge, "void InRealmSlHostBridge::fetchParcelBuildPermissionAsync(")
        self.assertIn("++build_permission_request_generation_", fetch)
        self.assertIn("ServerBuildPermission::Unknown, true", fetch)
        self.assertIn("identity_headers.empty()", fetch)
        self.assertIn("build_permission_request_generation_ != permission_generation", fetch)
        self.assertIn("active_parcel_uuid_ != parcel_uuid", fetch)
        self.assertIn('json_get_string(object, "parcelUuid")', fetch)
        self.assertIn('object.if_contains("canBuild")', fetch)
        self.assertIn('object.if_contains("managed")', fetch)
        self.assertIn("ServerBuildPermission::Allowed", fetch)
        self.assertIn("ServerBuildPermission::Denied", fetch)
        self.assertIn("Fail closed", fetch)

        # Every cloud-parcel transition must request a fresh permission result;
        # stale A -> B -> A callbacks are rejected by the independent generation.
        changed = func_body(bridge, "void InRealmSlHostBridge::onAgentParcelChanged()")
        self.assertIn("fetchParcelBuildPermissionAsync(parcel_uuid)", changed)

if __name__ == "__main__":
    unittest.main()
