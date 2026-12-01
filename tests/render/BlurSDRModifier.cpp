#include <render/gl/blur/Kawase.hpp>

#include <gtest/gtest.h>

using namespace Render::GL;

TEST(BlurSDRModifier, UsesIdentityOnSDROutput) {
    const auto modifiers = effectiveBlurSDRModifiers(0.5F, 2.F, false);
    EXPECT_FLOAT_EQ(modifiers.saturation, 1.F);
    EXPECT_FLOAT_EQ(modifiers.brightness, 1.F);
}

TEST(BlurSDRModifier, HandlesNonPositiveHDRModifiersIndependently) {
    const auto zeroSaturation = effectiveBlurSDRModifiers(0.F, 2.F, true);
    EXPECT_FLOAT_EQ(zeroSaturation.saturation, 1.F);
    EXPECT_FLOAT_EQ(zeroSaturation.brightness, 2.F);

    const auto negativeBrightness = effectiveBlurSDRModifiers(0.5F, -1.F, true);
    EXPECT_FLOAT_EQ(negativeBrightness.saturation, 0.5F);
    EXPECT_FLOAT_EQ(negativeBrightness.brightness, 1.F);

    const auto nonPositive = effectiveBlurSDRModifiers(-1.F, 0.F, true);
    EXPECT_FLOAT_EQ(nonPositive.saturation, 1.F);
    EXPECT_FLOAT_EQ(nonPositive.brightness, 1.F);
}

TEST(BlurSDRModifier, ClampsSmallHDRModifiersIndependently) {
    const auto lowSaturation = effectiveBlurSDRModifiers(0.0005F, 2.F, true);
    EXPECT_FLOAT_EQ(lowSaturation.saturation, 0.001F);
    EXPECT_FLOAT_EQ(lowSaturation.brightness, 2.F);

    const auto lowBrightness = effectiveBlurSDRModifiers(0.5F, 0.0005F, true);
    EXPECT_FLOAT_EQ(lowBrightness.saturation, 0.5F);
    EXPECT_FLOAT_EQ(lowBrightness.brightness, 0.001F);
}
