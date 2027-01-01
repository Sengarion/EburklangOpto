// SPDX-FileCopyrightText: 2026 Holtackers
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

#include "dsp/AnalysisRings.h"

#include <juce_dsp/juce_dsp.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <functional>
#include <memory>
#include <vector>

class EburklangOptoAudioProcessor;

namespace eburklangopto::ui
{
/** Harmonics: live spectra of the clean signal (grey: a clean, linear twin of the circuit) and of
    what the circuit adds to it (amber: the circuit's output minus that twin), both at the
    circuit's output, before Mix, Output Trim and Level Match (EburklangOptoAudioProcessor's
    analysis). On a stereo track both are the mid signal, (L+R)/2, and the legend says so: what the
    two channels have in opposite polarity cancels out. Only what changes the drive moves them: Drive, Gain, the gain reduction, Heat.
    Ported from Eburklang TX's Harmonics drawer.

    Level: 0 dB = a full-scale sine. Each point is the power in a 1/12-octave band around it
    (divided by the Hann window's noise bandwidth, so a sine reads its own level); where the band
    is narrower than an FFT bin, the bin power is interpolated instead. */
class HarmonicsView final : public juce::Component, private juce::Timer
{
public:
    explicit HarmonicsView(EburklangOptoAudioProcessor& owner);

    void paint(juce::Graphics& g) override;
    void resized() override { grid = {}; }
    void setRunning(bool running);

    /** Fills the curves from the ring as it is now (no smoothing); for snapshots and tests. */
    void updateNow();

    /** Which signal the curves show, for the legend; empty on a mono track. */
    juce::String signalName() const;

    static constexpr int numPoints = 320;
    static constexpr float minDb = -100.0f, maxDb = 6.0f;

    /** The curves (dB per point, 20 Hz...20 kHz, log-spaced). */
    const std::array<float, numPoints>& getCleanDb() const noexcept { return cleanDb; }
    const std::array<float, numPoints>& getAddedDb() const noexcept { return addedDb; }
    static double pointHz(int index) noexcept;

private:
    void timerCallback() override;
    void analyse(bool smooth);
    void prepareFft(double sampleRate);
    juce::Rectangle<float> plotArea() const;
    float xFor(double hz) const;
    float yFor(float db) const;

    EburklangOptoAudioProcessor& processor;
    double rate = 0.0;
    int size = 0;
    std::unique_ptr<juce::dsp::FFT> fft;
    std::vector<float> window, clean, added, fftData, cleanPower, addedPower;
    /** Running sums of the bin powers (double: a band is the difference of two sums, and in
        float the quiet bands above loud ones were lost to rounding). */
    std::vector<double> cleanSum, addedSum;
    std::array<float, numPoints> cleanDb{}, addedDb{};
    juce::Image grid; ///< background, legends and grid, drawn once per size
};

/** Gain Reduction: the last 10 seconds of gain reduction (from the top, amber; per channel in
    Dual Mono and Mid/Side) over the input's peak level (from the bottom, grey), scrolling. The GR
    scale grows to 12, 24 or 48 dB when the window holds more. */
class GainReductionView final : public juce::Component, private juce::Timer
{
public:
    explicit GainReductionView(EburklangOptoAudioProcessor& owner);

    void paint(juce::Graphics& g) override;
    void resized() override { grid = {}; }
    void setRunning(bool running);
    void updateNow();

    static constexpr double windowSeconds = 10.0;
    static constexpr float inputFloorDb = -60.0f;

    /** The GR scale's full height in dB for a window whose largest GR is maxGrDb, given the scale
        shown now (it grows at once and shrinks once the window fits in half the next one down). */
    static float rangeFor(float maxGrDb, float currentRange) noexcept;

    float getRangeDb() const noexcept { return rangeDb; }

private:
    void timerCallback() override;
    void read();
    juce::Rectangle<float> plotArea() const;

    EburklangOptoAudioProcessor& processor;
    std::vector<eburklangopto::dsp::GainReductionHistory::Entry> entries;
    float rangeDb = 12.0f;
    float rangeShown = -1.0f; ///< the range the grid image was drawn for
    int channelsShown = 1;    ///< 1, or 2 in Dual Mono and Mid/Side
    int modeShown = -1;
    juce::Image grid;
};

/** The analysis drawer: a tab with a chevron on the panel's bottom edge; a click opens the drawer
    beneath the panel, another closes it. It never covers the panel: the editor grows by its height
    while it is open (onOpenChange). Its title line chooses the view: HARMONICS or GAIN REDUCTION.
    Open and view are kept in the processor (drawerView, drawerPage) while the plugin is loaded, so
    a reopened editor shows them again. */
class AnalysisDrawer final : public juce::Component, public juce::TooltipClient
{
public:
    explicit AnalysisDrawer(EburklangOptoAudioProcessor& owner);

    static constexpr int tabWidth = 60, tabHeight = 18;
    static constexpr int bodyHeight = 250;

    /** The tab's centre (editor x): the bottom row's widest gap, between TIMING and HEAT. */
    static constexpr int tabCentreX = 559;

    void setOpen(bool shouldBeOpen);
    bool isOpen() const noexcept { return open; }

    /** Called when it opens or closes: the editor changes its height. */
    std::function<void()> onOpenChange;

    /** 1 Harmonics, 2 Gain Reduction (EburklangOptoAudioProcessor::DrawerView). */
    void setPage(int page);
    int getPage() const noexcept { return page; }

    /** Editor's resized(): the tab ends at the panel's bottom edge, and the body lies beneath it at
        the panel's full width (outside the editor while closed). */
    void place(int panelWidth, int panelHeight);

    juce::Rectangle<int> tabArea() const;

    /** A view's name in the title line (index 0 Harmonics, 1 Gain Reduction), in this component. */
    juce::Rectangle<int> pageArea(int index) const;

    HarmonicsView& getHarmonics() noexcept { return harmonics; }
    GainReductionView& getGainReduction() noexcept { return gainReduction; }

    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    bool hitTest(int x, int y) override;
    void mouseUp(const juce::MouseEvent& e) override;
    void mouseMove(const juce::MouseEvent&) override { repaint(); }
    void mouseExit(const juce::MouseEvent&) override { repaint(); }
    juce::String getTooltip() override;

private:
    void updateViews();
    juce::Rectangle<int> bodyArea() const { return getLocalBounds().withTrimmedTop(tabHeight); }

    EburklangOptoAudioProcessor& processor;
    HarmonicsView harmonics;
    GainReductionView gainReduction;
    int page = 1;
    bool open = false;
};
} // namespace eburklangopto::ui
