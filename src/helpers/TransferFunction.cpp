#include "TransferFunction.hpp"
#include "../config/ConfigValue.hpp"
#include "../config/lua/types/LuaConfigString.hpp"
#include <string>
#include <unordered_map>

using namespace NTransferFunction;

static std::unordered_map<std::string, eTF> const table = {{"auto", TF_AUTO}, {"srgb", TF_SRGB}, {"gamma22", TF_GAMMA22}};

std::optional<eTF>                                NTransferFunction::parse(const std::string& tfName) {
    auto it = table.find(tfName);
    if (it == table.end())
        return std::nullopt;
    return it->second;
}

eTF NTransferFunction::fromString(const std::string tfName) {
    return parse(tfName).value_or(TF_GAMMA22);
}

// auto is only for monitor rules, to follow this option
static eTF fromGlobalString(const std::string& tfName) {
    return fromString(tfName) == TF_SRGB ? TF_SRGB : TF_GAMMA22;
}

eTF NTransferFunction::fromConfig() {
    static auto PSDREOTF         = CConfigValue<Config::STRING>("render:cm_sdr_eotf");
    static auto parsedGeneration = Config::Lua::CLuaConfigString::generation();
    static auto sdrEOTF          = fromGlobalString(*PSDREOTF);
    const auto  generation       = Config::Lua::CLuaConfigString::generation();
    if (generation != parsedGeneration) {
        sdrEOTF          = fromGlobalString(*PSDREOTF);
        parsedGeneration = generation;
    }

    return sdrEOTF;
}
