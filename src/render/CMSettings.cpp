#include "CMSettings.hpp"
#include "../helpers/TransferFunction.hpp"
#include "../helpers/cm/OutputEncoding.hpp"

#include "../protocols/types/SurfaceState.hpp"
#include <algorithm>

using namespace Render;
using namespace NColorManagement;

std::array<float, 2> STFRange::shaderMinAndSpan() const {
    return {sc<float>(min), sc<float>(max - min)};
}

STextureColorSource Render::textureColorSource(PImageDescription texture, PImageDescription surface, PImageDescription workFallback) {
    if (texture)
        return {.description = texture};
    if (surface)
        return {.description = surface, .useSurfacePolicy = true};
    if (workFallback)
        return {.description = workFallback};
    return {.description = getDefaultImageDescription(), .useSurfacePolicy = true};
}

eTransferFunction Render::resolveSourceTF(eTransferFunction describedTF, bool surfaceSource, bool cmAwareSurface, NTransferFunction::eTF sdrEOTF) {
    if (!surfaceSource || (describedTF != CM_TRANSFER_FUNCTION_GAMMA22 && describedTF != CM_TRANSFER_FUNCTION_SRGB))
        return describedTF;

    if (cmAwareSurface)
        return sdrEOTF == NTransferFunction::TF_FORCED_GAMMA22 && describedTF == CM_TRANSFER_FUNCTION_SRGB ? CM_TRANSFER_FUNCTION_GAMMA22 : describedTF;

    if (sdrEOTF == NTransferFunction::TF_SRGB)
        return CM_TRANSFER_FUNCTION_SRGB;
    if (sdrEOTF == NTransferFunction::TF_GAMMA22 || sdrEOTF == NTransferFunction::TF_FORCED_GAMMA22)
        return CM_TRANSFER_FUNCTION_GAMMA22;
    return describedTF;
}

eTransferFunction Render::surfaceSourceTF(const SSurfaceState& current, eTransferFunction source, NTransferFunction::eTF policy) {
    return resolveSourceTF(source, true, !!current.imageDescription, policy);
}

STFRange Render::sourceLuminanceRange(const SImageDescription& source, const SImageDescription& target, double referenceScale) {
    STFRange   range{.min = source.encodingMinLuminance() * referenceScale, .max = source.encodingMaxLuminance() * referenceScale};
    const auto isSDR = [](eTransferFunction tf) { return tf == CM_TRANSFER_FUNCTION_SRGB || tf == CM_TRANSFER_FUNCTION_GAMMA22; };
    // For full-scale SDR white the upper endpoint already maps to the target reference.
    // Keep the source range for BT.1886 (it defines the curve), HDR and sources with extra headroom.
    if (isSDR(source.transferFunction) && isSDR(target.transferFunction) && !target.icc.present && source.luminances.max == source.luminances.reference &&
        target.luminances.min >= 0 && target.luminances.min < range.max)
        range.min = target.luminances.min;
    return range;
}

double Render::captureBlack(double black, double reference) {
    // The fork places SDR white at the output reference, including reference_luminance overrides.
    if (!(black >= 0 && black < reference))
        return SDR_MIN_LUMINANCE;
    const auto scaled = black * SDR_REF_LUMINANCE / reference;
    return sc<float>(scaled) < SDR_MAX_LUMINANCE ? scaled : SDR_MIN_LUMINANCE;
}

SCMSettings CCMSettingsCache::get(PImageDescription imageDescription, PImageDescription targetImageDescription, const SCMSettingsInputs& inputs) {
    const auto srcId = imageDescription->id();
    const auto dstId = targetImageDescription->id();
    for (const auto& entry : m_entries) {
        if (entry.sourceId == srcId && entry.targetId == dstId && entry.inputs == inputs)
            return entry.settings;
    }

    const auto& source = imageDescription->value();
    const auto& target = targetImageDescription->value();
    // Reference whites are anchored for every conversion, including SDR content on HDR outputs.
    const double referenceScale  = referenceLuminanceScale(source, target);
    const float  sdrBrightness   = inputs.needsSDRmod && inputs.sdrBrightness > 0 ? inputs.sdrBrightness : 1.0f;
    const float  sourcePeak      = source.maxCLL > 0 ? source.maxCLL : (source.masteringLuminances.max > 0 ? source.masteringLuminances.max : source.luminances.max);
    const float  maxLuminance    = referenceScale * sourcePeak * sdrBrightness;
    const auto   dstMaxLuminance = target.masteringLuminances.max > 0 ? target.masteringLuminances.max : (target.luminances.max > 0 ? target.luminances.max : 10000);

    auto         matrix = imageDescription->getPrimaries()->convertMatrix(targetImageDescription->getPrimaries());
    auto         toXYZ  = targetImageDescription->getPrimaries()->toXYZ();

    const bool   needsMod = inputs.needsSDRmod && ((inputs.sdrSaturation > 0 && inputs.sdrSaturation != 1.0f) || (inputs.sdrBrightness > 0 && inputs.sdrBrightness != 1.0f));

    const bool   needsTonemap = peakNeedsToneMapping(maxLuminance, dstMaxLuminance);

    const auto   sourceRange = sourceLuminanceRange(source, target, referenceScale);
    auto         result      = SCMSettings{
        .sourceTF          = inputs.sourceTF,
        .targetTF          = targetImageDescription->value().transferFunction,
        .srcTFRange        = sourceRange,
        .dstTFRange        = {.min = target.encodingMinLuminance(), .max = target.encodingMaxLuminance()},
        .srcReferenceScale = referenceScale,
        .dstRefLuminance   = targetImageDescription->value().luminances.reference,
        .convertMatrix     = matrix.mat(),

        .needsTonemap            = inputs.tonemapMode != 0 && needsTonemap,
        .tonemapMode             = inputs.tonemapMode,
        .maxLuminance            = needsTonemap && inputs.tonemapMode == 2 ? dstMaxLuminance : maxLuminance,
        .dstMaxLuminance         = dstMaxLuminance,
        .srcMaxLuminance         = referenceScale * sourcePeak,
        .srcMinLuminance         = source.masteringLuminances.max > 0 ? referenceScale * source.masteringLuminances.min : sourceRange.min,
        .dstPrimaries2XYZ        = toXYZ.mat(),
        .needsSDRmod             = needsMod,
        .sdrSaturation           = inputs.needsSDRmod && inputs.sdrSaturation > 0 ? inputs.sdrSaturation : 1.0f,
        .sdrBrightnessMultiplier = sdrBrightness,
    };

    // sdr_min_luminance sets the absolute SDR black level on HDR outputs.
    if (inputs.needsSDRmod && inputs.sdrMinLuminance >= 0 && inputs.sdrMinLuminance < result.srcTFRange.max) {
        result.srcTFRange.min  = inputs.sdrMinLuminance;
        result.srcMinLuminance = inputs.sdrMinLuminance;
    }

    // Linear sources skip toNit, so their pixels take the reference-white ratio through the conversion matrix.
    if (inputs.sourceTF == CM_TRANSFER_FUNCTION_LINEAR)
        for (auto& row : result.convertMatrix)
            for (auto& value : row)
                value *= referenceScale;

    // Bound even a long render session with many unique client descriptions.
    constexpr size_t CAPACITY = 64;
    if (m_entries.size() == CAPACITY)
        m_entries.erase(m_entries.begin());
    m_entries.push_back({.sourceId = srcId, .targetId = dstId, .inputs = inputs, .settings = result});
    return result;
}

void CCMSettingsCache::clear() {
    m_entries.clear();
}
