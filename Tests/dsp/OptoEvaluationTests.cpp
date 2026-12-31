// SPDX-FileCopyrightText: 2026 Holtackers
// SPDX-License-Identifier: AGPL-3.0-only

// The evaluation of FIX./2A against recordings (tools/fit/OptoReleaseScore.h; docs/VALIDATION.md): the
// frozen evaluation must not adjust anything, and a group without observations must not look like a
// perfect one.
//
// This file includes OptoReleaseScore.h only. That header holds everything the frozen evaluation runs
// and nothing that searches; if it ever needed OptoReleaseFit.h, the test below would not compile.

#include "fit/OptoReleaseScore.h"

#ifdef EBURKLANGOPTO_OPTO_SEARCH
    #error "the frozen evaluation must not include the search"
#endif

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <cmath>
#include <fstream>
#include <numbers>
#include <sstream>

using Catch::Matchers::WithinAbs;

namespace
{
/** A recording whose "hardware" does nothing but turn everything down by gainDb. */
struct Synthetic
{
    explicit Synthetic(double gainDb)
    {
        constexpr std::size_t samples = 48000 * 4;
        x.resize(3 * samples);
        y.resize(3 * samples);
        z = {0.0f, 0.0f, 0.0f, 1.0f, 5.0f, 0.0f}; // no compression twice, then Peak Reduction 5

        for (std::size_t r = 0; r < 3; ++r)
            for (std::size_t n = 0; n < samples; ++n)
            {
                const double level = (n / 24000) % 2 == 0 ? 0.3 : 0.01; // drops of 30 dB
                const double v = level * std::sin(2.0 * std::numbers::pi * 440.0 * static_cast<double>(n) / 48000.0);
                x[r * samples + n] = static_cast<float>(v);
                y[r * samples + n] = static_cast<float>(r < 2 ? v : v * std::pow(10.0, gainDb / 20.0));
            }

        recordings = optofit::load(x.data(), y.data(), z.data(), 3, samples, 0.0, 4.0, false);
    }

    std::vector<float> x, y, z;
    std::vector<optofit::Recording> recordings;
};

double rmsOf(const std::vector<optofit::FrameError>& errors)
{
    std::vector<double> e;
    for (const auto& f : errors)
        e.push_back(f.error);
    return *optofit::summarise(e).rms;
}
} // namespace

TEST_CASE("Frozen evaluation: a wrong manifest stays wrong", "[evaluation]")
{
    // A threshold far above the signal gives no GR, so against a unit that takes off 6 dB everywhere
    // the error is 6 dB. Any matching would find a lower threshold and reduce it.
    const Synthetic unit(-6.0);
    REQUIRE(unit.recordings.size() == 1);
    optofit::Manifest manifest;
    for (int i = optofit::Values::thresholds; i < optofit::Values::count; ++i)
        manifest.values.v[static_cast<std::size_t>(i)] = 100.0;

    const auto before = manifest.values.v;
    const auto errors = optofit::evaluateFrozen(unit.recordings, manifest);
    CHECK(errors.size() > 250);
    CHECK_THAT(rmsOf(errors), WithinAbs(6.0, 0.01));
    CHECK(manifest.values.v == before);

    // The same a second time: no state is carried over.
    CHECK_THAT(rmsOf(optofit::evaluateFrozen(unit.recordings, manifest)), WithinAbs(rmsOf(errors), 0.0));
}

TEST_CASE("Frozen evaluation: the manifest's gain is used, not the recordings'", "[evaluation]")
{
    const Synthetic unit(0.0);
    const optofit::References known{0.25, 0.25}; // -6.02 dB, where the recordings say 0 dB
    optofit::References measured{};
    const auto all = optofit::load(unit.x.data(), unit.y.data(), unit.z.data(), 3, 48000 * 4, 0.0, 4.0, false,
                                   &known, &measured);
    CHECK_THAT(measured[0], WithinAbs(1.0, 1e-6));
    CHECK_THAT(all.front().reference, WithinAbs(0.25, 0.0));
}

TEST_CASE("Frozen evaluation: a manifest survives writing and reading", "[evaluation]")
{
    optofit::Manifest m;
    m.notes["method"] = "a = b, and more";
    m.values.v[3] = 1.0 / 3.0;
    m.references = {0.1, 0.7};
    std::stringstream text;
    m.write(text);
    const auto back = optofit::Manifest::read(text);
    CHECK(back.values.v == m.values.v);
    CHECK(back.references == m.references);
    CHECK(back.notes == m.notes);
    CHECK_FALSE(back.isShippedCell());

    // Damaged ones are refused, not filled in with defaults.
    const auto damaged = [&](const std::string& from, const std::string& to)
    {
        auto s = text.str();
        const auto at = s.find(from);
        REQUIRE(at != std::string::npos);
        s.replace(at, from.size(), to);
        std::stringstream in(s);
        CHECK_THROWS(optofit::Manifest::read(in));
    };
    damaged("bound = ", "bond = ");
    damaged("loopGain = ", "loopGain = x");
    damaged("reference.limit", "knee.limit");
}

TEST_CASE("Frozen evaluation: the manifest in the repository is of the shipped cell", "[evaluation]")
{
    // Refitting the cell without freezing again would leave the published results of another model.
    std::ifstream file(EBURKLANGOPTO_FROZEN_MANIFEST);
    REQUIRE(file);
    CHECK(optofit::Manifest::read(file).isShippedCell());
}

TEST_CASE("Scores: a group without observations is not a perfect one", "[evaluation]")
{
    const optofit::Score empty;
    CHECK_FALSE(empty.all.root().has_value());
    CHECK_FALSE(empty.dropsBias.mean().has_value());
    CHECK(std::isinf(empty.loss()));
    CHECK(optofit::text(empty.recovery.root()) == "N/A (0 observations)");
    CHECK(optofit::text(optofit::Mean{0.0, 5}.root()) == "0.0000 dB"); // five exact ones are
    CHECK(optofit::summarise({}).count == 0);
    CHECK_FALSE(optofit::summarise({}).rms.has_value());
    CHECK_FALSE(optofit::interval({}).has_value());

    // Partly filled: the loss is that of the groups there are, and adding nothing changes nothing.
    optofit::Score some;
    some.all.add(9.0);
    some.drops.add(16.0);
    CHECK_THAT(some.loss(), WithinAbs(5.0, 1e-12));
    some.add(empty);
    CHECK_THAT(some.loss(), WithinAbs(5.0, 1e-12));
    CHECK_FALSE(some.recovery.root().has_value());
}

TEST_CASE("Scores: the summary's figures", "[evaluation]")
{
    // -1 ... -99 and +100, by hand.
    std::vector<double> errors;
    for (int i = 1; i <= 99; ++i)
        errors.push_back(-i);
    errors.push_back(100.0);
    const auto s = optofit::summarise(errors);
    CHECK(s.count == 100);
    CHECK_THAT(*s.rms, WithinAbs(std::sqrt(3383.5), 1e-9));
    CHECK_THAT(*s.mean, WithinAbs(-48.5, 1e-9));
    CHECK_THAT(*s.median, WithinAbs(50.0, 0.0));
    CHECK_THAT(*s.p95, WithinAbs(95.0, 0.0));
    CHECK_THAT(*s.worst, WithinAbs(100.0, 0.0));
}
