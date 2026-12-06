# TEST_MATRIX — SL Hybrid World Viewer

| ID | Category | Condition / Steps | Expected Result | Actual Result | Status |
|---|---|---|---|---|---|
| T01 | M0.5 Baseline | `autobuild configure -c ReleaseOS` | Configure succeeds with VS170 | Failed: `AUTOBUILD_VSVER=170 unsupported` (no MSVC C++ tools installed) | **BLOCKED** |
| T02 | M1 State Machine | Enter -> Active -> Exit -> Disabled; Enter -> Failed -> Disabled | Clean transitions, repeated enter/exit safe | Pending | **NOT TESTED** |
| T03 | M1 Object Filter | Classify Terrain/Water/Sky/WorldObj vs Avatar/Attachment/Animesh/HUD | Only SL world hidden; all avatar parts & HUD kept | Pending | **NOT TESTED** |
| T04 | M2 Dual Transform | Update `world_transform` independently of `sl_transform` | `sl_transform` untouched; `presentation_transform` isolated | Pending | **NOT TESTED** |
| T05 | M3 Locomotion & Input | Walk/jump/gravity/slope/collision + UI focus loss | No movement while typing in chat; keys cleared on exit/blur | Pending | **NOT TESTED** |
| T06 | M4 Sync Server & 2 Clients | Start localhost WS server, connect Client A & B, move, disconnect | A & B see each other move; disconnect cleans ghost avatar | Pending | **NOT TESTED** |
| T07 | Full Viewer Runtime & SL Login | Launch compiled `secondlife-bin.exe`, login SL, toggle Hybrid World | Live in-world verification | Blocked on T01 (MSVC v143 missing) | **BLOCKED** |
