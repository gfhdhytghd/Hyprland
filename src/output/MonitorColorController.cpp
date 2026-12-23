#include "MonitorColorController.hpp"
#include "Damage.hpp"
#include "Monitor.hpp"
#include "../config/ConfigValue.hpp"
#include "../debug/log/Logger.hpp"
#include "../desktop/view/window/Window.hpp"
#include "../i18n/Engine.hpp"
#include "../notification/NotificationOverlay.hpp"
#include "../pointer/PointerManager.hpp"
#include "../protocols/ColorManagement.hpp"
#include "../protocols/types/ContentType.hpp"

using namespace Monitor;
using namespace NColorManagement;
using enum NContentType::eContentType;

CMonitorColorController::CMonitorColorController(CMonitor* monitor) : m_monitor(monitor) {
    ;
}

void CMonitorColorController::invalidate() {
    m_previousFSWindow.reset();
}

void CMonitorColorController::resetCTM() {
    m_noShaderCTM = false;
    m_noShaderCM  = false;
    invalidate();
}

void CMonitorColorController::markCTMDirty() {
    m_ctmUpdated = true;
}

void CMonitorColorController::markCTMStaged() {
    m_ctmUpdated = false;
}

bool CMonitorColorController::ctmDirty() const {
    return m_ctmUpdated;
}

bool CMonitorColorController::noShaderCM() const {
    return m_noShaderCM;
}

const PImageDescription& CMonitorColorController::fullscreenCTMSource() const {
    return m_fullscreenCTMSource;
}

const SFullscreenCTMInputs& CMonitorColorController::fullscreenCTMInputs() const {
    return m_fullscreenCTMInputs;
}

const CMonitorColorController::SHDRMetadataSource& CMonitorColorController::hdrMetadataSource() const {
    return m_hdrMetadataSource;
}

void CMonitorColorController::setHDRMetadataSource(const SHDRMetadataSource& source) {
    m_hdrMetadataSource = source;
}

static void applySurfaceHDRMetadata(const SImageDescription& description, PHLMONITOR pMonitor) {
    // Preserve the fullscreen surface's mastering metadata during a scanout dropout.
    // Composited frames have no known content light levels (CTA-861.3: 0 = unknown).
    const auto WANTED = selectHDRMetadata(description, true);
    if (hdrMetadataEqual(WANTED, pMonitor->m_output->state->state().hdrMetadata))
        return;

    LOG(Log::INFO, "[CM] Updating HDR metadata from surface");
    pMonitor->m_output->state->setHDRMetadata(WANTED);
}

void CMonitorColorController::apply() {
    const auto  pMonitor    = m_monitor->m_self.lock();
    const auto  oldMetadata = pMonitor->m_output->state->state().hdrMetadata;
    static auto PCT         = CConfigValue<Config::BOOL>("render:send_content_type");

    // One snapshot of the presented fullscreen window, one capability snapshot and one decision set the encoded pixels, the connector
    // signalling, the auto HDR offer and the CTM below: they must never disagree.
    const auto FULLSCREEN_WINDOW = pMonitor->updateFullscreenColorSource();
    const auto CAPS              = pMonitor->colorCapabilities();
    const auto ENCODING          = resolveOutputEncoding(pMonitor->outputEncodingInputs(CAPS));
    const bool wantHDR           = ENCODING.hdr();
    pMonitor->applyOutputEncoding(ENCODING);

    // Surface metadata belongs to the buffer that reaches the display: the solitary resource scanout submits, or that a composited frame
    // shows alone. The output's own metadata is built only when the decision compares with it.
    const auto&                        OUTPUT = pMonitor->m_imageDescription->value();
    std::optional<hdr_output_metadata> outputMetadata;
    const auto                         OUTPUT_METADATA = [&]() -> const hdr_output_metadata& {
        if (!outputMetadata)
            outputMetadata = selectHDRMetadata(OUTPUT, CAPS.hdr && wantHDR);
        return *outputMetadata;
    };
    const bool SCANOUT  = !pMonitor->m_lastScanout.expired();
    const auto SURFACE  = CAPS.hdr && wantHDR && (SCANOUT || m_hdrMetadataSource.fromSurface) ? pMonitor->solitaryColorDescription() : PImageDescription{};
    const auto METADATA = decideHDRMetadata(
        {
            .hdrSupported      = CAPS.hdr,
            .wantHDR           = wantHDR,
            .stagedHDR         = pMonitor->inHDR(),
            .initialized       = m_needsHDRupdate,
            .scanoutCandidate  = SCANOUT && SURFACE && SURFACE->value().transferFunction == CM_TRANSFER_FUNCTION_ST2084_PQ,
            .fromSurface       = m_hdrMetadataSource.fromSurface,
            .surfaceWindow     = FULLSCREEN_WINDOW && m_hdrMetadataSource.window == FULLSCREEN_WINDOW,
            .surfaceComposites = SURFACE && compositeReproducesSurface(SURFACE->value(), OUTPUT) && pMonitor->fullscreenCoversFrame(),
        },
        [&] { return hdrMetadataEqual(OUTPUT_METADATA(), pMonitor->m_output->state->state().hdrMetadata); });

    switch (METADATA.source) {
        case HDR_METADATA_KEEP: break;
        case HDR_METADATA_OUTPUT:
            if (METADATA.force || !hdrMetadataEqual(OUTPUT_METADATA(), pMonitor->m_output->state->state().hdrMetadata)) {
                LOG(Log::INFO, !CAPS.hdr ? "[CM] HDR not supported, restoring SDR mode" : (wantHDR ? "[CM] Updating HDR metadata from monitor" : "[CM] Restoring SDR mode"));
                pMonitor->m_output->state->setHDRMetadata(OUTPUT_METADATA());
            }
            break;
        case HDR_METADATA_SURFACE: applySurfaceHDRMetadata(SURFACE->value(), pMonitor); break;
    }

    if (!METADATA.keepSurface)
        m_hdrMetadataSource = {};
    m_needsHDRupdate = METADATA.initialized;

    const bool needsWCG = pMonitor->wantsWideColor();
    if (pMonitor->m_output->state->state().wideColorGamut != needsWCG) {
        LOG(Log::TRACE, "Setting wide color gamut {}", needsWCG ? "on" : "off");
        pMonitor->m_output->state->setWideColorGamut(needsWCG);

        // FIXME do not trust enabled10bit, auto switch to 10bit and back if needed
        if (needsWCG && !pMonitor->m_enabled10bit) {
            LOG(Log::WARN, "Wide color gamut is enabled but the display is not in 10bit mode");
            static bool shown = false;
            if (!shown) {
                Notification::overlay()->addNotification(I18n::i18nEngine()->localize(I18n::TXT_KEY_NOTIF_WIDE_COLOR_NOT_10B, {{"name", pMonitor->m_name}}), CHyprColor{}, 15000,
                                                         ICON_WARNING);
                shown = true;
            }
        }
    }

    if (*PCT)
        pMonitor->m_output->state->setContentType(NContentType::toDRM(FULLSCREEN_WINDOW ? FULLSCREEN_WINDOW->getContentType() : CONTENT_TYPE_NONE));

    const auto CTM_INPUTS       = pMonitor->fullscreenCTMInputs();
    const auto OLD_CTM          = pMonitor->m_output->state->state().ctm;
    const bool OLD_BYPASS       = m_noShaderCM;
    const auto OLD_CURSOR_PLANE = Pointer::cursorPlaneDescription(pMonitor->m_imageDescription, m_fullscreenCTMSource, OLD_BYPASS);
    // user CTM changes schedule their own frame, see CMonitor::setCTM
    const bool USER_CTM_UPDATE = m_ctmUpdated;

    // A direct scanout converted by the display hardware owns the CTM, see CMonitor::attemptDirectScanout.
    if (!pMonitor->usesHardwareCM() && (FULLSCREEN_WINDOW != m_previousFSWindow || CTM_INPUTS != m_fullscreenCTMInputs || (!FULLSCREEN_WINDOW && m_noShaderCTM) || m_ctmUpdated)) {
        m_fullscreenCTMInputs = CTM_INPUTS;
        auto decision         = decideFullscreenCTM(CTM_INPUTS);

        if (decision == FS_CTM_CONVERT) {
            auto conversion = pMonitor->solitaryColorDescription()->getPrimaries()->convertMatrix(pMonitor->m_imageDescription->getPrimaries());
            if (pMonitor->m_ctm != Mat3x3::identity() && CTM_INPUTS.interop) {
                const auto&                          ctm    = pMonitor->m_ctm.getMatrix();
                std::array<std::array<double, 3>, 3> values = {
                    {
                        {ctm[0], ctm[1], ctm[2]},
                        {ctm[3], ctm[4], ctm[5]},
                        {ctm[6], ctm[7], ctm[8]},
                    },
                };
                conversion = conversion * Hyprgraphics::CMatrix3(values);
            }
            const auto mat = conversion.mat();
            // clang-format off
            const std::array<float, 9> CTM = {
                mat[0][0], mat[0][1], mat[0][2], //
                mat[1][0], mat[1][1], mat[1][2], //
                mat[2][0], mat[2][1], mat[2][2], //
            };
            // clang-format on

            // The shaders may only skip their conversion once the CTM that replaces it is staged.
            if (pMonitor->stageCTM(CTM)) {
                LOG(Log::INFO, "[CM] Updating fullscreen CTM");
                m_noShaderCTM         = true;
                m_noShaderCM          = true;
                m_fullscreenCTMSource = pMonitor->solitaryColorDescription();
                m_ctmUpdated          = false;
            } else
                decision = fullscreenCTMWithoutConversion(CTM_INPUTS);
        }

        if (decision == FS_CTM_IDENTITY) {
            LOG(Log::INFO, "[CM] Setting identity CTM");
            // only suppresses the composited CTM (hyprsunset), the content still needs shader CM
            m_noShaderCTM = true;
            m_noShaderCM  = false;
            m_ctmUpdated  = false;

            pMonitor->stageCTM(Mat3x3::identity());
        } else if (decision == FS_CTM_RESTORE && m_noShaderCTM) {
            LOG(Log::INFO, "[CM] No fullscreen CTM, restoring previous one");
            m_noShaderCTM = false;
            m_noShaderCM  = false;
            m_ctmUpdated  = true;
        }
    }

    if (m_ctmUpdated && !m_noShaderCTM && !pMonitor->usesHardwareCM()) {
        m_ctmUpdated = false;
        pMonitor->stageCTM(pMonitor->m_ctm);
    }

    if (pMonitor->updateAutoHDROffer() && PROTO::colorManagement)
        PROTO::colorManagement->recheckFeedbacks();

    m_previousFSWindow = FULLSCREEN_WINDOW;

    const bool bypassChanged = OLD_BYPASS != m_noShaderCM;
    const auto CURSOR_PLANE  = Pointer::cursorPlaneDescription(pMonitor->m_imageDescription, m_fullscreenCTMSource, m_noShaderCM);
    if (OLD_CURSOR_PLANE != CURSOR_PLANE)
        Pointer::mgr()->onMonitorImageDescriptionChanged();

    // Staged signalling, a fullscreen CTM decision or a shader bypass change needs a frame that commits it, even without other damage.
    if (!hdrMetadataEqual(oldMetadata, pMonitor->m_output->state->state().hdrMetadata) || bypassChanged || (!USER_CTM_UPDATE && OLD_CTM != pMonitor->m_output->state->state().ctm))
        Monitor::Damage::monitor(pMonitor);
}
