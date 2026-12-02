#include "pch.h"
#include <windows.h>
#include <unknwn.h>
#include <cmath>
#include <cstdint>
#include <string>

// ============================================================================
// 1. PROXY FOR SYSTEM32\dinput8.dll
// ============================================================================
typedef HRESULT(WINAPI* DirectInput8Create_t)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
static DirectInput8Create_t Original_DirectInput8Create = nullptr;
static HMODULE g_RealDInput8 = nullptr;

extern "C" HRESULT WINAPI DirectInput8Create_Proxy(
    HINSTANCE hinst, DWORD dwVersion, REFIID riidltf, LPVOID* ppvOut, LPUNKNOWN punkOuter)
{
    if (!g_RealDInput8) {
        char sysPath[MAX_PATH];
        GetSystemDirectoryA(sysPath, MAX_PATH);
        strcat_s(sysPath, "\\dinput8.dll");
        g_RealDInput8 = LoadLibraryA(sysPath);
        if (g_RealDInput8) {
            Original_DirectInput8Create = (DirectInput8Create_t)GetProcAddress(g_RealDInput8, "DirectInput8Create");
        }
    }
    if (Original_DirectInput8Create) {
        return Original_DirectInput8Create(hinst, dwVersion, riidltf, ppvOut, punkOuter);
    }
    return E_FAIL;
}

// ============================================================================
// 2. BIA: HELL'S HIGHWAY OFFSETS & ENGINE ADDRESSES (GOG / BUILD 3607)
// ============================================================================
static constexpr uintptr_t ADDR_GetCameraViewPoint = 0x00915940;
static constexpr uintptr_t ADDR_VTABLE_Camera1 = 0x016B5CD0;
static constexpr uintptr_t ADDR_VTABLE_Camera2 = 0x016B5838;
static constexpr uintptr_t ADDR_ProcessEvent = 0x0077DE80;
static constexpr uintptr_t ADDR_StaticFindObject = 0x00656F30;
static constexpr uintptr_t ADDR_execIsTreeSwitchPending = 0x0044B080;

struct FVector { float X, Y, Z; };
struct FRotator { int Pitch, Yaw, Roll; };
struct FString { const wchar_t* Data; int Count; int Max; };

// ============================================================================
// 3. SAFE MEMORY HELPERS
// ============================================================================
static bool IsValidAddr(uintptr_t addr) {
    if (addr < 0x00400000 || addr > 0x7FFEFFFF) return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery((LPCVOID)addr, &mbi, sizeof(mbi)) == 0) return false;
    if (mbi.State != MEM_COMMIT) return false;
    if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
    return true;
}

template<typename T>
static bool SafeRead(uintptr_t addr, T& out) {
    if (!IsValidAddr(addr)) return false;
    __try {
        out = *(T*)addr;
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ============================================================================
// 4. UNREAL ENGINE 3 NATIVE CALLS (MUST BE CALLED ON MAIN GAME THREAD!)
// ============================================================================
typedef void* (__cdecl* StaticFindObject_t)(void* Class, void* InOuter, const wchar_t* Name, int ExactClass);
typedef void(__thiscall* ProcessEvent_t)(void* ThisObj, void* Function, void* Parms, void* Result);

static void* CallStaticFindObject(const wchar_t* fullName, void* objClass = nullptr) {
    auto fn = (StaticFindObject_t)ADDR_StaticFindObject;
    __try {
        return fn(objClass, (void*)-1, fullName, 0);
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

// ============================================================================
// 5. MOD STATE & CACHED ENGINE POINTERS
// ============================================================================
static volatile bool g_ThirdPersonMode = false;
static volatile bool g_PendingToggle = false;
static volatile bool g_PendingUnstuck = false;

static uintptr_t g_CachedPlayerPawn = 0;
static uintptr_t g_Original1PTree = 0;
static std::wstring g_LastAppliedWpnName;

static constexpr uintptr_t OFFSET_PAWN_LOC = 0xFC;
static constexpr uintptr_t OFFSET_PAWN_WEAPON = 0x3F4;
static constexpr uintptr_t OFFSET_WEAP_DEF_STR = 0x2E0;
static constexpr uintptr_t OFFSET_PAWN_WPN_STR = 0x6D0;

static void* g_FnSetHeadVisibility = nullptr;
static void* g_FnEstablishSynchAnimsets = nullptr;
static void* g_FnSetAnimTreeTemplate = nullptr;
static void* g_FnAbortReload = nullptr;
static void* g_FnForceCancelGrenade = nullptr;
static void* g_FnSetPlayerCoverAction = nullptr;
static void* g_FnAbortZoom = nullptr;
static void* g_FnResetInventoryStates = nullptr;
static void* g_FnReleaseCommandRing = nullptr;
static void* g_Tree3P = nullptr;
static void* g_Tree1P = nullptr;

static bool IsValidLivePlayerPawn(uintptr_t pawnAddr) {
    if (!IsValidAddr(pawnAddr) || (pawnAddr & 0xFFFF) == 0) return false;
    uintptr_t mesh = 0, animTree = 0, pawnDef = 0, pc = 0, pcPawn = 0;
    int profileCount = 0;
    if (!SafeRead(pawnAddr + 0x3C0, mesh) || !IsValidAddr(mesh)) return false;
    if (!SafeRead(mesh + 0x1DC, animTree) || !IsValidAddr(animTree)) return false;
    if (!SafeRead(pawnAddr + 0x520, pawnDef) || !IsValidAddr(pawnDef)) return false;
    if (!SafeRead(pawnDef + 0x40, profileCount) || profileCount < 1 || profileCount > 20) return false;
    if (!SafeRead(pawnAddr + 0x1FC, pc) || !IsValidAddr(pc)) return false;
    if (!SafeRead(pc + 0x1F0, pcPawn) || pcPawn != pawnAddr) return false;
    return true;
}

static uintptr_t FindPlayerPawnFromCamera(uintptr_t cameraObj) {
    if (!IsValidAddr(cameraObj)) return 0;
    for (uintptr_t off = 0x180; off <= 0x350; off += 4) {
        uintptr_t ptr = 0;
        if (!SafeRead(cameraObj + off, ptr) || !IsValidAddr(ptr)) continue;
        uintptr_t candidatePawn = 0;
        if (SafeRead(ptr + 0x1F0, candidatePawn) && IsValidLivePlayerPawn(candidatePawn)) return candidatePawn;
        if (IsValidLivePlayerPawn(ptr)) return ptr;
    }
    return 0;
}

// ============================================================================
// 6. ACTIVE WEAPON READER & NATIVE PATCH
// ============================================================================
static bool ReadFStringSafe(const FString& str, std::wstring& outWs) {
    if (str.Count < 4 || str.Count > 128 || str.Max < str.Count || str.Max > 256) return false;
    if (!IsValidAddr((uintptr_t)str.Data)) return false;

    outWs.clear();
    int len = (str.Count < 127) ? str.Count : 127;
    for (int i = 0; i < len; ++i) {
        wchar_t ch = 0;
        if (!SafeRead((uintptr_t)str.Data + i * sizeof(wchar_t), ch)) return false;
        if (ch == 0) break;
        if (ch < 32 || ch > 126) return false;
        outWs.push_back(ch);
    }
    return outWs.size() >= 4;
}

static bool ReadActiveWeaponClassStr(uintptr_t bakerPawn, std::wstring& outClassStr) {
    uintptr_t wpn = 0;
    FString str{};
    if (SafeRead(bakerPawn + OFFSET_PAWN_WEAPON, wpn) && IsValidAddr(wpn) &&
        SafeRead(wpn + OFFSET_WEAP_DEF_STR, str) && ReadFStringSafe(str, outClassStr)) {
        return true;
    }

    FString pawnStr{};
    if (SafeRead(bakerPawn + OFFSET_PAWN_WPN_STR, pawnStr) && ReadFStringSafe(pawnStr, outClassStr)) {
        return true;
    }
    return false;
}

static void PatchTreeSwitchPendingLock() {
    if (!IsValidAddr(ADDR_execIsTreeSwitchPending)) return;
    uint32_t sig0 = 0, sig1 = 0;
    if (!SafeRead(ADDR_execIsTreeSwitchPending + 0, sig0) || !SafeRead(ADDR_execIsTreeSwitchPending + 4, sig1)) return;
    if (sig0 != 0x0424448B || sig1 != 0x010C4083) return;

    DWORD oldProt = 0;
    if (!VirtualProtect((LPVOID)ADDR_execIsTreeSwitchPending, 21, PAGE_EXECUTE_READWRITE, &oldProt)) return;
    uint32_t d0 = 0x0424448B, d1 = 0x010C4083, d2 = 0x0824448B, d4 = 0x00000000;
    uint16_t w3 = 0x00C7, w6 = 0x0008;
    uint8_t b5 = 0xC2;
    memcpy((void*)(ADDR_execIsTreeSwitchPending + 0), &d0, 4);
    memcpy((void*)(ADDR_execIsTreeSwitchPending + 4), &d1, 4);
    memcpy((void*)(ADDR_execIsTreeSwitchPending + 8), &d2, 4);
    memcpy((void*)(ADDR_execIsTreeSwitchPending + 12), &w3, 2);
    memcpy((void*)(ADDR_execIsTreeSwitchPending + 14), &d4, 4);
    memcpy((void*)(ADDR_execIsTreeSwitchPending + 18), &b5, 1);
    memcpy((void*)(ADDR_execIsTreeSwitchPending + 19), &w6, 2);
    VirtualProtect((LPVOID)ADDR_execIsTreeSwitchPending, 21, oldProt, &oldProt);
    FlushInstructionCache(GetCurrentProcess(), (LPCVOID)ADDR_execIsTreeSwitchPending, 21);
}

static void EnsureEngineObjectsCached() {
    if (!g_FnSetHeadVisibility)      g_FnSetHeadVisibility = CallStaticFindObject(L"SumacGame.SumacPawn.SetHeadVisibility");
    if (!g_FnEstablishSynchAnimsets) g_FnEstablishSynchAnimsets = CallStaticFindObject(L"SumacGame.SumacPawn.EstablishSynchAnimsets");
    if (!g_FnSetAnimTreeTemplate)    g_FnSetAnimTreeTemplate = CallStaticFindObject(L"Engine.SkeletalMeshComponent.SetAnimTreeTemplate");
    if (!g_FnAbortReload)            g_FnAbortReload = CallStaticFindObject(L"SumacGame.SumacPawn.AbortReload");
    if (!g_FnForceCancelGrenade)     g_FnForceCancelGrenade = CallStaticFindObject(L"SumacGame.SumacPawn.ForceCancelGrenade");
    if (!g_FnSetPlayerCoverAction)   g_FnSetPlayerCoverAction = CallStaticFindObject(L"SumacGame.SumacPawn.SetPlayerCoverAction");
    if (!g_FnAbortZoom)              g_FnAbortZoom = CallStaticFindObject(L"SumacGame.SumacPlayerController.AbortZoom");
    if (!g_FnResetInventoryStates)   g_FnResetInventoryStates = CallStaticFindObject(L"SumacGame.SumacPlayerController.ResetInventoryStates");
    if (!g_FnReleaseCommandRing)     g_FnReleaseCommandRing = CallStaticFindObject(L"SumacGame.SumacPlayerController.ReleaseCommandRing");
    if (!g_Tree3P)                   g_Tree3P = CallStaticFindObject(L"char_all_infantry_trees.AnimTree.atree_player_combat_3rdP");
    if (!g_Tree1P)                   g_Tree1P = CallStaticFindObject(L"char_all_infantry_trees.AnimTree.atree_player_combat");
}
static void UnstuckPlayerActions(uintptr_t bakerPawn) {
    auto fnPE = (ProcessEvent_t)ADDR_ProcessEvent;
    __try {
        if (g_FnAbortReload)        fnPE((void*)bakerPawn, g_FnAbortReload, nullptr, nullptr);
        if (g_FnForceCancelGrenade) fnPE((void*)bakerPawn, g_FnForceCancelGrenade, nullptr, nullptr);
        if (g_FnSetPlayerCoverAction) {
            uint8_t zeroAction = 0;
            fnPE((void*)bakerPawn, g_FnSetPlayerCoverAction, &zeroAction, nullptr);
        }
        uintptr_t pc = 0;
        if (SafeRead(bakerPawn + 0x1FC, pc) && IsValidAddr(pc)) {
            if (g_FnAbortZoom)            fnPE((void*)pc, g_FnAbortZoom, nullptr, nullptr);
            if (g_FnResetInventoryStates) fnPE((void*)pc, g_FnResetInventoryStates, nullptr, nullptr);
            if (g_FnReleaseCommandRing)   fnPE((void*)pc, g_FnReleaseCommandRing, nullptr, nullptr);
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
}
static void CallSetHeadVisibility(uintptr_t bakerPawn, bool bVisible) {
    if (!g_FnSetHeadVisibility) return;
    struct { uint32_t bVisible; } params{ bVisible ? 1u : 0u };
    auto fnPE = (ProcessEvent_t)ADDR_ProcessEvent;
    __try { fnPE((void*)bakerPawn, g_FnSetHeadVisibility, &params, nullptr); }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
}
static void InvokeEstablishSynchAnimsetsRaw(uintptr_t bakerPawn, const wchar_t* strPtr, int strLenWithNull) {
    if (!g_FnEstablishSynchAnimsets || !strPtr || strLenWithNull <= 1) return;
    struct {
        FString Weapon_DataDefinitionClassStr;
        uint32_t bConfigureTreeForWeapon;
    } params{ { strPtr, strLenWithNull, strLenWithNull }, 1u };
    auto fnPE = (ProcessEvent_t)ADDR_ProcessEvent;
    __try {
        fnPE((void*)bakerPawn, g_FnEstablishSynchAnimsets, &params, nullptr);
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
}
static void SetMeshAnimTree(uintptr_t mesh, void* newTree) {
    if (!g_FnSetAnimTreeTemplate || !IsValidAddr(mesh) || !newTree) return;
    struct { void* NewTemplate; } params{ newTree };
    auto fnPE = (ProcessEvent_t)ADDR_ProcessEvent;
    __try { fnPE((void*)mesh, g_FnSetAnimTreeTemplate, &params, nullptr); }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
}
static void SyncThirdPersonStateOnGameThread(uintptr_t bakerPawn) {
    if (!g_ThirdPersonMode && !g_PendingToggle && !g_PendingUnstuck) return;
    EnsureEngineObjectsCached();
    if (g_PendingUnstuck) {
        g_PendingUnstuck = false;
        UnstuckPlayerActions(bakerPawn);
    }
    uintptr_t mesh = 0;
    if (!SafeRead(bakerPawn + 0x3C0, mesh) || !IsValidAddr(mesh)) return;
    uintptr_t curTree = 0;
    SafeRead(mesh + 0x1DC, curTree);
    if (g_Original1PTree == 0 && curTree != 0 && curTree != (uintptr_t)g_Tree3P) {
        g_Original1PTree = curTree;
    }
    uintptr_t base1PAddr = g_Tree1P ? (uintptr_t)g_Tree1P : g_Original1PTree;
    std::wstring curWpnStr;
    bool hasWpn = ReadActiveWeaponClassStr(bakerPawn, curWpnStr);
    if (g_PendingToggle) {
        g_PendingToggle = false;
        if (g_ThirdPersonMode) {
            CallSetHeadVisibility(bakerPawn, true);
            if (g_Tree3P && curTree == base1PAddr) {
                SetMeshAnimTree(mesh, g_Tree3P);
            }
            if (hasWpn) {
                InvokeEstablishSynchAnimsetsRaw(bakerPawn, curWpnStr.c_str(), (int)curWpnStr.size() + 1);
                g_LastAppliedWpnName = curWpnStr;
            }
        }
        else {
            CallSetHeadVisibility(bakerPawn, false);
            if (base1PAddr) {
                SetMeshAnimTree(mesh, (void*)base1PAddr);
            }
            if (hasWpn) {
                InvokeEstablishSynchAnimsetsRaw(bakerPawn, curWpnStr.c_str(), (int)curWpnStr.size() + 1);
                g_LastAppliedWpnName = curWpnStr;
            }
        }
        UnstuckPlayerActions(bakerPawn);
        return;
    }
    if (g_ThirdPersonMode) {
        CallSetHeadVisibility(bakerPawn, true);
        if (g_Tree3P && base1PAddr && curTree == base1PAddr) {
            SetMeshAnimTree(mesh, g_Tree3P);
            if (hasWpn) {
                InvokeEstablishSynchAnimsetsRaw(bakerPawn, curWpnStr.c_str(), (int)curWpnStr.size() + 1);
                g_LastAppliedWpnName = curWpnStr;
            }
        }
        else if (hasWpn && curWpnStr != g_LastAppliedWpnName) {
            g_LastAppliedWpnName = curWpnStr;
            InvokeEstablishSynchAnimsetsRaw(bakerPawn, curWpnStr.c_str(), (int)curWpnStr.size() + 1);
        }
    }
}
// ============================================================================
// 7. CAMERA VTABLE HOOK
// ============================================================================
typedef void(__thiscall* GetCameraViewPoint_t)(void* ThisCamera, FVector* OutLoc, FRotator* OutRot);
static GetCameraViewPoint_t Original_GetCameraViewPoint = nullptr;
static void __fastcall Hooked_GetCameraViewPoint(void* ThisCamera, void* edx, FVector* OutLoc, FRotator* OutRot) {
    (void)edx;
    if (Original_GetCameraViewPoint) Original_GetCameraViewPoint(ThisCamera, OutLoc, OutRot);
    if (!IsValidLivePlayerPawn(g_CachedPlayerPawn)) {
        uintptr_t pawn = FindPlayerPawnFromCamera((uintptr_t)ThisCamera);
        if (pawn) {
            g_CachedPlayerPawn = pawn;
            g_Original1PTree = 0;
            g_LastAppliedWpnName.clear();
        }
    }
    if (g_CachedPlayerPawn) SyncThirdPersonStateOnGameThread(g_CachedPlayerPawn);
    if (!g_ThirdPersonMode || !OutLoc || !OutRot) return;
    if (g_CachedPlayerPawn) {
        uintptr_t pc = 0;
        if (SafeRead(g_CachedPlayerPawn + 0x1FC, pc) && IsValidAddr(pc)) {
            FRotator ctrlRot{};
            if (SafeRead(pc + 0x108, ctrlRot)) {
                OutRot->Pitch = ctrlRot.Pitch;
                OutRot->Yaw = ctrlRot.Yaw;
                OutRot->Roll = 0;
            }
        }
        FVector pawnLoc{};
        if (SafeRead(g_CachedPlayerPawn + OFFSET_PAWN_LOC, pawnLoc)) {
            OutLoc->X = pawnLoc.X;
            OutLoc->Y = pawnLoc.Y;
            OutLoc->Z = pawnLoc.Z + 45.0f;
        }
    }
    constexpr float UROTS_TO_RAD = 3.1415926535f / 32768.0f;
    float pitchRad = (float)OutRot->Pitch * UROTS_TO_RAD;
    float yawRad = (float)OutRot->Yaw * UROTS_TO_RAD;
    float cp = cosf(pitchRad), sp = sinf(pitchRad), cy = cosf(yawRad), sy = sinf(yawRad);
    FVector forward = { cp * cy, cp * sy, sp };
    FVector right = { -sy, cy, 0.0f };
    FVector up = { -sp * cy, -sp * sy, cp };
    bool isAiming = (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
    const float distBack = isAiming ? 350.0f : 350.0f;
    const float distRight = isAiming ? 26.0f : 34.0f;
    const float distUp = isAiming ? 4.0f : 6.0f;
    OutLoc->X += -forward.X * distBack + right.X * distRight + up.X * distUp;
    OutLoc->Y += -forward.Y * distBack + right.Y * distRight + up.Y * distUp;
    OutLoc->Z += -forward.Z * distBack + right.Z * distRight + up.Z * distUp;
}
static bool PatchVTableEntry(uintptr_t entryAddr, uintptr_t hookAddr, uintptr_t* origAddr) {
    if (!IsValidAddr(entryAddr)) return false;
    uintptr_t* slot = (uintptr_t*)entryAddr;
    DWORD oldProtect = 0;
    if (!VirtualProtect(slot, sizeof(uintptr_t), PAGE_EXECUTE_READWRITE, &oldProtect)) return false;
    if (origAddr && *origAddr == 0) *origAddr = *slot;
    *slot = hookAddr;
    VirtualProtect(slot, sizeof(uintptr_t), oldProtect, &oldProtect);
    return true;
}
static void InstallCameraHook() {
    uintptr_t vtables[] = { ADDR_VTABLE_Camera1, ADDR_VTABLE_Camera2 };
    for (uintptr_t vt : vtables) {
        if (!IsValidAddr(vt)) continue;
        for (size_t i = 0; i < 200; ++i) {
            uintptr_t entry = 0;
            if (!SafeRead(vt + i * sizeof(uintptr_t), entry)) break;
            if (entry == ADDR_GetCameraViewPoint) {
                uintptr_t orig = 0;
                if (PatchVTableEntry(vt + i * sizeof(uintptr_t), (uintptr_t)&Hooked_GetCameraViewPoint, &orig)) {
                    if (!Original_GetCameraViewPoint) Original_GetCameraViewPoint = (GetCameraViewPoint_t)orig;
                }
            }
        }
    }
}
// ============================================================================
// 8. HOTKEY POLLING THREAD
// ============================================================================
static DWORD WINAPI MainThread(LPVOID) {
    Sleep(3000);
    PatchTreeSwitchPendingLock();
    InstallCameraHook();
    while (true) {
        if (GetAsyncKeyState(VK_F5) & 1) {
            g_ThirdPersonMode = !g_ThirdPersonMode;
            g_PendingToggle = true;
        }
        if (GetAsyncKeyState(VK_F6) & 1) {
            g_PendingUnstuck = true;
        }
        Sleep(50);
    }
    return 0;
}
BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID) {
    if (ul_reason_for_call == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
        CreateThread(nullptr, 0, MainThread, nullptr, 0, nullptr);
    }
    return TRUE;
}