#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d12.h>
#include <d3dcommon.h>
#include <mutex>
#include <cstring>
#include <cstdint>
#include <cstddef>

#include "device_hook.h"

// logging from dllmain.cpp
void Log(const char* fmt, ...);
const char* FeatureName(D3D12_FEATURE f);
const char* FLName(D3D_FEATURE_LEVEL fl);

// Typedef for ID3D12Device::CheckFeatureSupport
// (thiscall-like on MSVC x64 is just normal calling convention; first arg is this)
typedef HRESULT(STDMETHODCALLTYPE* PFN_CheckFeatureSupport)(ID3D12Device* self, D3D12_FEATURE Feature, void* pFeatureSupportData, UINT FeatureSupportDataSize);

static std::mutex g_hookMutex;
static PFN_CheckFeatureSupport g_originalCheckFeatureSupport = nullptr;
static void** g_patchedSlot = nullptr;
static void* g_patchedOriginalValue = nullptr;

static const D3D_FEATURE_LEVEL kMaxFeatureLevel = D3D_FEATURE_LEVEL_11_1;
static const D3D_SHADER_MODEL kMaxShaderModel = D3D_SHADER_MODEL_5_1;

static D3D_FEATURE_LEVEL ClampFeatureLevel(D3D_FEATURE_LEVEL fl) {
    // Anything above 11_1 is clamped down to 11_1.
    // Numeric values: 11_0=0xb000, 11_1=0xb100, 12_0=0xc000, 12_1=0xc100, 12_2=0xc200
    if (fl > kMaxFeatureLevel) return kMaxFeatureLevel;
    return fl;
}

static D3D_SHADER_MODEL ClampShaderModel(D3D_SHADER_MODEL sm) {
    if (sm > kMaxShaderModel) return kMaxShaderModel;
    return sm;
}

// Helper to safely check field is in bounds
static bool InBounds(UINT offset, UINT size, UINT dataSize) {
    return (offset + size) <= dataSize;
}

static void ClampOptions(void* p, UINT sz) {
    auto* o = reinterpret_cast<D3D12_FEATURE_DATA_D3D12_OPTIONS*>(p);
    if (!o || sz < sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS)) {
        // Some callers might pass smaller; still try to clamp what fits.
        if (!o) return;
    }
    // Conservative clamps for FL 11_1.
    if (InBounds(offsetof(D3D12_FEATURE_DATA_D3D12_OPTIONS, DoublePrecisionFloatShaderOps), sizeof(BOOL), sz))
        o->DoublePrecisionFloatShaderOps = FALSE; // don't claim; safe
    if (InBounds(offsetof(D3D12_FEATURE_DATA_D3D12_OPTIONS, OutputMergerLogicOp), sizeof(BOOL), sz))
        o->OutputMergerLogicOp = FALSE;
    // MinPrecisionSupport: keep as-is (0 is safe anyway)
    if (InBounds(offsetof(D3D12_FEATURE_DATA_D3D12_OPTIONS, TiledResourcesTier), sizeof(D3D12_TILED_RESOURCES_TIER), sz)) {
        // Tier 1 is broadly safe on FL11_1; clamp down to at most Tier 1.
        if (o->TiledResourcesTier > D3D12_TILED_RESOURCES_TIER_1) {
            Log("  clamp TiledResourcesTier: %d -> 1", (int)o->TiledResourcesTier);
            o->TiledResourcesTier = D3D12_TILED_RESOURCES_TIER_1;
        }
    }
    if (InBounds(offsetof(D3D12_FEATURE_DATA_D3D12_OPTIONS, ResourceBindingTier), sizeof(D3D12_RESOURCE_BINDING_TIER), sz)) {
        // Tier 1 is safest.
        if (o->ResourceBindingTier > D3D12_RESOURCE_BINDING_TIER_1) {
            Log("  clamp ResourceBindingTier: %d -> 1", (int)o->ResourceBindingTier);
            o->ResourceBindingTier = D3D12_RESOURCE_BINDING_TIER_1;
        }
    }
    if (InBounds(offsetof(D3D12_FEATURE_DATA_D3D12_OPTIONS, PSSpecifiedStencilRefSupported), sizeof(BOOL), sz))
        o->PSSpecifiedStencilRefSupported = FALSE;
    if (InBounds(offsetof(D3D12_FEATURE_DATA_D3D12_OPTIONS, TypedUAVLoadAdditionalFormats), sizeof(BOOL), sz))
        o->TypedUAVLoadAdditionalFormats = FALSE;
    if (InBounds(offsetof(D3D12_FEATURE_DATA_D3D12_OPTIONS, ROVsSupported), sizeof(BOOL), sz))
        o->ROVsSupported = FALSE;
    if (InBounds(offsetof(D3D12_FEATURE_DATA_D3D12_OPTIONS, ConservativeRasterizationTier), sizeof(D3D12_CONSERVATIVE_RASTERIZATION_TIER), sz)) {
        if (o->ConservativeRasterizationTier > D3D12_CONSERVATIVE_RASTERIZATION_TIER_NOT_SUPPORTED) {
            Log("  clamp ConservativeRasterizationTier: %d -> 0", (int)o->ConservativeRasterizationTier);
            o->ConservativeRasterizationTier = D3D12_CONSERVATIVE_RASTERIZATION_TIER_NOT_SUPPORTED;
        }
    }
    if (InBounds(offsetof(D3D12_FEATURE_DATA_D3D12_OPTIONS, MaxGPUVirtualAddressBitsPerResource), sizeof(UINT), sz)) {
        // Keep as-is; lowering too much can be weird, but 40+ is fine.
    }
    if (InBounds(offsetof(D3D12_FEATURE_DATA_D3D12_OPTIONS, StandardSwizzle64KBSupported), sizeof(BOOL), sz))
        o->StandardSwizzle64KBSupported = FALSE;
    if (InBounds(offsetof(D3D12_FEATURE_DATA_D3D12_OPTIONS, CrossNodeSharingTier), sizeof(D3D12_CROSS_NODE_SHARING_TIER), sz)) {
        if (o->CrossNodeSharingTier > D3D12_CROSS_NODE_SHARING_TIER_NOT_SUPPORTED) {
            Log("  clamp CrossNodeSharingTier -> NOT_SUPPORTED");
            o->CrossNodeSharingTier = D3D12_CROSS_NODE_SHARING_TIER_NOT_SUPPORTED;
        }
    }
    if (InBounds(offsetof(D3D12_FEATURE_DATA_D3D12_OPTIONS, CrossAdapterRowMajorTextureSupported), sizeof(BOOL), sz))
        o->CrossAdapterRowMajorTextureSupported = FALSE;
    if (InBounds(offsetof(D3D12_FEATURE_DATA_D3D12_OPTIONS, VPAndRTArrayIndexFromAnyShaderFeedingRasterizerSupportedWithoutGSEmulation), sizeof(BOOL), sz))
        o->VPAndRTArrayIndexFromAnyShaderFeedingRasterizerSupportedWithoutGSEmulation = FALSE;
    if (InBounds(offsetof(D3D12_FEATURE_DATA_D3D12_OPTIONS, ResourceHeapTier), sizeof(D3D12_RESOURCE_HEAP_TIER), sz)) {
        if (o->ResourceHeapTier > D3D12_RESOURCE_HEAP_TIER_1) {
            Log("  clamp ResourceHeapTier: %d -> 1", (int)o->ResourceHeapTier);
            o->ResourceHeapTier = D3D12_RESOURCE_HEAP_TIER_1;
        }
    }
}

static void ClampOptions1(void* p, UINT sz) {
    if (!p || sz < sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS1)) return;
    auto* o = reinterpret_cast<D3D12_FEATURE_DATA_D3D12_OPTIONS1*>(p);
    o->WaveOps = FALSE;
    o->WaveLaneCountMin = 0;
    o->WaveLaneCountMax = 0;
    o->TotalLaneCount = 0;
    o->ExpandedComputeResourceStates = FALSE;
    o->Int64ShaderOps = FALSE;
}

static void ClampOptions2(void* p, UINT sz) {
    if (!p || sz < sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS2)) return;
    auto* o = reinterpret_cast<D3D12_FEATURE_DATA_D3D12_OPTIONS2*>(p);
    o->DepthBoundsTestSupported = FALSE;
    o->ProgrammableSamplePositionsTier = D3D12_PROGRAMMABLE_SAMPLE_POSITIONS_TIER_NOT_SUPPORTED;
}

static void ClampOptions3(void* p, UINT sz) {
    if (!p || sz < sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS3)) return;
    auto* o = reinterpret_cast<D3D12_FEATURE_DATA_D3D12_OPTIONS3*>(p);
    o->CopyQueueTimestampQueriesSupported = FALSE;
    o->CastingFullyTypedFormatSupported = FALSE;
    // WriteBufferImmediateSupportFlags: leave as-is (can be 0)
    o->ViewInstancingTier = D3D12_VIEW_INSTANCING_TIER_NOT_SUPPORTED;
    o->BarycentricsSupported = FALSE;
}

static void ClampOptions4(void* p, UINT sz) {
    if (!p || sz < sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS4)) return;
    auto* o = reinterpret_cast<D3D12_FEATURE_DATA_D3D12_OPTIONS4*>(p);
    o->MSAA64KBAlignedTextureSupported = FALSE;
    o->SharedResourceCompatibilityTier = D3D12_SHARED_RESOURCE_COMPATIBILITY_TIER_0;
    o->Native16BitShaderOpsSupported = FALSE;
}

static void ClampOptions5(void* p, UINT sz) {
    if (!p || sz < sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS5)) return;
    auto* o = reinterpret_cast<D3D12_FEATURE_DATA_D3D12_OPTIONS5*>(p);
    o->SRVOnlyTiledResourceTier3 = FALSE;
    o->RenderPassesTier = D3D12_RENDER_PASS_TIER_0;
    o->RaytracingTier = D3D12_RAYTRACING_TIER_NOT_SUPPORTED;
}

static void ClampOptions6(void* p, UINT sz) {
    if (!p || sz < sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS6)) return;
    auto* o = reinterpret_cast<D3D12_FEATURE_DATA_D3D12_OPTIONS6*>(p);
    o->AdditionalShadingRatesSupported = FALSE;
    o->PerPrimitiveShadingRateSupportedWithViewportIndexing = FALSE;
    o->VariableShadingRateTier = D3D12_VARIABLE_SHADING_RATE_TIER_NOT_SUPPORTED;
    o->ShadingRateImageTileSize = 0;
    o->BackgroundProcessingSupported = FALSE;
}

static void ClampOptions7(void* p, UINT sz) {
    if (!p || sz < sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS7)) return;
    auto* o = reinterpret_cast<D3D12_FEATURE_DATA_D3D12_OPTIONS7*>(p);
    o->MeshShaderTier = D3D12_MESH_SHADER_TIER_NOT_SUPPORTED;
    o->SamplerFeedbackTier = D3D12_SAMPLER_FEEDBACK_TIER_NOT_SUPPORTED;
}

static void ClampFeatureLevels(void* p, UINT sz) {
    if (!p || sz < offsetof(D3D12_FEATURE_DATA_FEATURE_LEVELS, MaxSupportedFeatureLevel) + sizeof(D3D_FEATURE_LEVEL)) return;
    auto* o = reinterpret_cast<D3D12_FEATURE_DATA_FEATURE_LEVELS*>(p);
    D3D_FEATURE_LEVEL before = o->MaxSupportedFeatureLevel;
    o->MaxSupportedFeatureLevel = ClampFeatureLevel(o->MaxSupportedFeatureLevel);
    if (before != o->MaxSupportedFeatureLevel) {
        Log("  clamp MaxSupportedFeatureLevel: %s -> %s", FLName(before), FLName(o->MaxSupportedFeatureLevel));
    }
}

// Features whose data buffer is purely an output capability struct (no caller input).
// For these, when the real driver says "not supported", handing back a zeroed struct
// is a safe "empty" answer for games that read the struct without checking HRESULT.
static bool IsOutputOnlyFeature(D3D12_FEATURE f) {
    switch (f) {
    case D3D12_FEATURE_D3D12_OPTIONS:
    case D3D12_FEATURE_ARCHITECTURE:
    case D3D12_FEATURE_ARCHITECTURE1:
    case D3D12_FEATURE_GPU_VIRTUAL_ADDRESS_SUPPORT:
    case D3D12_FEATURE_SHADER_MODEL:
    case D3D12_FEATURE_D3D12_OPTIONS1:
    case D3D12_FEATURE_PROTECTED_RESOURCE_SESSION_SUPPORT:
    case D3D12_FEATURE_ROOT_SIGNATURE:
    case D3D12_FEATURE_D3D12_OPTIONS2:
    case D3D12_FEATURE_SHADER_CACHE:
    case D3D12_FEATURE_COMMAND_QUEUE_PRIORITY:
    case D3D12_FEATURE_D3D12_OPTIONS3:
    case D3D12_FEATURE_EXISTING_HEAPS:
    case D3D12_FEATURE_D3D12_OPTIONS4:
    case D3D12_FEATURE_SERIALIZATION:
    case D3D12_FEATURE_CROSS_NODE:
    case D3D12_FEATURE_D3D12_OPTIONS5:
    case D3D12_FEATURE_D3D12_OPTIONS6:
    case D3D12_FEATURE_QUERY_META_COMMAND:
    case D3D12_FEATURE_D3D12_OPTIONS7:
    case D3D12_FEATURE_PROTECTED_RESOURCE_SESSION_TYPE_COUNT:
    case D3D12_FEATURE_PROTECTED_RESOURCE_SESSION_TYPES:
        return true;
    default:
        return false;
    }
}

// If the real CheckFeatureSupport(FEATURE_LEVELS) failed, try to answer with 11_1
// when the caller's list contains it.
static HRESULT FillFeatureLevelsFallback(void* p, UINT sz) {
    if (!p || sz < offsetof(D3D12_FEATURE_DATA_FEATURE_LEVELS, NumFeatureLevels) + sizeof(UINT)) return E_INVALIDARG;
    auto* o = reinterpret_cast<D3D12_FEATURE_DATA_FEATURE_LEVELS*>(p);
    if (!o->pFeatureLevelsRequested || o->NumFeatureLevels == 0) return E_INVALIDARG;
    if (sz < sizeof(D3D12_FEATURE_DATA_FEATURE_LEVELS)) return E_INVALIDARG;
    for (UINT i = 0; i < o->NumFeatureLevels; ++i) {
        if (o->pFeatureLevelsRequested[i] == kMaxFeatureLevel) {
            o->MaxSupportedFeatureLevel = kMaxFeatureLevel;
            o->NumFeatureLevelsSupported = i + 1;
            Log("  FEATURE_LEVELS fallback: MaxSupportedFeatureLevel=%s (index %u)", FLName(kMaxFeatureLevel), i);
            return S_OK;
        }
    }
    return E_FAIL;
}

static HRESULT FillShaderModelFallback(void* p, UINT sz) {
    if (!p || sz < sizeof(D3D12_FEATURE_DATA_SHADER_MODEL)) return E_INVALIDARG;
    auto* o = reinterpret_cast<D3D12_FEATURE_DATA_SHADER_MODEL*>(p);
    // Report SM 5.1 as a safe minimum for FL 11_1.
    o->HighestShaderModel = kMaxShaderModel;
    Log("  SHADER_MODEL fallback: HighestShaderModel=0x%x", (unsigned)kMaxShaderModel);
    return S_OK;
}

static void ClampShaderModel(void* p, UINT sz) {
    if (!p || sz < sizeof(D3D12_FEATURE_DATA_SHADER_MODEL)) return;
    auto* o = reinterpret_cast<D3D12_FEATURE_DATA_SHADER_MODEL*>(p);
    D3D_SHADER_MODEL before = o->HighestShaderModel;
    o->HighestShaderModel = ClampShaderModel(o->HighestShaderModel);
    if (before != o->HighestShaderModel) {
        Log("  clamp HighestShaderModel: 0x%x -> 0x%x", (unsigned)before, (unsigned)o->HighestShaderModel);
    }
}
static HRESULT STDMETHODCALLTYPE Hook_CheckFeatureSupport(
    ID3D12Device* self,
    D3D12_FEATURE Feature,
    void* pFeatureSupportData,
    UINT FeatureSupportDataSize)
{
    if (!g_originalCheckFeatureSupport) return E_FAIL;

    HRESULT hr = g_originalCheckFeatureSupport(self, Feature, pFeatureSupportData, FeatureSupportDataSize);

    Log("CheckFeatureSupport(%s, size=%u) -> hr=0x%08X", FeatureName(Feature), FeatureSupportDataSize, (unsigned)hr);

    if (FAILED(hr)) {
        if (Feature == D3D12_FEATURE_FEATURE_LEVELS) {
            HRESULT fb = FillFeatureLevelsFallback(pFeatureSupportData, FeatureSupportDataSize);
            if (SUCCEEDED(fb)) return fb;
        }
        if (Feature == D3D12_FEATURE_SHADER_MODEL) {
            HRESULT fb = FillShaderModelFallback(pFeatureSupportData, FeatureSupportDataSize);
            if (SUCCEEDED(fb)) return fb;
        }
        if (IsOutputOnlyFeature(Feature) && pFeatureSupportData && FeatureSupportDataSize > 0) {
            // Feature does not exist on this driver -> report "empty" capability struct.
            memset(pFeatureSupportData, 0, FeatureSupportDataSize);
            Log("  feature %s unsupported by driver -> zeroed output, returning S_OK", FeatureName(Feature));
            return S_OK;
        }
        // Input-dependent or unknown feature: keep the real failure.
        return hr;
    }

    if (!pFeatureSupportData || FeatureSupportDataSize == 0) return hr;

    switch (Feature) {
    case D3D12_FEATURE_FEATURE_LEVELS:
        ClampFeatureLevels(pFeatureSupportData, FeatureSupportDataSize);
        break;
    case D3D12_FEATURE_SHADER_MODEL:
        ClampShaderModel(pFeatureSupportData, FeatureSupportDataSize);
        break;
    case D3D12_FEATURE_D3D12_OPTIONS:
        ClampOptions(pFeatureSupportData, FeatureSupportDataSize);
        break;
    case D3D12_FEATURE_D3D12_OPTIONS1:
        ClampOptions1(pFeatureSupportData, FeatureSupportDataSize);
        break;
    case D3D12_FEATURE_D3D12_OPTIONS2:
        ClampOptions2(pFeatureSupportData, FeatureSupportDataSize);
        break;
    case D3D12_FEATURE_D3D12_OPTIONS3:
        ClampOptions3(pFeatureSupportData, FeatureSupportDataSize);
        break;
    case D3D12_FEATURE_D3D12_OPTIONS4:
        ClampOptions4(pFeatureSupportData, FeatureSupportDataSize);
        break;
    case D3D12_FEATURE_D3D12_OPTIONS5:
        ClampOptions5(pFeatureSupportData, FeatureSupportDataSize);
        break;
    case D3D12_FEATURE_D3D12_OPTIONS6:
        ClampOptions6(pFeatureSupportData, FeatureSupportDataSize);
        break;
    case D3D12_FEATURE_D3D12_OPTIONS7:
        ClampOptions7(pFeatureSupportData, FeatureSupportDataSize);
        break;
    default:
        // For features we don't explicitly know: leave as-is.
        // (Many are informational and safe to forward.)
        break;
    }

    return hr;
}

void InstallDeviceHook(ID3D12Device* device) {
    if (!device) return;
    std::lock_guard<std::mutex> lock(g_hookMutex);
    if (g_originalCheckFeatureSupport) {
        // Already hooked (one global hook). Safe because vtable slot is shared per class.
        return;
    }

    // vtable layout (ID3D12Device : ID3D12Object : IUnknown):
    //   0: QueryInterface
    //   1: AddRef
    //   2: Release
    //   3: GetPrivateData
    //   4: SetPrivateData
    //   5: SetPrivateDataInterface
    //   6: SetName
    //   7: GetNodeCount
    //   8: CreateCommandQueue
    //   9: CreateCommandAllocator
    //  10: CreateGraphicsPipelineState
    //  11: CreateComputePipelineState
    //  12: CreateCommandList
    //  13: CheckFeatureSupport  <-- target
    void** vtbl = *reinterpret_cast<void***>(device);
    const int kCheckFeatureSupportIndex = 13;
    void** slot = &vtbl[kCheckFeatureSupportIndex];

    DWORD oldProtect = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &oldProtect)) {
        Log("VirtualProtect failed (err=%lu) while hooking CheckFeatureSupport", GetLastError());
        return;
    }

    g_originalCheckFeatureSupport = reinterpret_cast<PFN_CheckFeatureSupport>(*slot);
    g_patchedSlot = slot;
    g_patchedOriginalValue = *slot;
    *slot = reinterpret_cast<void*>(&Hook_CheckFeatureSupport);

    DWORD dummy = 0;
    VirtualProtect(slot, sizeof(void*), oldProtect, &dummy);

    Log("Hooked ID3D12Device::CheckFeatureSupport at slot %p (orig=%p)", (void*)slot, (void*)g_originalCheckFeatureSupport);
}
