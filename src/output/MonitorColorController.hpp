#pragma once

#include "../desktop/DesktopTypes.hpp"
#include "../helpers/cm/ColorManagement.hpp"
#include "../helpers/cm/OutputEncoding.hpp"

namespace Monitor {
    class CMonitor;

    // Drives the output's encoding, HDR metadata, wide color gamut, content type and CTM from the presented fullscreen window.
    class CMonitorColorController {
      public:
        // Whether the staged HDR metadata describes a surface instead of the output, and the window that surface belongs to.
        struct SHDRMetadataSource {
            bool         fromSurface = false;
            PHLWINDOWREF window;
        };

        explicit CMonitorColorController(CMonitor* monitor);

        // has to run before the damage gate and direct scanout checks, and again after leaving a direct scanout
        void apply();

        // makes the next apply() recalculate the fullscreen settings
        void invalidate();

        // drops the fullscreen CTM decision after the output's CTM was replaced, and invalidates
        void resetCTM();

        // the monitor's CTM changed and has to be applied on the next apply()
        void markCTMDirty();
        // the staged state already accounts for the monitor's CTM
        void markCTMStaged();
        bool ctmDirty() const;

        // the drm CTM performs the CM, shaders skip it
        bool noShaderCM() const;
        // source description the staged fullscreen CTM converts from
        const NColorManagement::PImageDescription&    fullscreenCTMSource() const;
        const NColorManagement::SFullscreenCTMInputs& fullscreenCTMInputs() const;

        const SHDRMetadataSource&                     hdrMetadataSource() const;
        void                                          setHDRMetadataSource(const SHDRMetadataSource& source);

      private:
        CMonitor*                              m_monitor = nullptr;

        PHLWINDOWREF                           m_previousFSWindow;
        NColorManagement::SFullscreenCTMInputs m_fullscreenCTMInputs;
        NColorManagement::PImageDescription    m_fullscreenCTMSource;
        SHDRMetadataSource                     m_hdrMetadataSource;
        bool                                   m_needsHDRupdate = false;
        bool                                   m_ctmUpdated     = false;
        bool                                   m_noShaderCTM    = false; // sets drm CTM, restore needed
        bool                                   m_noShaderCM     = false;
    };
}
