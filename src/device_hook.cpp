#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d12.h>
#include <d3dcommon.h>
#include <mutex>
#include <cstring>
#include <cstdint>
#include <cstddef>
#include <cstdio>

#include "device_hook.h"
#include "proxy_config.h"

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

static D3D_FEATURE_LEVEL ClampFeatureLevel(D3D_FEATURE_LEVEL fl) {
    // Anything above the configured max (default 11_1) is clamped down to it.
    // Numeric values: 11_0=0xb000, 11_1=0xb100, 12_0=0xc000, 12_1=0xc100, 12_2=0xc200
    // WARP genuinely provides 12_1 in software, so clamping there would only hurt.
    if (Cfg().forceWarp) return fl;
    const D3D_FEATURE_LEVEL maxFL = Cfg().maxFeatureLevel;
    if (fl > maxFL) return maxFL;
    return fl;
}

static D3D_SHADER_MODEL ClampShaderModel(D3D_SHADER_MODEL sm) {
    const D3D_SHADER_MODEL maxSM = Cfg().maxShaderModel;
    if (sm > maxSM) return maxSM;
    return sm;
}

// Verbose diagnostics: log a raw buffer as 32-bit words so a single run is enough
// to reconstruct exactly what the driver reported before/after clamping.
static void DumpWords(const char* tag, const void* p, UINT sz) {
    if (Cfg().logLevel < 2 || !p || sz == 0) return;
    const unsigned* w = reinterpret_cast<const unsigned*>(p);
    const UINT count = sz / 4;
    char line[512] = {};
    int written = 0;
    for (UINT i = 0; i < count; ++i) {
        int n = snprintf(line + written, sizeof(line) - (size_t)written, "%08X ", w[i]);
        if (n <= 0) break;
        written += n;
        if (written >= (int)sizeof(line) - 12) {
            Log("  %s %s", tag, line);
            written = 0;
            line[0] = '\0';
        }
    }
    if (written > 0) Log("  %s %s", tag, line);
}

// Helper to safely check field is in bounds
static bool InBounds(UINT offset, UINT size, UINT dataSize) {
    return (offset + size) <= dataSize;
}

static void ClampOptions(void* p, UINT sz) {
    if (!Cfg().clampOptions) return;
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

#if defined(D3D12_FEATURE_D3D12_OPTIONS8)
static void ClampOptions8(void* p, UINT sz) {
    if (!p || sz < sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS8)) return;
    auto* o = reinterpret_cast<D3D12_FEATURE_DATA_D3D12_OPTIONS8*>(p);
    o->UnalignedBlockTexturesSupported = FALSE;
}
#endif

#if defined(D3D12_FEATURE_D3D12_OPTIONS9)
static void ClampOptions9(void* p, UINT sz) {
    if (!p || sz < sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS9)) return;
    auto* o = reinterpret_cast<D3D12_FEATURE_DATA_D3D12_OPTIONS9*>(p);
    o->MeshShaderPipelineStatsSupported = FALSE;
    o->MeshShaderSupportsFullRangeRenderTargetArrayIndex = FALSE;
    o->AtomicInt64OnTypedResourceSupported = FALSE;
    o->AtomicInt64OnGroupSharedSupported = FALSE;
    o->DerivativesInMeshAndAmplificationShadersSupported = FALSE;
    o->WaveMMATier = D3D12_WAVE_MMA_TIER_NOT_SUPPORTED;
}
#endif

#if defined(D3D12_FEATURE_D3D12_OPTIONS10)
static void ClampOptions10(void* p, UINT sz) {
    if (!p || sz < sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS10)) return;
    auto* o = reinterpret_cast<D3D12_FEATURE_DATA_D3D12_OPTIONS10*>(p);
    o->VariableRateShadingSumCombinerSupported = FALSE;
    o->MeshShaderPerPrimitiveShadingRateSupported = FALSE;
}
#endif

#if defined(D3D12_FEATURE_D3D12_OPTIONS11)
static void ClampOptions11(void* p, UINT sz) {
    if (!p || sz < sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS11)) return;
    auto* o = reinterpret_cast<D3D12_FEATURE_DATA_D3D12_OPTIONS11*>(p);
    o->AtomicInt64OnDescriptorHeapResourceSupported = FALSE;
}
#endif

#if defined(D3D12_FEATURE_D3D12_OPTIONS12)
static void ClampOptions12(void* p, UINT sz) {
    if (!p || sz < sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS12)) return;
    auto* o = reinterpret_cast<D3D12_FEATURE_DATA_D3D12_OPTIONS12*>(p);
    o->MSPrimitivesPipelineStatisticIncludesCulledPrimitives = FALSE;
    o->EnhancedBarriersSupported = FALSE;
    o->RelaxedFormatCastingSupported = FALSE;
}
#endif

#if defined(D3D12_FEATURE_D3D12_OPTIONS13)
static void ClampOptions13(void* p, UINT sz) {
    if (!p || sz < sizeof(D3D12_FEATURE_DATA_D3D12_OPTIONS13)) return;
    auto* o = reinterpret_cast<D3D12_FEATURE_DATA_D3D12_OPTIONS13*>(p);
    o->UnrestrictedBufferTextureCopyPitchSupported = FALSE;
    o->UnrestrictedVertexElementAlignmentSupported = FALSE;
    o->InvertedViewportHeightFlipsYSupported = FALSE;
    o->InvertedViewportDepthFlipsZSupported = FALSE;
    o->TextureCopyBetweenDimensionsSupported = FALSE;
    o->AlphaBlendFactorSupported = FALSE;
}
#endif

static void ClampFeatureLevels(void* p, UINT sz) {
    if (!p || sz < offsetof(D3D12_FEATURE_DATA_FEATURE_LEVELS, MaxSupportedFeatureLevel) + sizeof(D3D_FEATURE_LEVEL)) return;
    if (!Cfg().clampFeatureLevel) return;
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
// (reserved for future: explicit pure-output classification)

static bool IsInputDependentFeature(D3D12_FEATURE f) {
    // Caller provides input fields that must not be blindly zeroed.
    switch (f) {
    case D3D12_FEATURE_FORMAT_SUPPORT:              // Format in
    case D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS:  // Format/SampleCount in
    case D3D12_FEATURE_FORMAT_INFO:                 // Format in
    case D3D12_FEATURE_FEATURE_LEVELS:               // pFeatureLevelsRequested in (handled specially)
    case D3D12_FEATURE_SHADER_MODEL:                 // HighestShaderModel in/out (handled specially)
    case D3D12_FEATURE_ROOT_SIGNATURE:               // HighestVersion in/out
    case D3D12_FEATURE_PROTECTED_RESOURCE_SESSION_SUPPORT: // NodeIndex in
    case D3D12_FEATURE_PROTECTED_RESOURCE_SESSION_TYPE_COUNT: // NodeIndex in
    case D3D12_FEATURE_PROTECTED_RESOURCE_SESSION_TYPES:     // NodeIndex/count in
    case D3D12_FEATURE_QUERY_META_COMMAND:           // command id in
        return true;
    default:
        return false;
    }
}

// If the real CheckFeatureSupport(FEATURE_LEVELS) failed, pick the highest requested
// level that is <= 11_1.
static HRESULT FillFeatureLevelsFallback(void* p, UINT sz) {
    if (!p || sz < sizeof(D3D12_FEATURE_DATA_FEATURE_LEVELS)) return E_INVALIDARG;
    auto* o = reinterpret_cast<D3D12_FEATURE_DATA_FEATURE_LEVELS*>(p);
    if (!o->pFeatureLevelsRequested || o->NumFeatureLevels == 0) return E_INVALIDARG;

    if (!Cfg().clampFeatureLevel) {
        Log("  FEATURE_LEVELS fallback skipped (ClampFeatureLevel=0)");
        return E_FAIL;
    }
    const D3D_FEATURE_LEVEL maxFL = Cfg().maxFeatureLevel;
    D3D_FEATURE_LEVEL best = (D3D_FEATURE_LEVEL)0;
    for (UINT i = 0; i < o->NumFeatureLevels; ++i) {
        D3D_FEATURE_LEVEL req = o->pFeatureLevelsRequested[i];
        if (req <= maxFL && req > best) best = req;
    }
    if (best != (D3D_FEATURE_LEVEL)0) {
        o->MaxSupportedFeatureLevel = best;
        Log("  FEATURE_LEVELS fallback: MaxSupportedFeatureLevel=%s", FLName(best));
        return S_OK;
    }
    return E_FAIL;
}

static HRESULT FillShaderModelFallback(void* p, UINT sz) {
    if (!p || sz < sizeof(D3D12_FEATURE_DATA_SHADER_MODEL)) return E_INVALIDARG;
    auto* o = reinterpret_cast<D3D12_FEATURE_DATA_SHADER_MODEL*>(p);
    // Report the configured ceiling (default SM 5.1, the safe minimum for FL 11_1).
    o->HighestShaderModel = Cfg().maxShaderModel;
    Log("  SHADER_MODEL fallback: HighestShaderModel=0x%x", (unsigned)Cfg().maxShaderModel);
    return S_OK;
}

static void ClampShaderModel(void* p, UINT sz) {
    if (!p || sz < sizeof(D3D12_FEATURE_DATA_SHADER_MODEL)) return;
    if (!Cfg().clampShaderModel) return;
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

    const ProxyConfig& cfg = Cfg();

    // On WARP the reported capabilities are real (FL 12_1 in software). Clamping them
    // would make the engine choose a weaker path than WARP can actually run.
    const bool clampsActive = !cfg.forceWarp;

    // FORMAT_SUPPORT carries caller input; remember it so the log line stays readable.
    UINT inFormat = 0;
    const bool isFormatQuery = (Feature == D3D12_FEATURE_FORMAT_SUPPORT);
    if (isFormatQuery && pFeatureSupportData &&
        FeatureSupportDataSize >= sizeof(D3D12_FEATURE_DATA_FORMAT_SUPPORT)) {
        inFormat = (UINT)reinterpret_cast<D3D12_FEATURE_DATA_FORMAT_SUPPORT*>(pFeatureSupportData)->Format;
        DumpWords("in :", pFeatureSupportData, FeatureSupportDataSize);
    }

    HRESULT hr = g_originalCheckFeatureSupport(self, Feature, pFeatureSupportData, FeatureSupportDataSize);

    if (isFormatQuery) {
        if (cfg.logFormatSupport || cfg.logLevel >= 2) {
            unsigned s1 = 0, s2 = 0;
            if (SUCCEEDED(hr) && pFeatureSupportData &&
                FeatureSupportDataSize >= sizeof(D3D12_FEATURE_DATA_FORMAT_SUPPORT)) {
                auto* f = reinterpret_cast<D3D12_FEATURE_DATA_FORMAT_SUPPORT*>(pFeatureSupportData);
                s1 = (unsigned)f->Support1;
                s2 = (unsigned)f->Support2;
            }
            Log("CheckFeatureSupport(FORMAT_SUPPORT, fmt=%u, size=%u) -> hr=0x%08X support1=0x%08X support2=0x%08X",
                inFormat, FeatureSupportDataSize, (unsigned)hr, s1, s2);
        }
    } else if (cfg.logLevel >= 1) {
        Log("CheckFeatureSupport(%s, size=%u) -> hr=0x%08X",
            FeatureName(Feature), FeatureSupportDataSize, (unsigned)hr);
    }

    // ForceWARP: WARP reports genuine FL 12_1 capabilities, so the proxy becomes a pure
    // pass-through (logging only). Rewriting or faking any capability here would push the
    // engine onto a weaker path than the software rasterizer can actually execute.
    if (!clampsActive) return hr;

    if (FAILED(hr)) {
        if (Feature == D3D12_FEATURE_FEATURE_LEVELS) {
            HRESULT fb = FillFeatureLevelsFallback(pFeatureSupportData, FeatureSupportDataSize);
            if (SUCCEEDED(fb)) return fb;
        }
        if (Feature == D3D12_FEATURE_SHADER_MODEL) {
            HRESULT fb = FillShaderModelFallback(pFeatureSupportData, FeatureSupportDataSize);
            if (SUCCEEDED(fb)) return fb;
        }

        // "Can't do / not supported" policy, configurable:
        //   FailUnknownFeatures=1 -> be honest, surface the real HRESULT.
        //   ZeroUnknownFeatures=1 -> report "capability = none" with S_OK.
        //   both 0                -> pass the real failure through unchanged.
        const bool inputDependent = IsInputDependentFeature(Feature);
        const bool haveBuffer = (pFeatureSupportData && FeatureSupportDataSize > 0);

        if (cfg.failUnknownFeatures) {
            Log("  feature %s failed -> FailUnknownFeatures=1, surfacing hr=0x%08X",
                FeatureName(Feature), (unsigned)hr);
            return hr;
        }
        if (cfg.zeroUnknownFeatures && haveBuffer && !inputDependent) {
            memset(pFeatureSupportData, 0, FeatureSupportDataSize);
            Log("  feature %s unsupported/failed -> zeroed output, returning S_OK", FeatureName(Feature));
            return S_OK;
        }

        Log("  feature %s failed and is input-dependent -> passing through hr", FeatureName(Feature));
        return hr;
    }

    if (!pFeatureSupportData || FeatureSupportDataSize == 0) return hr;

    if (cfg.logLevel >= 2) DumpWords("out:", pFeatureSupportData, FeatureSupportDataSize);

    switch (Feature) {
    case D3D12_FEATURE_FEATURE_LEVELS:
        ClampFeatureLevels(pFeatureSupportData, FeatureSupportDataSize);
        break;
    case D3D12_FEATURE_SHADER_MODEL:
        ClampShaderModel(pFeatureSupportData, FeatureSupportDataSize);
        break;
    case D3D12_FEATURE_D3D12_OPTIONS:
        if (cfg.clampOptions) ClampOptions(pFeatureSupportData, FeatureSupportDataSize);
        break;
    case D3D12_FEATURE_D3D12_OPTIONS1:
        if (cfg.clampOptions) ClampOptions1(pFeatureSupportData, FeatureSupportDataSize);
        break;
    case D3D12_FEATURE_D3D12_OPTIONS2:
        if (cfg.clampOptions) ClampOptions2(pFeatureSupportData, FeatureSupportDataSize);
        break;
    case D3D12_FEATURE_D3D12_OPTIONS3:
        if (cfg.clampOptions) ClampOptions3(pFeatureSupportData, FeatureSupportDataSize);
        break;
    case D3D12_FEATURE_D3D12_OPTIONS4:
        if (cfg.clampOptions) ClampOptions4(pFeatureSupportData, FeatureSupportDataSize);
        break;
    case D3D12_FEATURE_D3D12_OPTIONS5:
        if (cfg.clampOptions) ClampOptions5(pFeatureSupportData, FeatureSupportDataSize);
        break;
    case D3D12_FEATURE_D3D12_OPTIONS6:
        if (cfg.clampOptions) ClampOptions6(pFeatureSupportData, FeatureSupportDataSize);
        break;
    case D3D12_FEATURE_D3D12_OPTIONS7:
        if (cfg.clampOptions) ClampOptions7(pFeatureSupportData, FeatureSupportDataSize);
        break;
#if defined(D3D12_FEATURE_D3D12_OPTIONS8)
    case D3D12_FEATURE_D3D12_OPTIONS8:
        if (cfg.clampOptions) ClampOptions8(pFeatureSupportData, FeatureSupportDataSize);
        break;
#endif
#if defined(D3D12_FEATURE_D3D12_OPTIONS9)
    case D3D12_FEATURE_D3D12_OPTIONS9:
        if (cfg.clampOptions) ClampOptions9(pFeatureSupportData, FeatureSupportDataSize);
        break;
#endif
#if defined(D3D12_FEATURE_D3D12_OPTIONS10)
    case D3D12_FEATURE_D3D12_OPTIONS10:
        if (cfg.clampOptions) ClampOptions10(pFeatureSupportData, FeatureSupportDataSize);
        break;
#endif
#if defined(D3D12_FEATURE_D3D12_OPTIONS11)
    case D3D12_FEATURE_D3D12_OPTIONS11:
        if (cfg.clampOptions) ClampOptions11(pFeatureSupportData, FeatureSupportDataSize);
        break;
#endif
#if defined(D3D12_FEATURE_D3D12_OPTIONS12)
    case D3D12_FEATURE_D3D12_OPTIONS12:
        if (cfg.clampOptions) ClampOptions12(pFeatureSupportData, FeatureSupportDataSize);
        break;
#endif
#if defined(D3D12_FEATURE_D3D12_OPTIONS13)
    case D3D12_FEATURE_D3D12_OPTIONS13:
        if (cfg.clampOptions) ClampOptions13(pFeatureSupportData, FeatureSupportDataSize);
        break;
#endif
    default: {
        // Unknown/newer feature.
        // For newer capability/OPTIONS features we don't know how to clamp: report "empty"
        // (conservative) so the game doesn't see unsupported 12.x capabilities.
        const UINT v = (UINT)Feature;
        const bool looksLikeCapability = (v >= 36); // OPTIONS8+ and future caps
        if (looksLikeCapability && cfg.zeroUnknownFeatures && !IsInputDependentFeature(Feature)) {
            memset(pFeatureSupportData, 0, FeatureSupportDataSize);
            Log("  unknown capability feature %u (%s) -> zeroed (empty)", (unsigned)Feature, FeatureName(Feature));
        } else {
            Log("  unknown feature %u (%s) -> left as-is", (unsigned)Feature, FeatureName(Feature));
        }
        break;
    }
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
