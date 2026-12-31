// SPDX-FileCopyrightText: 2026 Holtackers
// SPDX-License-Identifier: AGPL-3.0-only

// Projects saved under the plugin's former name. The files in legacy/ are states saved by the last version
// released as LustreOpto (one untouched, the others with random settings); every one must load whole. The codes
// and IDs are what hosts find the plugin by, so they are written out here: docs/BRAND_MIGRATION.md.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "PluginProcessor.h"

#include <string>

TEST_CASE("States saved by LustreOpto load whole", "[state][legacy]")
{
    const auto files = juce::File(EBURKLANGOPTO_LEGACY_STATES).findChildFiles(juce::File::findFiles, false, "*.xml");
    REQUIRE(files.size() == 5);

    for (const auto& file : files)
    {
        INFO(file.getFileName());
        const auto saved = juce::parseXML(file);
        REQUIRE(saved != nullptr);
        juce::MemoryBlock data;
        juce::AudioProcessor::copyXmlToBinary(*saved, data);

        EburklangOptoAudioProcessor processor;
        REQUIRE(processor.restoreState(data.getData(), static_cast<int>(data.getSize())));

        int parameters = 0;
        for (const auto* child : saved->getChildWithTagNameIterator("PARAM"))
        {
            const auto id = child->getStringAttribute("id");
            INFO(id);
            const auto* value = processor.getValueTreeState().getRawParameterValue(id);
            REQUIRE(value != nullptr);
            CHECK_THAT(value->load(), Catch::Matchers::WithinAbs(child->getDoubleAttribute("value"), 1e-3));
            ++parameters;
        }
        CHECK(parameters == processor.getParameters().size());

        // Saved again it has the same root tag, so the older version can read it too.
        juce::MemoryBlock again;
        processor.getStateInformation(again);
        const auto xml = juce::AudioProcessor::getXmlFromBinary(again.getData(), static_cast<int>(again.getSize()));
        REQUIRE(xml != nullptr);
        CHECK(xml->getTagName() == saved->getTagName());
    }
}

TEST_CASE("Hosts still find the plugin by its codes and IDs", "[legacy]")
{
    CHECK(JucePlugin_ManufacturerCode == 0x486c746b); // Hltk
    CHECK(JucePlugin_PluginCode == 0x4c6f7074);       // Lopt
    CHECK(std::string(JUCE_STRINGIFY(JucePlugin_CFBundleIdentifier)) == "com.holtackers.lustreopto");
}
