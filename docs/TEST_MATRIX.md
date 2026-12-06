# TEST_MATRIX — SL Hybrid World Viewer

| ID | Category | Condition / Steps | Expected Result | Actual Result | Status |
|---|---|---|---|---|---|
| T01 | M0.5 Baseline | `autobuild configure -c ReleaseOS` | Configure succeeds with VS170 | Failed: `AUTOBUILD_VSVER=170 unsupported` (`VC.Tools.x86.x64` missing) | **BLOCKED** |
| T02 | M1 State Machine & Scene | Run `HybridWorldCoreTests` (`testM1StateMachineAndSceneLifecycle`) | Enter, failure->Failed, repeat-enter reject, exit->Disabled, teleport->Disabled | Passed (`0.08s`, Clang 23.1.6 + CTest) | **PASS** |
| T03 | M1 Object Filter & Y-up->Z-up | Run `HybridWorldCoreTests` (`testM1ObjectOwnershipFilterAndCoordinateConversion`) | Terrain/Water/Sky/WorldObj hidden; Avatar/Rigged/NonRigged/AnimeshOnAvatar/HUD kept | Passed (`0.08s`, Clang 23.1.6 + CTest) | **PASS** |
| T04 | M2 Dual Transform & Culling | Run `HybridWorldCoreTests` (`testM2DualCoordinateIsolation`) | `sl_transform` unchanged on SL jitter; culling bypass active; presence invalidation falls back | Passed (`0.08s`, Clang 23.1.6 + CTest) | **PASS** |
| T05 | M3 Input & Character Controller | Run `HybridWorldCoreTests` (`testM3InputRoutingAndCharacterController`) | Chat focus & window blur release keys; wall/ramp/jump/gravity accurate | Passed (`0.08s`, Clang 23.1.6 + CTest) | **PASS** |
| T06 | M4 Protocol & Localhost 2-Client WS | Run `py -3.12 services\otherlife_sync\test_two_clients.py` | 2 WS clients sync pos/rot/motion; OOO & asset payload rejected; disconnect cleans ghost; reconnect works | `M4 TWO-CLIENT WEBSOCKET SYNC TEST PASSED` | **PASS** |
| T07 | Full Viewer Build, SL Login & 2 GUI Clients | Build `secondlife-bin.exe` with MSVC v143, login SL, run 2 GUI clients | Full in-world rendering, Bento/BoM/HUD & sync verification | Blocked on T01 (MSVC v143 missing) | **BLOCKED** |
