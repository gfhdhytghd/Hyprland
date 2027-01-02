#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace NTransferFunction {
    enum eTF : uint8_t {
        TF_AUTO    = 0,
        TF_SRGB    = 1,
        TF_GAMMA22 = 2,
    };

    eTF                fromString(const std::string tfName);
    std::optional<eTF> parse(const std::string& tfName);

    eTF                fromConfig();
}
