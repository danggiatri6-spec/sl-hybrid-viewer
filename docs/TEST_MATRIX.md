# TEST_MATRIX — SL Hybrid World Viewer

| ID | Category | Condition / Steps | Expected Result | Actual Result | Status |
|---|---|---|---|---|---|
| T01 | M0.5 Baseline | `autobuild configure -c ReleaseOS` | Configure succeeds with VS170 | Failed: `AUTOBUILD_VSVER=170 unsupported` (`Microsoft.Component.MSBuild` & `VC.Tools.x86.x64` missing; `setup.exe --quiet` needs UAC `5007`) | **BLOCKED** |
| T02 | M1 State Machine & 20x Stress | `HybridWorldCoreTests` (`testM1StateMachineAndSceneLifecycle`, `testRepeatedEnterExitStress`) | Clean transitions, 20x enter/exit + input clear + scene unload | Passed (`0.02s`, Clang 23.1.6 + CTest) | **PASS** |
| T03 | M1 Object Filter & Y-up->Z-up | `HybridWorldCoreTests` (`testM1ObjectOwnershipFilterAndCoordinateConversion`) | Terrain/Water/Sky/WorldObj hidden; Avatar/Attachments/HUD kept | Passed (`0.02s`, Clang 23.1.6 + CTest) | **PASS** |
| T04 | M2 Dual Transform & Culling | `HybridWorldCoreTests` (`testM2DualCoordinateIsolation`) | `sl_transform` unchanged on SL jitter; culling bypass active | Passed (`0.02s`, Clang 23.1.6 + CTest) | **PASS** |
| T05 | M3 Input & Character Controller | `HybridWorldCoreTests` (`testM3InputRoutingAndCharacterController`) | Chat focus & window blur release keys; wall/ramp/jump/gravity accurate | Passed (`0.02s`, Clang 23.1.6 + CTest) | **PASS** |
| T06 | M4 Python 2-Client WS | `py -3.12 services\otherlife_sync\test_two_clients.py` | 2 WS clients sync, OOO/asset rejected, disconnect cleans ghost, reconnect works | `M4 TWO-CLIENT WEBSOCKET SYNC TEST PASSED` | **PASS** |
| T07 | M4 C++ 2-Client WS | `py -3.12 services\otherlife_sync\run_cpp_two_client_test.py .../test_cpp_sync_client.exe` | 2 C++ `HybridWorldSyncClient` instances join, sync run pose, and receive `peer_remove` | `CPP TWO-CLIENT WEBSOCKET SYNC TEST PASSED` | **PASS** |
| T08 | Full Viewer Build, SL Login & 2 GUI Clients | Build `secondlife-bin.exe` with MSVC v143, login SL, run 2 GUI clients | Full in-world rendering, Bento/BoM/HUD & sync verification | Blocked on T01 (MSVC v143 / UAC elevation) | **BLOCKED** |
