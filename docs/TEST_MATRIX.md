# TEST_MATRIX — SL Hybrid World Viewer

| ID | Category | Condition / Steps | Expected Result | Actual Result | Status |
|---|---|---|---|---|---|
| T01 | P1 Official Viewer Build | `autobuild configure -c ReleaseOS` | Configure succeeds with VS170 | Failed: `AUTOBUILD_VSVER=170 unsupported` (`logs/p1_build_check.log`) | **BLOCKED** |
| T02 | M1 State, Scene Switch & 20x Stress | `HybridWorldCoreTests` (CTest) | Enter, fail->Disabled, 20x enter/exit, scene switch, `onSLDisconnect` cleanup | Passed (`0.03s`, Clang 23.1.6 + CTest) | **PASS** |
| T03 | M1 Object Filter & Y-up->Z-up | `HybridWorldCoreTests` (CTest) | Terrain/Water/Sky/WorldObj hidden; Avatar/Attachments/HUD kept | Passed (`0.03s`, Clang 23.1.6 + CTest) | **PASS** |
| T04 | M2 Dual Transform & Culling | `HybridWorldCoreTests` (CTest) | `sl_transform` unchanged on SL jitter; culling bypass active | Passed (`0.03s`, Clang 23.1.6 + CTest) | **PASS** |
| T05 | M3 Input & Character Controller | `HybridWorldCoreTests` (CTest) | Chat focus & window blur release keys; wall/ramp/jump/gravity accurate | Passed (`0.03s`, Clang 23.1.6 + CTest) | **PASS** |
| T06 | M4 Python 2-Client WS | `py -3.12 services\otherlife_sync\test_two_clients.py` | 2 WS clients sync, OOO/asset rejected, disconnect cleans ghost, reconnect works | `M4 TWO-CLIENT WEBSOCKET SYNC TEST PASSED` | **PASS** |
| T07 | M4 C++ 2-Client WS & 5x Thread Cleanup | `py -3.12 services\otherlife_sync\run_cpp_two_client_test.py .../test_cpp_sync_client.exe` | 2 C++ `HybridWorldSyncClient` instances sync, receive `peer_remove`, 5x connect/disconnect clean | `CPP TWO-CLIENT WEBSOCKET SYNC TEST PASSED` | **PASS** |
| T08 | Pluggable Backend Swap | `HybridWorldCoreTests` (`testPluggableBackendReplacement`) | Swap `IWorldSceneProvider` to custom mock provider, enter/exit, restore default | Passed (`0.15s`, Clang 23.1.6 + CTest) | **PASS** |
| T09 | Full Viewer Launch, SL Login & Native Verification | Compile `secondlife-bin.exe` with MSVC v143, launch, login SL, verify native SL + experimental scene toggle | Full in-world verification | Blocked on T01 (MSVC v143 / UAC elevation) | **BLOCKED** |
