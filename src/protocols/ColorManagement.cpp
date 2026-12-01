#include "ColorManagement.hpp"
#include "../helpers/cm/Luminance.hpp"
#include "Compositor.hpp"
#include "color-management-v1.hpp"
#include "../output/Monitor.hpp"
#include "core/Output.hpp"
#include "../event/EventBus.hpp"
#include "../managers/eventLoop/EventLoopManager.hpp"
#include "../helpers/cm/ColorManagement.hpp"
#include <cstdint>
#include "../helpers/MiscFunctions.hpp"
#include <cerrno>
#include <unistd.h>

using namespace NColorManagement;

static constexpr double   PRIMARIES_SCALE = 1000000.0;
static constexpr uint64_t LUMINANCE_SCALE = 10000;
static bool               physicalWirePoint(int32_t x, int32_t y) {
    return x >= 0 && y >= 0 && sc<int64_t>(x) + y <= 1000000;
}

// Compare the signed products of 32-bit coordinate differences without overflowing a signed determinant.
struct SWirePoint {
    int32_t x = 0, y = 0;
};

static int orientation(SWirePoint a, SWirePoint b, SWirePoint p) {
    const auto product = [](int64_t x, int64_t y) -> std::pair<int, uint64_t> {
        const auto magnitude = sc<uint64_t>(std::abs(x)) * sc<uint64_t>(std::abs(y));
        return {magnitude == 0 ? 0 : ((x < 0) == (y < 0) ? 1 : -1), magnitude};
    };
    const auto [leftSign, left]   = product(sc<int64_t>(b.x) - a.x, sc<int64_t>(p.y) - a.y);
    const auto [rightSign, right] = product(sc<int64_t>(b.y) - a.y, sc<int64_t>(p.x) - a.x);
    if (leftSign != rightSign)
        return leftSign > rightSign ? 1 : -1;
    return leftSign * ((left > right) - (left < right));
}

static bool whiteInsidePrimaries(SWirePoint red, SWirePoint green, SWirePoint blue, SWirePoint white) {
    const auto side = orientation(red, green, white);
    return side != 0 && orientation(green, blue, white) == side && orientation(blue, red, white) == side;
}

static void setPendingImageDescription(SP<CWLSurfaceResource> surface, PImageDescription description) {
    surface->m_pending.imageDescription             = description;
    surface->m_pending.updated.bits.colorManagement = true;
    surface->m_pending.updated.bits.damage          = true;
    surface->m_pending.damage.add(CBox{{}, surface->m_pending.size});
}

CColorManager::CColorManager(SP<CWpColorManagerV1> resource) : m_resource(resource) {
    if UNLIKELY (!good())
        return;

    m_resource->sendSupportedFeature(WP_COLOR_MANAGER_V1_FEATURE_PARAMETRIC);
    m_resource->sendSupportedFeature(WP_COLOR_MANAGER_V1_FEATURE_SET_PRIMARIES);
    m_resource->sendSupportedFeature(WP_COLOR_MANAGER_V1_FEATURE_SET_LUMINANCES);
    m_resource->sendSupportedFeature(WP_COLOR_MANAGER_V1_FEATURE_WINDOWS_SCRGB);
    m_resource->sendSupportedFeature(WP_COLOR_MANAGER_V1_FEATURE_SET_MASTERING_DISPLAY_PRIMARIES);
    m_resource->sendSupportedFeature(WP_COLOR_MANAGER_V1_FEATURE_EXTENDED_TARGET_VOLUME);

    if (m_resource->version() >= 3)
        m_resource->sendSupportedFeature(WP_COLOR_MANAGER_V1_FEATURE_WINDOWS_BT2100);

    m_resource->sendSupportedPrimariesNamed(WP_COLOR_MANAGER_V1_PRIMARIES_SRGB);
    m_resource->sendSupportedPrimariesNamed(WP_COLOR_MANAGER_V1_PRIMARIES_BT2020);
    m_resource->sendSupportedPrimariesNamed(WP_COLOR_MANAGER_V1_PRIMARIES_PAL_M);
    m_resource->sendSupportedPrimariesNamed(WP_COLOR_MANAGER_V1_PRIMARIES_PAL);
    m_resource->sendSupportedPrimariesNamed(WP_COLOR_MANAGER_V1_PRIMARIES_NTSC);
    m_resource->sendSupportedPrimariesNamed(WP_COLOR_MANAGER_V1_PRIMARIES_GENERIC_FILM);
    m_resource->sendSupportedPrimariesNamed(WP_COLOR_MANAGER_V1_PRIMARIES_DCI_P3);
    m_resource->sendSupportedPrimariesNamed(WP_COLOR_MANAGER_V1_PRIMARIES_DISPLAY_P3);
    m_resource->sendSupportedPrimariesNamed(WP_COLOR_MANAGER_V1_PRIMARIES_ADOBE_RGB);
    m_resource->sendSupportedPrimariesNamed(WP_COLOR_MANAGER_V1_PRIMARIES_CIE1931_XYZ);

    if (m_resource->version() == 1) {
        m_resource->sendSupportedTfNamed(WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_SRGB);
        m_resource->sendSupportedTfNamed(WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_EXT_SRGB);
    } else
        m_resource->sendSupportedTfNamed(WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_COMPOUND_POWER_2_4);

    m_resource->sendSupportedTfNamed(WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_GAMMA22);
    m_resource->sendSupportedTfNamed(WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_GAMMA28);
    m_resource->sendSupportedTfNamed(WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_EXT_LINEAR);
    m_resource->sendSupportedTfNamed(WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST2084_PQ);
    m_resource->sendSupportedTfNamed(WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_HLG);
    m_resource->sendSupportedTfNamed(WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_BT1886);
    m_resource->sendSupportedTfNamed(WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST240);
    m_resource->sendSupportedTfNamed(WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_LOG_100);
    m_resource->sendSupportedTfNamed(WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_LOG_316);
    m_resource->sendSupportedTfNamed(WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_XVYCC);
    m_resource->sendSupportedTfNamed(WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST428);

    m_resource->sendSupportedIntent(WP_COLOR_MANAGER_V1_RENDER_INTENT_PERCEPTUAL);

    m_resource->setDestroy([](CWpColorManagerV1* r) { wl_resource_destroy(r->resource()); });
    m_resource->setGetOutput([](CWpColorManagerV1* r, uint32_t id, wl_resource* output) {
        LOG(Log::TRACE, "Get output for id={}, output={}", id, (uintptr_t)output);

        const auto OUTPUTRESOURCE = CWLOutputResource::fromResource(output);

        const auto RESOURCE = PROTO::colorManagement->m_outputs.emplace_back(
            makeShared<CColorManagementOutput>(makeShared<CWpColorManagementOutputV1>(r->client(), r->version(), id), OUTPUTRESOURCE));

        if UNLIKELY (!RESOURCE->good()) {
            r->noMemory();
            PROTO::colorManagement->m_outputs.pop_back();
            return;
        }

        RESOURCE->m_self = RESOURCE;
    });
    m_resource->setGetSurface([](CWpColorManagerV1* r, uint32_t id, wl_resource* surface) {
        LOG(Log::TRACE, "Get surface for id={}, surface={}", id, (uintptr_t)surface);
        auto SURF = CWLSurfaceResource::fromResource(surface);

        if (!SURF) {
            LOG(Log::ERR, "No surface for resource {}", (uintptr_t)surface);
            r->error(-1, "Invalid surface (2)");
            return;
        }

        if (SURF->m_colorManagement && SURF->m_colorManagement->good()) {
            r->error(WP_COLOR_MANAGER_V1_ERROR_SURFACE_EXISTS, "CM Surface already exists");
            return;
        }

        const auto RESOURCE =
            PROTO::colorManagement->m_surfaces.emplace_back(makeShared<CColorManagementSurface>(makeShared<CWpColorManagementSurfaceV1>(r->client(), r->version(), id), SURF));
        if UNLIKELY (!RESOURCE->good()) {
            r->noMemory();
            PROTO::colorManagement->m_surfaces.pop_back();
            return;
        }

        RESOURCE->m_self = RESOURCE;

        SURF->m_colorManagement = RESOURCE;
    });
    m_resource->setGetSurfaceFeedback([](CWpColorManagerV1* r, uint32_t id, wl_resource* surface) {
        LOG(Log::TRACE, "Get feedback surface for id={}, surface={}", id, (uintptr_t)surface);
        auto SURF = CWLSurfaceResource::fromResource(surface);

        if (!SURF) {
            LOG(Log::ERR, "No surface for resource {}", (uintptr_t)surface);
            r->error(-1, "Invalid surface (2)");
            return;
        }

        const auto RESOURCE = PROTO::colorManagement->m_feedbackSurfaces.emplace_back(
            makeShared<CColorManagementFeedbackSurface>(makeShared<CWpColorManagementSurfaceFeedbackV1>(r->client(), r->version(), id), SURF));

        if UNLIKELY (!RESOURCE->good()) {
            r->noMemory();
            PROTO::colorManagement->m_feedbackSurfaces.pop_back();
            return;
        }

        RESOURCE->m_self = RESOURCE;
    });
    m_resource->setCreateIccCreator(
        [](CWpColorManagerV1* r, uint32_t id) { r->error(WP_COLOR_MANAGER_V1_ERROR_UNSUPPORTED_FEATURE, "ICC surface descriptions are not supported"); });
    m_resource->setCreateParametricCreator([](CWpColorManagerV1* r, uint32_t id) {
        LOG(Log::TRACE, "New parametric creator for id={}", id);

        const auto RESOURCE = PROTO::colorManagement->m_parametricCreators.emplace_back(
            makeShared<CColorManagementParametricCreator>(makeShared<CWpImageDescriptionCreatorParamsV1>(r->client(), r->version(), id)));

        if UNLIKELY (!RESOURCE->good()) {
            r->noMemory();
            PROTO::colorManagement->m_parametricCreators.pop_back();
            return;
        }

        RESOURCE->m_self = RESOURCE;
    });

    m_resource->setCreateWindowsScrgb([](CWpColorManagerV1* r, uint32_t id) {
        LOG(Log::WARN, "New Windows scRGB description id={}", id);

        const auto RESOURCE = PROTO::colorManagement->m_imageDescriptions.emplace_back(
            makeShared<CColorManagementImageDescription>(makeShared<CWpImageDescriptionV1>(r->client(), r->version(), id), false));

        if UNLIKELY (!RESOURCE->good()) {
            r->noMemory();
            PROTO::colorManagement->m_imageDescriptions.pop_back();
            return;
        }

        RESOURCE->m_self     = RESOURCE;
        RESOURCE->m_settings = SCRGB_IMAGE_DESCRIPTION;

        RESOURCE->sendMaybeReady();
    });

    m_resource->setCreateWindowsBt2100([](CWpColorManagerV1* r, uint32_t id) {
        LOG(Log::WARN, "New Windows BT2100 description id={}", id);

        const auto RESOURCE = PROTO::colorManagement->m_imageDescriptions.emplace_back(
            makeShared<CColorManagementImageDescription>(makeShared<CWpImageDescriptionV1>(r->client(), r->version(), id), false));

        if UNLIKELY (!RESOURCE->good()) {
            r->noMemory();
            PROTO::colorManagement->m_imageDescriptions.pop_back();
            return;
        }

        RESOURCE->m_self     = RESOURCE;
        RESOURCE->m_settings = BT2100_IMAGE_DESCRIPTION;

        RESOURCE->sendMaybeReady();
    });

    m_resource->setGetImageDescription([](CWpColorManagerV1* r, uint32_t id, wl_resource* ref) {
        LOG(Log::TRACE, "Get image description for reference={}, id={}", (uintptr_t)ref, id);

        const auto RESOURCE = PROTO::colorManagement->m_imageDescriptions.emplace_back(
            makeShared<CColorManagementImageDescription>(makeShared<CWpImageDescriptionV1>(r->client(), r->version(), id), false));

        if UNLIKELY (!RESOURCE->good()) {
            r->noMemory();
            PROTO::colorManagement->m_imageDescriptions.pop_back();
            return;
        }

        RESOURCE->m_self = RESOURCE;

        const auto OLD_RES = CColorManagementImageDescription::fromReference(ref);
        if UNLIKELY (!OLD_RES || !OLD_RES->ready()) {
            RESOURCE->resource()->sendFailed(WP_IMAGE_DESCRIPTION_V1_CAUSE_UNSUPPORTED, "Reference image description was not found");
            return;
        }

        RESOURCE->m_allowGetInformation = OLD_RES->m_allowGetInformation;
        RESOURCE->m_settings            = OLD_RES->m_settings;

        RESOURCE->sendMaybeReady();
    });

    m_resource->setOnDestroy([this](CWpColorManagerV1* r) { PROTO::colorManagement->destroyResource(this); });

    m_resource->sendDone();
}

bool CColorManager::good() {
    return m_resource->resource();
}

wl_client* CColorManager::client() {
    return m_resource->client();
}

CColorManagementOutput::CColorManagementOutput(SP<CWpColorManagementOutputV1> resource, WP<CWLOutputResource> output) : m_resource(resource), m_output(output) {
    if UNLIKELY (!good())
        return;

    if (m_output) {
        m_monitor      = m_output->m_monitor;
        m_outputGlobal = m_output->m_owner;
    }

    m_client = m_resource->client();

    m_resource->setDestroy([this](CWpColorManagementOutputV1* r) { PROTO::colorManagement->destroyResource(this); });
    m_resource->setOnDestroy([this](CWpColorManagementOutputV1* r) { PROTO::colorManagement->destroyResource(this); });

    m_resource->setGetImageDescription([this](CWpColorManagementOutputV1* r, uint32_t id) {
        LOG(Log::TRACE, "Get image description for output={}, id={}", (uintptr_t)r, id);

        const auto RESOURCE = PROTO::colorManagement->m_imageDescriptions.emplace_back(
            makeShared<CColorManagementImageDescription>(makeShared<CWpImageDescriptionV1>(r->client(), r->version(), id), true));

        if UNLIKELY (!RESOURCE->good()) {
            r->noMemory();
            PROTO::colorManagement->m_imageDescriptions.pop_back();
            return;
        }

        RESOURCE->m_self = RESOURCE;
        if (inert())
            RESOURCE->m_resource->sendFailed(WP_IMAGE_DESCRIPTION_V1_CAUSE_NO_OUTPUT, "No output");
        else {
            RESOURCE->m_settings = m_monitor->m_imageDescription;

            RESOURCE->sendMaybeReady();
        }
    });
}

bool CColorManagementOutput::good() {
    return m_resource->resource();
}

bool CColorManagementOutput::inert() {
    return !m_monitor || !m_monitor->hasOutput() || !m_monitor->enabled() || !m_outputGlobal || m_outputGlobal->isDefunct();
}

wl_client* CColorManagementOutput::client() {
    return m_client;
}

CColorManagementSurface::CColorManagementSurface(SP<CWpColorManagementSurfaceV1> resource, SP<CWLSurfaceResource> surface_) : m_surface(surface_), m_resource(resource) {
    if UNLIKELY (!good())
        return;

    m_client = m_resource->client();

    m_resource->setDestroy([](CWpColorManagementSurfaceV1* r) { wl_resource_destroy(r->resource()); });
    m_resource->setOnDestroy([this](CWpColorManagementSurfaceV1* r) {
        LOG(Log::TRACE, "Destroy wp cm surface {}", (uintptr_t)m_surface.get());
        if (m_surface) {
            setPendingImageDescription(m_surface.lock(), {});
        }
        PROTO::colorManagement->destroyResource(this);
    });

    m_resource->setSetImageDescription([this](CWpColorManagementSurfaceV1* r, wl_resource* image_description, uint32_t render_intent) {
        LOG(Log::TRACE, "Set image description for surface={}, desc={}, intent={}", (uintptr_t)r, (uintptr_t)image_description, render_intent);

        if (!m_surface) {
            r->error(WP_COLOR_MANAGEMENT_SURFACE_V1_ERROR_INERT, "Surface is inert");
            return;
        }

        const auto PO = sc<CWpImageDescriptionV1*>(wl_resource_get_user_data(image_description));
        if (!PO) { // FIXME check validity
            r->error(WP_COLOR_MANAGEMENT_SURFACE_V1_ERROR_IMAGE_DESCRIPTION, "Image description creation failed");
            return;
        }
        if (render_intent != WP_COLOR_MANAGER_V1_RENDER_INTENT_PERCEPTUAL) {
            r->error(WP_COLOR_MANAGEMENT_SURFACE_V1_ERROR_RENDER_INTENT, "Unsupported render intent");
            return;
        }

        const auto imageDescription =
            std::ranges::find_if(PROTO::colorManagement->m_imageDescriptions, [&](const auto& other) { return other->resource()->resource() == image_description; });
        if (imageDescription == PROTO::colorManagement->m_imageDescriptions.end() || !(*imageDescription)->ready()) {
            r->error(WP_COLOR_MANAGEMENT_SURFACE_V1_ERROR_IMAGE_DESCRIPTION, "Image description not found");
            return;
        }

        setPendingImageDescription(m_surface.lock(), (*imageDescription)->m_settings);
    });
    m_resource->setUnsetImageDescription([this](CWpColorManagementSurfaceV1* r) {
        LOG(Log::TRACE, "Unset image description for surface={}", (uintptr_t)r);
        if (!m_surface) {
            r->error(WP_COLOR_MANAGEMENT_SURFACE_V1_ERROR_INERT, "Surface is inert");
            return;
        }

        setPendingImageDescription(m_surface.lock(), {});
    });
    m_destroyListener = m_surface->m_events.destroy.listen([this] { m_surface.reset(); });
}

bool CColorManagementSurface::good() {
    return m_resource && m_resource->resource();
}

wl_client* CColorManagementSurface::client() {
    return m_client;
}

// ICC outputs are fed through an sRGB-indexed 3D LUT and surfaces can't carry ICC descriptions (no ICC creator, no ICC
// source transform), so sRGB is the preferred description that loses nothing. Handing out the ICC one would get the
// client's profile-encoded pixels decoded as gamma 2.2.
static PImageDescription preferredForSurfaces(PImageDescription preferred) {
    return preferred->value().icc.present ? getDefaultImageDescription() : preferred;
}

CColorManagementFeedbackSurface::CColorManagementFeedbackSurface(SP<CWpColorManagementSurfaceFeedbackV1> resource, SP<CWLSurfaceResource> surface_) :
    m_surface(surface_), m_resource(resource) {
    if UNLIKELY (!good())
        return;

    m_client = m_resource->client();

    m_currentPreferred = preferredForSurfaces(m_surface->getPreferredImageDescription());
    m_resource->setDestroy([this](CWpColorManagementSurfaceFeedbackV1* r) {
        LOG(Log::TRACE, "Destroy wp cm feedback surface {}", (uintptr_t)m_surface.get());
        PROTO::colorManagement->destroyResource(this);
    });
    m_resource->setOnDestroy([this](CWpColorManagementSurfaceFeedbackV1* r) {
        LOG(Log::TRACE, "Destroy wp cm feedback surface {}", (uintptr_t)m_surface.get());
        PROTO::colorManagement->destroyResource(this);
    });

    m_resource->setGetPreferred([this](CWpColorManagementSurfaceFeedbackV1* r, uint32_t id) {
        LOG(Log::TRACE, "Get preferred for id {}", id);

        if (m_surface.expired()) {
            r->error(WP_COLOR_MANAGEMENT_SURFACE_FEEDBACK_V1_ERROR_INERT, "Surface is inert");
            return;
        }

        const auto RESOURCE = PROTO::colorManagement->m_imageDescriptions.emplace_back(
            makeShared<CColorManagementImageDescription>(makeShared<CWpImageDescriptionV1>(r->client(), r->version(), id), true));

        if UNLIKELY (!RESOURCE->good()) {
            r->noMemory();
            PROTO::colorManagement->m_imageDescriptions.pop_back();
            return;
        }

        RESOURCE->m_self     = RESOURCE;
        RESOURCE->m_settings = preferredForSurfaces(m_surface->getPreferredImageDescription());

        if (RESOURCE->sendMaybeReady())
            m_queryDiffersFromNotification = RESOURCE->m_settings != m_currentPreferred;
    });

    m_resource->setGetPreferredParametric([this](CWpColorManagementSurfaceFeedbackV1* r, uint32_t id) {
        LOG(Log::TRACE, "Get preferred for id {}", id);

        if (m_surface.expired()) {
            r->error(WP_COLOR_MANAGEMENT_SURFACE_FEEDBACK_V1_ERROR_INERT, "Surface is inert");
            return;
        }

        const auto preferred = preferredForSurfaces(m_surface->getPreferredImageDescription());

        const auto RESOURCE = PROTO::colorManagement->m_imageDescriptions.emplace_back(
            makeShared<CColorManagementImageDescription>(makeShared<CWpImageDescriptionV1>(r->client(), r->version(), id), true));

        if UNLIKELY (!RESOURCE->good()) {
            r->noMemory();
            PROTO::colorManagement->m_imageDescriptions.pop_back();
            return;
        }

        RESOURCE->m_self     = RESOURCE;
        RESOURCE->m_settings = preferred;

        if (RESOURCE->sendMaybeReady())
            m_queryDiffersFromNotification = RESOURCE->m_settings != m_currentPreferred;
    });

    m_listeners.destroy = m_surface->m_events.destroy.listen([this] {
        m_surface.reset();
        m_currentPreferred.reset();
    });
    m_listeners.enter   = m_surface->m_events.enter.listen([this](const auto& monitor) { onPreferredChanged(); });
    m_listeners.leave   = m_surface->m_events.leave.listen([this](const auto& monitor) { onPreferredChanged(); });
}

void CColorManagementFeedbackSurface::onPreferredChanged() {
    if (!m_surface)
        return;

    const auto preferred = preferredForSurfaces(m_surface->getPreferredImageDescription());
    // A query can observe a change before notification, even if the preference switches back by this point.
    if (m_currentPreferred == preferred && !m_queryDiffersFromNotification)
        return;

    const auto     newId = preferred->id();
    const uint32_t lo    = sc<uint32_t>(newId & 0xFFFFFFFF);
    const uint32_t hi    = sc<uint32_t>(newId >> 32);
    if (m_resource->version() > 1)
        m_resource->sendPreferredChanged2(hi, lo);
    else if (!hi)
        m_resource->sendPreferredChanged(lo);
    else
        return;

    m_currentPreferred             = preferred;
    m_queryDiffersFromNotification = false;
}

bool CColorManagementFeedbackSurface::good() {
    return m_resource->resource();
}

wl_client* CColorManagementFeedbackSurface::client() {
    return m_client;
}

CColorManagementIccCreator::CColorManagementIccCreator(SP<CWpImageDescriptionCreatorIccV1> resource) : m_resource(resource) {
    if UNLIKELY (!good())
        return;
    //
    m_client = m_resource->client();

    m_resource->setOnDestroy([this](CWpImageDescriptionCreatorIccV1* r) { PROTO::colorManagement->destroyResource(this); });

    m_resource->setCreate([this](CWpImageDescriptionCreatorIccV1* r, uint32_t id) {
        LOG(Log::TRACE, "Create image description from icc for id {}", id);

        // FIXME actually check completeness
        if (m_icc.fd < 0 || !m_icc.length) {
            r->error(WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_INCOMPLETE_SET, "Missing required settings");
            return;
        }

        const auto RESOURCE = PROTO::colorManagement->m_imageDescriptions.emplace_back(
            makeShared<CColorManagementImageDescription>(makeShared<CWpImageDescriptionV1>(r->client(), r->version(), id), false));

        if UNLIKELY (!RESOURCE->good()) {
            r->noMemory();
            PROTO::colorManagement->m_imageDescriptions.pop_back();
            return;
        }

        LOG(Log::ERR, "FIXME: Parse icc file {}({},{}) for id {}", m_icc.fd, m_icc.offset, m_icc.length, id);

        // FIXME actually check support
        if (m_icc.fd < 0 || !m_icc.length) {
            RESOURCE->resource()->sendFailed(WP_IMAGE_DESCRIPTION_V1_CAUSE_UNSUPPORTED, "unsupported");
            return;
        }

        RESOURCE->m_self     = RESOURCE;
        RESOURCE->m_settings = CImageDescription::from(m_settings);

        RESOURCE->sendMaybeReady();

        PROTO::colorManagement->destroyResource(this);
    });

    m_resource->setSetIccFile([this](CWpImageDescriptionCreatorIccV1* r, int fd, uint32_t offset, uint32_t length) {
        m_icc.fd     = fd;
        m_icc.offset = offset;
        m_icc.length = length;
    });
}

bool CColorManagementIccCreator::good() {
    return m_resource->resource();
}

wl_client* CColorManagementIccCreator::client() {
    return m_client;
}

CColorManagementParametricCreator::CColorManagementParametricCreator(SP<CWpImageDescriptionCreatorParamsV1> resource) : m_resource(resource) {
    if UNLIKELY (!good())
        return;
    //
    m_client = m_resource->client();

    m_resource->setOnDestroy([this](CWpImageDescriptionCreatorParamsV1* r) { PROTO::colorManagement->destroyResource(this); });

    m_resource->setCreate([this](CWpImageDescriptionCreatorParamsV1* r, uint32_t id) {
        LOG(Log::TRACE, "Create image description from params for id {}", id);

        if (!(m_valuesSet & (PC_TF | PC_TF_POWER)) || !(m_valuesSet & PC_PRIMARIES)) {
            r->error(WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_INCOMPLETE_SET, "Missing required settings");
            return;
        }

        const auto RESOURCE = PROTO::colorManagement->m_imageDescriptions.emplace_back(
            makeShared<CColorManagementImageDescription>(makeShared<CWpImageDescriptionV1>(r->client(), r->version(), id), false));

        if UNLIKELY (!RESOURCE->good()) {
            r->noMemory();
            PROTO::colorManagement->m_imageDescriptions.pop_back();
            return;
        }

        if ((m_valuesSet & PC_TF) && !(m_valuesSet & PC_LUMINANCES)) {
            m_settings.luminances = {
                .min       = m_settings.getTFMinLuminance(),
                .max       = m_settings.getTFMaxLuminance(),
                .reference = m_settings.getTFRefLuminance(),
            };
        }
        // "With transfer_function.st2084_pq the given 'max_lum' value is ignored, and 'max_lum' is taken as 'min_lum' + 10000 cd/m²."
        const uint64_t primaryMin = (m_valuesSet & PC_LUMINANCES) ? m_primaryMinWire : sc<uint64_t>(std::llround(m_settings.luminances.min * LUMINANCE_SCALE));
        m_settings.luminances.min = primaryMin / sc<double>(LUMINANCE_SCALE);
        uint64_t primaryMax       = sc<uint64_t>(m_settings.luminances.max) * LUMINANCE_SCALE;
        if (m_settings.transferFunction == CM_TRANSFER_FUNCTION_ST2084_PQ) {
            primaryMax                = primaryMin + sc<uint64_t>(HDR_MAX_LUMINANCE) * LUMINANCE_SCALE;
            m_settings.luminances.max = primaryMax / sc<double>(LUMINANCE_SCALE);
        }

        if (primaryMax <= primaryMin) {
            r->error(WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_INVALID_LUMINANCE, "Invalid primary luminance range");
            return;
        }

        const uint64_t masteringMin     = m_valuesSet & PC_MASTERING_LUMINANCES ? m_masteringMinWire : primaryMin;
        const uint64_t masteringMax     = m_valuesSet & PC_MASTERING_LUMINANCES ? m_settings.masteringLuminances.max * LUMINANCE_SCALE : primaryMax;
        const auto     outsideMastering = [&](uint32_t value) {
            const uint64_t wire = value * LUMINANCE_SCALE;
            return wire <= masteringMin || wire > masteringMax;
        };
        if (((m_valuesSet & PC_CLL) && (m_valuesSet & PC_FALL) && m_settings.maxFALL > m_settings.maxCLL) ||
            (r->version() == 1 && (((m_valuesSet & PC_CLL) && outsideMastering(m_settings.maxCLL)) || ((m_valuesSet & PC_FALL) && outsideMastering(m_settings.maxFALL))))) {
            r->error(WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_INVALID_LUMINANCE, "Content light levels are outside the permitted range");
            return;
        }

        RESOURCE->m_self = RESOURCE;
        if (!m_settings.hasRenderableLuminances()) {
            RESOURCE->resource()->sendFailed(WP_IMAGE_DESCRIPTION_V1_CAUSE_UNSUPPORTED, "Luminance range cannot be rendered");
            PROTO::colorManagement->destroyResource(this);
            return;
        }
        // Validate explicit primaries as sent; getPrimaries() would substitute named primaries for all-zero values.
        if (!m_whiteInsidePrimaries || !rgbToXYZFromPrimaries(m_settings.primariesNameSet ? m_settings.getPrimaries() : m_settings.primaries)) {
            RESOURCE->resource()->sendFailed(WP_IMAGE_DESCRIPTION_V1_CAUSE_UNSUPPORTED, "Primaries do not define an invertible color space");
            PROTO::colorManagement->destroyResource(this);
            return;
        }
        // The mastering display is a real display, unlike the primary volume which may use imaginary primaries.
        if ((m_valuesSet & PC_MASTERING_PRIMARIES) && (!m_physicalMasteringPoints || !isPhysicalDisplayChromaticities(m_settings.masteringPrimaries))) {
            RESOURCE->resource()->sendFailed(WP_IMAGE_DESCRIPTION_V1_CAUSE_UNSUPPORTED, "Mastering display primaries are not physical chromaticities");
            PROTO::colorManagement->destroyResource(this);
            return;
        }
        RESOURCE->m_settings = CImageDescription::from(m_settings);

        RESOURCE->sendMaybeReady();

        PROTO::colorManagement->destroyResource(this);
    });
    m_resource->setSetTfNamed([this](CWpImageDescriptionCreatorParamsV1* r, uint32_t tf) {
        LOG(Log::TRACE, "Set image description transfer function to {}", tf);
        if (m_valuesSet & (PC_TF | PC_TF_POWER)) {
            r->error(WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_ALREADY_SET, "Transfer function already set");
            return;
        }

        if ((r->version() == 1 && tf == WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_COMPOUND_POWER_2_4) ||
            (r->version() >= 2 && (tf == WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_SRGB || tf == WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_EXT_SRGB))) {
            r->error(WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_INVALID_TF, "Transfer function was not advertised for this version");
            return;
        }

        switch (tf) {
            case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_SRGB: break;
            case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST2084_PQ: break;
            case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_EXT_LINEAR: break;
            case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_GAMMA22: break;
            case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_GAMMA28: break;
            case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_HLG: break;
            case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_BT1886: break;
            case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST240: break;
            case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_LOG_100: break;
            case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_LOG_316: break;
            case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_XVYCC: break;
            case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_EXT_SRGB: break;
            case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST428: break;
            case WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_COMPOUND_POWER_2_4: break;
            default: r->error(WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_INVALID_TF, "Unsupported transfer function"); return;
        }

        m_settings.transferFunction = convertTransferFunction(sc<wpColorManagerV1TransferFunction>(tf));
        m_valuesSet |= PC_TF;
    });
    m_resource->setSetTfPower(
        [](CWpImageDescriptionCreatorParamsV1* r, uint32_t eexp) { r->error(WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_UNSUPPORTED_FEATURE, "TF power is not supported"); });
    m_resource->setSetPrimariesNamed([this](CWpImageDescriptionCreatorParamsV1* r, uint32_t primaries) {
        LOG(Log::TRACE, "Set image description primaries by name {}", primaries);
        if (m_valuesSet & PC_PRIMARIES) {
            r->error(WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_ALREADY_SET, "Primaries already set");
            return;
        }

        switch (primaries) {
            case WP_COLOR_MANAGER_V1_PRIMARIES_SRGB:
            case WP_COLOR_MANAGER_V1_PRIMARIES_BT2020:
            case WP_COLOR_MANAGER_V1_PRIMARIES_PAL_M:
            case WP_COLOR_MANAGER_V1_PRIMARIES_PAL:
            case WP_COLOR_MANAGER_V1_PRIMARIES_NTSC:
            case WP_COLOR_MANAGER_V1_PRIMARIES_GENERIC_FILM:
            case WP_COLOR_MANAGER_V1_PRIMARIES_CIE1931_XYZ:
            case WP_COLOR_MANAGER_V1_PRIMARIES_DCI_P3:
            case WP_COLOR_MANAGER_V1_PRIMARIES_DISPLAY_P3:
            case WP_COLOR_MANAGER_V1_PRIMARIES_ADOBE_RGB: break;
            default: r->error(WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_INVALID_PRIMARIES_NAMED, "Unsupported primaries"); return;
        }

        m_settings.primariesNameSet = true;
        m_settings.primariesNamed   = convertPrimaries(sc<wpColorManagerV1Primaries>(primaries));
        m_settings.primaries        = getPrimaries(m_settings.primariesNamed);
        m_valuesSet |= PC_PRIMARIES;
    });
    m_resource->setSetPrimaries(
        [this](CWpImageDescriptionCreatorParamsV1* r, int32_t r_x, int32_t r_y, int32_t g_x, int32_t g_y, int32_t b_x, int32_t b_y, int32_t w_x, int32_t w_y) {
            LOG(Log::TRACE, "Set image description primaries by values r:{},{} g:{},{} b:{},{} w:{},{}", r_x, r_y, g_x, g_y, b_x, b_y, w_x, w_y);
            if (m_valuesSet & PC_PRIMARIES) {
                r->error(WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_ALREADY_SET, "Primaries already set");
                return;
            }
            m_whiteInsidePrimaries      = whiteInsidePrimaries({r_x, r_y}, {g_x, g_y}, {b_x, b_y}, {w_x, w_y});
            m_settings.primariesNameSet = false;
            m_settings.primaries        = SPCPRimaries{.red   = {.x = r_x / PRIMARIES_SCALE, .y = r_y / PRIMARIES_SCALE},
                                                       .green = {.x = g_x / PRIMARIES_SCALE, .y = g_y / PRIMARIES_SCALE},
                                                       .blue  = {.x = b_x / PRIMARIES_SCALE, .y = b_y / PRIMARIES_SCALE},
                                                       .white = {.x = w_x / PRIMARIES_SCALE, .y = w_y / PRIMARIES_SCALE}};
            m_valuesSet |= PC_PRIMARIES;
        });
    m_resource->setSetLuminances([this](CWpImageDescriptionCreatorParamsV1* r, uint32_t min_lum, uint32_t max_lum, uint32_t reference_lum) {
        const double min = min_lum / sc<double>(LUMINANCE_SCALE);
        LOG(Log::TRACE, "Set image description luminances to {} - {} ({})", min, max_lum, reference_lum);
        if (m_valuesSet & PC_LUMINANCES) {
            r->error(WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_ALREADY_SET, "Luminances already set");
            return;
        }
        if (reference_lum * LUMINANCE_SCALE <= min_lum ||
            ((m_valuesSet & PC_TF) && m_settings.transferFunction != CM_TRANSFER_FUNCTION_ST2084_PQ && max_lum * LUMINANCE_SCALE <= min_lum)) {
            r->error(WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_INVALID_LUMINANCE, "Invalid luminances");
            return;
        }
        m_primaryMinWire      = min_lum;
        m_settings.luminances = SImageDescription::SPCLuminances{.min = min, .max = sc<double>(max_lum), .reference = reference_lum};
        m_valuesSet |= PC_LUMINANCES;
    });
    m_resource->setSetMasteringDisplayPrimaries(
        [this](CWpImageDescriptionCreatorParamsV1* r, int32_t r_x, int32_t r_y, int32_t g_x, int32_t g_y, int32_t b_x, int32_t b_y, int32_t w_x, int32_t w_y) {
            LOG(Log::TRACE, "Set image description mastering primaries by values r:{},{} g:{},{} b:{},{} w:{},{}", r_x, r_y, g_x, g_y, b_x, b_y, w_x, w_y);
            if (m_valuesSet & PC_MASTERING_PRIMARIES) {
                r->error(WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_ALREADY_SET, "Mastering primaries already set");
                return;
            }

            m_physicalMasteringPoints = physicalWirePoint(r_x, r_y) && physicalWirePoint(g_x, g_y) && physicalWirePoint(b_x, b_y) && physicalWirePoint(w_x, w_y) &&
                whiteInsidePrimaries({r_x, r_y}, {g_x, g_y}, {b_x, b_y}, {w_x, w_y});
            m_settings.masteringPrimaries = SPCPRimaries{.red   = {.x = r_x / PRIMARIES_SCALE, .y = r_y / PRIMARIES_SCALE},
                                                         .green = {.x = g_x / PRIMARIES_SCALE, .y = g_y / PRIMARIES_SCALE},
                                                         .blue  = {.x = b_x / PRIMARIES_SCALE, .y = b_y / PRIMARIES_SCALE},
                                                         .white = {.x = w_x / PRIMARIES_SCALE, .y = w_y / PRIMARIES_SCALE}};
            m_valuesSet |= PC_MASTERING_PRIMARIES;

            // FIXME:
            // If a compositor additionally supports target color volume exceeding the primary color volume, it must advertise wp_color_manager_v1.feature.extended_target_volume.
            // If a client uses target color volume exceeding the primary color volume and the compositor does not support it, the result is implementation defined.
            // Compositors are recommended to detect this case and fail the image description gracefully, but it may as well result in color artifacts.
        });
    m_resource->setSetMasteringLuminance([this](CWpImageDescriptionCreatorParamsV1* r, uint32_t min_lum, uint32_t max_lum) {
        const double min = min_lum / sc<double>(LUMINANCE_SCALE);
        LOG(Log::TRACE, "Set image description mastering luminances to {} - {}", min, max_lum);
        if (m_valuesSet & PC_MASTERING_LUMINANCES) {
            r->error(WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_ALREADY_SET, "Mastering luminances already set");
            return;
        }
        if (max_lum * LUMINANCE_SCALE <= min_lum) {
            r->error(WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_INVALID_LUMINANCE, "Invalid luminances");
            return;
        }

        m_masteringMinWire             = min_lum;
        m_settings.masteringLuminances = SImageDescription::SPCMasteringLuminances{.min = min, .max = max_lum};
        m_valuesSet |= PC_MASTERING_LUMINANCES;
    });
    m_resource->setSetMaxCll([this](CWpImageDescriptionCreatorParamsV1* r, uint32_t max_cll) {
        LOG(Log::TRACE, "Set image description max content light level to {}", max_cll);
        if (m_valuesSet & PC_CLL) {
            r->error(WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_ALREADY_SET, "Max CLL already set");
            return;
        }
        m_settings.maxCLL = max_cll;
        m_valuesSet |= PC_CLL;
    });
    m_resource->setSetMaxFall([this](CWpImageDescriptionCreatorParamsV1* r, uint32_t max_fall) {
        LOG(Log::TRACE, "Set image description max frame-average light level to {}", max_fall);
        if (m_valuesSet & PC_FALL) {
            r->error(WP_IMAGE_DESCRIPTION_CREATOR_PARAMS_V1_ERROR_ALREADY_SET, "Max FALL already set");
            return;
        }
        m_settings.maxFALL = max_fall;
        m_valuesSet |= PC_FALL;
    });
}

bool CColorManagementParametricCreator::good() {
    return m_resource->resource();
}

wl_client* CColorManagementParametricCreator::client() {
    return m_client;
}

CColorManagementImageDescription::CColorManagementImageDescription(SP<CWpImageDescriptionV1> resource, bool allowGetInformation) :
    m_resource(resource), m_allowGetInformation(allowGetInformation) {
    if UNLIKELY (!good())
        return;

    m_client = m_resource->client();
    m_resource->setData(this);

    m_resource->setDestroy([this](CWpImageDescriptionV1* r) { PROTO::colorManagement->destroyResource(this); });
    m_resource->setOnDestroy([this](CWpImageDescriptionV1* r) { PROTO::colorManagement->destroyResource(this); });

    m_resource->setGetInformation([this](CWpImageDescriptionV1* r, uint32_t id) {
        LOG(Log::TRACE, "Get image information for image={}, id={}", (uintptr_t)r, id);
        if (!m_ready) {
            r->error(WP_IMAGE_DESCRIPTION_V1_ERROR_NOT_READY, "Image description is not ready");
            return;
        }
        if (!m_allowGetInformation) {
            r->error(WP_IMAGE_DESCRIPTION_V1_ERROR_NO_INFORMATION, "Image descriptions doesn't allow get_information request");
            return;
        }

        auto RESOURCE = makeShared<CColorManagementImageDescriptionInfo>(makeShared<CWpImageDescriptionInfoV1>(r->client(), r->version(), id), m_settings->value());

        if UNLIKELY (!RESOURCE->good())
            r->noMemory();

        // CColorManagementImageDescriptionInfo should send everything in the constructor and be ready for destroying at this point
        RESOURCE.reset();
    });
}

SP<CColorManagementImageDescription> CColorManagementImageDescription::fromReference(wl_resource* res) {
    auto data = sc<CColorManagementImageDescription*>(sc<CWpImageDescriptionV1*>(wl_resource_get_user_data(res))->data());
    return data ? data->m_self.lock() : nullptr;
}

bool CColorManagementImageDescription::good() {
    return m_resource->resource();
}

wl_client* CColorManagementImageDescription::client() {
    return m_client;
}

SP<CWpImageDescriptionV1> CColorManagementImageDescription::resource() {
    return m_resource;
}

bool CColorManagementImageDescription::ready() const {
    return m_ready;
}

bool CColorManagementImageDescription::sendMaybeReady() {
    if (!m_settings)
        return false;

    const uint32_t lo = sc<uint32_t>(m_settings->id() & 0xFFFFFFFF);
    const uint32_t hi = sc<uint32_t>(m_settings->id() >> 32);

    if (m_resource->version() > 1)
        m_resource->sendReady2(hi, lo);
    else if (!hi)
        m_resource->sendReady(lo);
    else {
        m_resource->sendFailed(WP_IMAGE_DESCRIPTION_V1_CAUSE_LOW_VERSION, "id is too large");
        return false;
    }

    m_ready = true;
    return true;
}

CColorManagementImageDescriptionInfo::CColorManagementImageDescriptionInfo(SP<CWpImageDescriptionInfoV1> resource, const SImageDescription& settings_) :
    m_resource(resource), m_settings(settings_) {
    if UNLIKELY (!good())
        return;

    m_client = m_resource->client();

    const auto toProto = [](double value) { return sc<int32_t>(std::round(value * PRIMARIES_SCALE)); };

    if (m_settings.icc.present) {
        Hyprutils::OS::CFileDescriptor writable, readonly;
        if (m_settings.rawICC.empty() || !allocateSHMFilePair(m_settings.rawICC.size(), writable, readonly)) {
            m_resource->noMemory();
            return;
        }
        size_t offset = 0;
        while (offset < m_settings.rawICC.size()) {
            const auto written = pwrite(writable.get(), m_settings.rawICC.data() + offset, m_settings.rawICC.size() - offset, offset);
            if (written < 0 && errno == EINTR)
                continue;
            if (written <= 0) {
                m_resource->noMemory();
                return;
            }
            offset += written;
        }
        m_resource->sendIccFile(readonly.get(), m_settings.rawICC.size());
        m_resource->sendDone();
        return;
    }

    // send preferred client paramateres
    m_resource->sendPrimaries(toProto(m_settings.primaries.red.x), toProto(m_settings.primaries.red.y), toProto(m_settings.primaries.green.x),
                              toProto(m_settings.primaries.green.y), toProto(m_settings.primaries.blue.x), toProto(m_settings.primaries.blue.y),
                              toProto(m_settings.primaries.white.x), toProto(m_settings.primaries.white.y));

    if (m_settings.primariesNameSet)
        m_resource->sendPrimariesNamed(m_settings.primariesNamed);

    m_resource->sendTfNamed(convertTransferFunction(m_settings.transferFunction, m_resource->version() == 1));

    if (m_settings.transferFunctionPower != 1.0f)
        m_resource->sendTfPower(std::round(m_settings.transferFunctionPower * 10000));

    m_resource->sendLuminances(NColorManagement::encodeMinimumLuminance(m_settings.luminances.min), std::round(m_settings.luminances.max), m_settings.luminances.reference);

    const auto& targetPrimaries = (                                                                                               //
                                      m_settings.masteringPrimaries.red.x != 0 || m_settings.masteringPrimaries.red.y != 0 ||     //
                                      m_settings.masteringPrimaries.green.x != 0 || m_settings.masteringPrimaries.green.y != 0 || //
                                      m_settings.masteringPrimaries.blue.x != 0 || m_settings.masteringPrimaries.blue.y != 0) ?
        m_settings.masteringPrimaries :
        m_settings.primaries;
    // clang-format off
    m_resource->sendTargetPrimaries(                                        //
        toProto(targetPrimaries.red.x), toProto(targetPrimaries.red.y),     //
        toProto(targetPrimaries.green.x), toProto(targetPrimaries.green.y), //
        toProto(targetPrimaries.blue.x), toProto(targetPrimaries.blue.y),   //
        toProto(targetPrimaries.white.x), toProto(targetPrimaries.white.y));
    // clang-format on
    if (m_settings.masteringLuminances.max > 0)
        m_resource->sendTargetLuminance(NColorManagement::encodeMinimumLuminance(m_settings.masteringLuminances.min), m_settings.masteringLuminances.max);
    else
        m_resource->sendTargetLuminance(NColorManagement::encodeMinimumLuminance(m_settings.luminances.min), std::round(m_settings.luminances.max));

    if (m_settings.maxCLL > 0)
        m_resource->sendTargetMaxCll(m_settings.maxCLL);
    if (m_settings.maxFALL > 0)
        m_resource->sendTargetMaxFall(m_settings.maxFALL);

    m_resource->sendDone();
}

bool CColorManagementImageDescriptionInfo::good() {
    return m_resource->resource();
}

wl_client* CColorManagementImageDescriptionInfo::client() {
    return m_client;
}

CColorManagementProtocol::CColorManagementProtocol(const wl_interface* iface, const int& ver, const std::string& name, bool debug) :
    IWaylandProtocol(iface, ver, name), m_debug(debug) {
    // Preferred descriptions also depend on the window's monitor, the monitor set and quirks:prefer_hdr.
    m_listeners.configReloaded = Event::bus()->m_events.config.reloaded.listen([this] { onImagePreferredChanged(); });
    m_listeners.monitorRemoved = Event::bus()->m_events.monitor.removed.listen([this](PHLMONITOR) { onImagePreferredChanged(); });
    // Window monitors are updated after these events, so the check runs once the move is complete.
    m_listeners.workspaceMoved = Event::bus()->m_events.workspace.moveToMonitor.listen([this](PHLWORKSPACE, PHLMONITOR) { schedulePreferredCheck(); });
    m_listeners.windowMoved    = Event::bus()->m_events.window.moveToWorkspace.listen([this](PHLWINDOW, PHLWORKSPACE) { schedulePreferredCheck(); });
}

void CColorManagementProtocol::schedulePreferredCheck() {
    if (m_preferredCheckScheduled)
        return;

    m_preferredCheckScheduled = true;
    g_pEventLoopManager->doLater([] {
        if (!PROTO::colorManagement)
            return;

        PROTO::colorManagement->m_preferredCheckScheduled = false;
        PROTO::colorManagement->onImagePreferredChanged();
    });
}

void CColorManagementProtocol::bindManager(wl_client* client, void* data, uint32_t ver, uint32_t id) {
    const auto RESOURCE = m_managers.emplace_back(makeShared<CColorManager>(makeShared<CWpColorManagerV1>(client, ver, id)));

    if UNLIKELY (!RESOURCE->good()) {
        wl_client_post_no_memory(client);
        m_managers.pop_back();
        return;
    }

    LOG(Log::TRACE, "New WP_color_manager at {:x}", (uintptr_t)RESOURCE.get());
}

void CColorManagementProtocol::onImagePreferredChanged() {
    recheckFeedbacks();
}

void CColorManagementProtocol::recheckFeedbacks() {
    for (auto const& feedback : m_feedbackSurfaces)
        feedback->onPreferredChanged();
}

void CColorManagementProtocol::onMonitorImageDescriptionChanged(PHLMONITORREF monitor) {
    std::vector<SP<CWLOutputResource>> changedOutputs;
    for (const auto& output : m_outputs) {
        if (output->inert() || output->m_monitor != monitor)
            continue;
        output->m_resource->sendImageDescriptionChanged();
        // wl_output.done can only be sent while the client still holds its wl_output object.
        const auto resource = output->m_output.lock();
        if (resource && std::ranges::find(changedOutputs, resource) == changedOutputs.end())
            changedOutputs.push_back(resource);
    }
    for (const auto& output : changedOutputs)
        if (output->getResource()->version() >= 2)
            output->getResource()->sendDone();

    recheckFeedbacks();
}

bool CColorManagementProtocol::isClientCMAware(wl_client* client) {
    return std::ranges::any_of(m_managers, [client](const auto& m) { return m->client() == client; });
}

void CColorManagementProtocol::destroyResource(CColorManager* resource) {
    std::erase_if(m_managers, [&](const auto& other) { return other.get() == resource; });
}

void CColorManagementProtocol::destroyResource(CColorManagementOutput* resource) {
    std::erase_if(m_outputs, [&](const auto& other) { return other.get() == resource; });
}

void CColorManagementProtocol::destroyResource(CColorManagementSurface* resource) {
    std::erase_if(m_surfaces, [&](const auto& other) { return other.get() == resource; });
}

void CColorManagementProtocol::destroyResource(CColorManagementFeedbackSurface* resource) {
    std::erase_if(m_feedbackSurfaces, [&](const auto& other) { return other.get() == resource; });
}

void CColorManagementProtocol::destroyResource(CColorManagementIccCreator* resource) {
    std::erase_if(m_iccCreators, [&](const auto& other) { return other.get() == resource; });
}

void CColorManagementProtocol::destroyResource(CColorManagementParametricCreator* resource) {
    std::erase_if(m_parametricCreators, [&](const auto& other) { return other.get() == resource; });
}

void CColorManagementProtocol::destroyResource(CColorManagementImageDescription* resource) {
    std::erase_if(m_imageDescriptions, [&](const auto& other) { return other.get() == resource; });
}
