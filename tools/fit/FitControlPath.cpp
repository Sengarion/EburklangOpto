// SPDX-FileCopyrightText: 2026 Holtackers
// SPDX-License-Identifier: AGPL-3.0-only

// eburklangopto-fit: fits the control path's dynamics to the CL 1B dataset
// (docs/ARCHITECTURE.md, "Fitting"). No JUCE: it runs the plugin's own dsp::ControlPath, so the fitted model is the
// shipped model, sample for sample.
//
// For every recording (row) it runs the control path on the input x, predicts the output as
// reference gain * attenuator gain * x, and compares 10 ms frame energies with the measured output
// y (which lags x by one sample). The error of a frame is 10 log10(predicted / measured) in dB;
// frames where the input is below -50 dBFS RMS are skipped. The loss is the RMS of that error over
// all frames of all rows: the "GR-envelope error".
//
// That error can't see gain changes faster than a frame, so `fit` on the training split adds three
// scores from FineScores.h (bass harmonics, onsets, steady tones) and the service manual's release
// calibration (10 dB back in about 10 s); `eval` prints them. --loss envelope fits the frame error
// alone.
//
// The reference gain (interface plus the unit's insertion loss) is measured per ratio marking on
// the threshold 0 dBu rows, from frames with the input between -50 and -30 dBFS, where those rows
// don't compress.
//
// Free parameters (all fitted in log space): the MANUAL attack and release times at knob index 0, 2
// and 4, the opto on/off times, the slow-trap fraction and time, and the detector low-pass corner.
//
// Usage:
//   eburklangopto-fit <data/converted> eval [options]   evaluate one parameter set, per-row table
//   eburklangopto-fit <data/converted> bass [options]   the bass sweep's harmonics with the gain live and held
//   eburklangopto-fit <data/converted> fit  [options]   Nelder-Mead from the given parameter set
// Options:
//   --topology ff|fb|net     detector before (ff) or after (fb) the attenuator, or the service
//                            manual's network (net: gamma, rr2/rr6/rr10, vk; no static curve;
//                            starts from dsp::NetworkFit) [ff]
//   --split train|test       which file to use                                   [train]
//   --seconds S              seconds of each row to use (from its start)         [40]
//   --threads N              worker threads                                      [16]
//   --iterations N           Nelder-Mead iterations                              [800]
//   --freeze a,b,...         parameter names to keep fixed
//   --set name=value         start value (times in seconds, lpf in Hz)          (repeatable)
//   (knee, s2, sb, offset: the static curve, defaults from dsp::StaticFit)
//   --law scale              knob times = ka / kr x their markings (see useScaleLaw)
//   (neg: the rectifier's negative half; rk: the release's knee in dB)
//   --loss all|envelope      what `fit` minimises (all needs the train split, 40 s or more)  [all]
//   --trace ROW FILE         write ROW's frames (t, input dB, measured, model gain dB) as CSV
//   --json FILE              eval and bass: the figures at full precision too, for tools/fit/baseline.py
//
//   eburklangopto-fit <LA-2A data> opto2a <command>    FIX./2A's photocell against the LA-2A recordings
//     matched [train|test] [rounds]    threshold, ratio and knee matched to the recordings that are scored
//     fit [rounds] | fit-all [rounds]  fits the cell (training recordings only)
//     freeze <manifest> [version]      writes every number, found on the training recordings
//     frozen <manifest> [train|test]   scores with those numbers; nothing is matched or searched
//                                      (docs/VALIDATION.md, OptoReleaseFit.h, OptoReleaseScore.h)

#include "dsp/AudioPath.h"
#include "dsp/Calibration.h"
#include "dsp/ControlPath.h"
#include "dsp/GainComputer.h"

#include "FineScores.h"
#include "OptoReleaseFit.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <limits>
#include <fcntl.h>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <mutex>
#include <numeric>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <sys/mman.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace dsp = eburklangopto::dsp;

namespace
{
constexpr double sampleRate = 48000.0;
constexpr int frameSamples = 480;      // 10 ms
constexpr double warmupSeconds = 1.0;  // not scored: the model starts from rest
constexpr double minInputDbfs = -50.0; // frames quieter than this aren't scored

//==============================================================================
// .npy reading (float32, little-endian)

struct NpyArray
{
    std::vector<std::size_t> shape;
    bool fortranOrder = false;
    const float* data = nullptr;
    std::size_t mappedBytes = 0;
    void* mapping = nullptr;
};

NpyArray mapNpy(const std::string& path)
{
    const int fd = ::open(path.c_str(), O_RDONLY);

    if (fd < 0)
        throw std::runtime_error("cannot open " + path);

    struct stat st{};
    ::fstat(fd, &st);
    const auto size = static_cast<std::size_t>(st.st_size);
    void* map = ::mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
    ::close(fd);

    if (map == MAP_FAILED)
        throw std::runtime_error("cannot map " + path);

    const auto* bytes = static_cast<const unsigned char*>(map);

    if (size < 10 || std::memcmp(bytes, "\x93NUMPY", 6) != 0)
        throw std::runtime_error(path + " is not a .npy file");

    const int major = bytes[6];
    std::size_t headerLength = 0, headerStart = 0;

    if (major == 1)
    {
        headerLength = bytes[8] | (static_cast<std::size_t>(bytes[9]) << 8);
        headerStart = 10;
    }
    else
    {
        headerLength = bytes[8] | (static_cast<std::size_t>(bytes[9]) << 8) |
                       (static_cast<std::size_t>(bytes[10]) << 16) |
                       (static_cast<std::size_t>(bytes[11]) << 24);
        headerStart = 12;
    }

    const std::string header(reinterpret_cast<const char*>(bytes + headerStart), headerLength);

    if (header.find("'<f4'") == std::string::npos)
        throw std::runtime_error(path + ": expected little-endian float32");

    NpyArray a;
    a.fortranOrder = header.find("'fortran_order': True") != std::string::npos;
    const auto open = header.find('(', header.find("'shape'"));
    const auto close = header.find(')', open);
    std::stringstream dims(header.substr(open + 1, close - open - 1));
    std::string item;

    while (std::getline(dims, item, ','))
        if (item.find_first_of("0123456789") != std::string::npos)
            a.shape.push_back(std::stoul(item));

    a.data = reinterpret_cast<const float*>(bytes + headerStart + headerLength);
    a.mapping = map;
    a.mappedBytes = size;
    return a;
}

//==============================================================================
// Rows and parameters

struct Row
{
    int index = 0;
    double thresholdDbu = 0.0;
    double ratio = 2.0;
    int attackIndex = 0;  // 0, 1, 2 for knob index 0, 2, 4
    int releaseIndex = 0; // ditto
    const float* x = nullptr;
    const float* y = nullptr;
    long length = 0;
    double referenceGain = 1.0;
};

/** Parameter vector, natural units. */
struct Params
{
    // Time constants at knob index 0, 2, 4. Defaults: the frozen fit (dsp::TimingFit).
    std::array<double, 3> attack = dsp::TimingFit::attackSeconds;
    std::array<double, 3> release = dsp::TimingFit::releaseSeconds;
    dsp::ModelParams model;
    double attackScale = 1.0, releaseScale = 1.0; // --law scale only
    double datasetOffsetDbu = dsp::StaticFit::datasetDbuAtZeroDbfs;
};

const std::vector<std::string> parameterNames{
    "a0", "a2",  "a4", "r0", "r2", "r4",   "on", "off", "beta", "slow", "lpf", "ka", "kr",
    "knee", "s2", "sb", "offset", // static curve; offset = the dataset's 0 dBFS in dBu
    "gamma", "rr2", "rr6", "rr10", "vk", // network: cell exponent, Ratio ohms, release offset V
    "neg", "rk"}; // detector's negative half; release knee dB

/** --law scale: the knob times are a fixed fraction of their markings. The markings at knob
    index 0 / 2 / 4 are the log-law values at positions 0, 0.5 and 1; "ka" and "kr" scale the
    attack and release markings to time constants, and a0...r4 are ignored. */
bool useScaleLaw = false;

double marking(double minValue, double maxValue, int index)
{
    return dsp::logKnobValue(minValue, maxValue, 0.25 * index); // knob index 0...4
}

std::vector<double> toVector(const Params& p)
{
    return {p.attack[0],          p.attack[1],           p.attack[2],
            p.release[0],         p.release[1],          p.release[2],
            p.model.optoOnSeconds, p.model.optoOffSeconds, p.model.optoSlowFraction,
            p.model.optoSlowSeconds, p.model.detectorLowpassHz, p.attackScale, p.releaseScale,
            p.model.kneeDb, p.model.slopeAtRatio2, p.model.slopePerRatioStep, p.datasetOffsetDbu,
            p.model.cellGamma, p.model.ratioOhms[0], p.model.ratioOhms[1], p.model.ratioOhms[2],
            p.model.releaseOffsetVolts, p.model.detectorNegativeGain, p.model.releaseKneeDb};
}

Params fromVector(const std::vector<double>& v, dsp::Topology topology)
{
    Params p;
    p.attack = {v[0], v[1], v[2]};
    p.release = {v[3], v[4], v[5]};
    p.attackScale = v[11];
    p.releaseScale = v[12];
    p.model.kneeDb = v[13];
    p.model.slopeAtRatio2 = v[14];
    p.model.slopePerRatioStep = v[15];
    p.datasetOffsetDbu = v[16];
    p.model.cellGamma = v[17];
    p.model.ratioOhms = {v[18], v[19], v[20]};
    p.model.releaseOffsetVolts = v[21];
    p.model.detectorNegativeGain = v[22];
    p.model.releaseKneeDb = v[23];

    if (useScaleLaw)
    {
        using HW = dsp::HardwareRanges;

        for (int i = 0; i < 3; ++i)
        {
            const auto k = static_cast<std::size_t>(i);
            p.attack[k] = v[11] * 1.0e-3 * marking(HW::attackMinMs, HW::attackMaxMs, 2 * i);
            p.release[k] =
                v[12] * marking(HW::releaseMinSeconds, HW::releaseMaxSeconds, 2 * i);
        }
    }
    p.model.optoOnSeconds = v[6];
    p.model.optoOffSeconds = v[7];
    p.model.optoSlowFraction = v[8];
    p.model.optoSlowSeconds = v[9];
    p.model.detectorLowpassHz = v[10];
    p.model.topology = topology;
    p.model.attackSeconds = p.attack;
    p.model.releaseSeconds = p.release;
    return p;
}

/** The RMS of `count` values; nothing without any: an error nobody measured isn't an error of 0. */
std::optional<double> rootMean(double sumSquares, double count)
{
    return count > 0.0 ? std::optional(std::sqrt(sumSquares / count)) : std::nullopt;
}

/** The number, or N/A, 7 wide. */
std::string cell(std::optional<double> value, const char* format = "%7.3f")
{
    return value ? optofit::text(value, format) : "    N/A";
}

struct Score
{
    double sumSquares = 0.0;
    double sum = 0.0;
    long frames = 0;

    std::optional<double> rms() const { return rootMean(sumSquares, static_cast<double>(frames)); }
    std::optional<double> mean() const
    {
        return frames > 0 ? std::optional(sum / static_cast<double>(frames)) : std::nullopt;
    }

    // FineScores.h, on the rows at threshold -20 and -30 dBu only.
    double harmonicError = 0.0, harmonicSize = 0.0; ///< sums over the windows, squared, of (%)
    double amountError = 0.0; ///< ditto, of the harmonics' sizes alone, whatever their phase
    std::array<double, 2> modelAmount{}, hardwareAmount{}; ///< sums of H2 and H3 (%)
    int windows = 0;
    double onsetError = 0.0; ///< sum of squared dB
    int onsetBins = 0;
};

/** Where to look for what the frame error can't see; empty: nowhere. */
struct FinePlaces
{
    std::vector<fine::HarmonicWindow> sweep;
    std::vector<long> onsets;
};

double db(double power)
{
    return 10.0 * std::log10(std::max(power, 1.0e-30));
}

/** Adds FineScores.h's bass and onset errors of one row's predicted output. */
void scoreFineDetail(const Row& row, const std::vector<double>& output, const FinePlaces& places,
                     Score& score)
{
    const auto n = static_cast<long>(output.size());

    for (const auto& window : places.sweep)
    {
        if (window.begin() + window.length() > n)
            continue;

        const std::vector<double> measured(row.y + window.begin() + 1,
                                           row.y + window.begin() + 1 + window.length());
        const auto hardware = window.analyse(measured.data());
        const auto model = window.analyse(output.data() + window.begin());

        for (std::size_t h = 0; h < hardware.size(); ++h)
        {
            score.harmonicError += 1.0e4 * std::norm(model[h] - hardware[h]);
            score.harmonicSize += 1.0e4 * std::norm(hardware[h]);
            const double amount = 100.0 * std::abs(model[h]);
            const double wanted = 100.0 * std::abs(hardware[h]);
            score.amountError += (amount - wanted) * (amount - wanted);

            if (h < 2)
            {
                score.modelAmount[h] += amount;
                score.hardwareAmount[h] += wanted;
            }
        }

        ++score.windows;
    }

    for (const long onset : places.onsets)
        for (std::size_t bin = 0; bin + 1 < fine::onsetEdges.size(); ++bin)
        {
            const long from = onset + fine::onsetEdges[bin], to = onset + fine::onsetEdges[bin + 1];

            if (to > n)
                break;

            double ex = 0.0, em = 0.0, eh = 0.0;

            for (long i = from; i < to; ++i)
            {
                ex += static_cast<double>(row.x[i]) * row.x[i];
                em += static_cast<double>(row.y[i + 1]) * row.y[i + 1];
                eh += output[static_cast<std::size_t>(i)] * output[static_cast<std::size_t>(i)];
            }

            if (db(ex / static_cast<double>(to - from)) > -35.0 && em > 0.0)
            {
                const double e = db(eh) - db(em);
                score.onsetError += e * e;
                ++score.onsetBins;
            }
        }
}

/** Runs one row; returns its score. trace, if given, receives one line per frame, gainDb the gain
    of every sample. */
Score evaluateRow(const Row& row, const Params& p, long samples, const FinePlaces& places,
                  std::ostream* trace = nullptr, std::vector<double>* gainDb = nullptr)
{
    dsp::ControlSettings s;
    s.thresholdDbfs = row.thresholdDbu - p.datasetOffsetDbu;
    s.ratio = row.ratio;
    // The row's knob markings; the model's law turns them into p.attack / p.release.
    using HW = dsp::HardwareRanges;
    s.attackSeconds = 1.0e-3 * marking(HW::attackMinMs, HW::attackMaxMs, 2 * row.attackIndex);
    s.releaseSeconds = marking(HW::releaseMinSeconds, HW::releaseMaxSeconds, 2 * row.releaseIndex);
    s.timing = dsp::TimingMode::Manual;

    dsp::ControlPath path;
    path.setModel(p.model);
    path.setSettings(s);
    path.prepare(sampleRate);

    const long n = std::min(samples, row.length - 1);
    const long warmup = static_cast<long>(warmupSeconds * sampleRate);
    Score score;
    double ex = 0.0, em = 0.0, eh = 0.0;

    const bool scoreFine = row.thresholdDbu < -15.0 && (!places.sweep.empty() || !places.onsets.empty());
    std::vector<double> output(scoreFine ? static_cast<std::size_t>(n) : 0);

    for (long i = 0; i < n; ++i)
    {
        const double x = static_cast<double>(row.x[i]);
        double gain = 1.0;
        path.process(&x, 1, &gain, 1);

        if (gainDb != nullptr)
            gainDb->push_back(20.0 * std::log10(gain));

        const double predicted = row.referenceGain * gain * x;
        const double measured = static_cast<double>(row.y[i + 1]);

        if (scoreFine)
            output[static_cast<std::size_t>(i)] = predicted;

        ex += x * x;
        em += measured * measured;
        eh += predicted * predicted;

        if ((i + 1) % frameSamples == 0)
        {
            const double inputDb = db(ex / frameSamples);

            if (i >= warmup && inputDb > minInputDbfs && em > 0.0)
            {
                const double e = db(eh) - db(em);
                score.sumSquares += e * e;
                score.sum += e;
                ++score.frames;
            }

            if (trace != nullptr)
                *trace << static_cast<double>(i + 1) / sampleRate << ',' << inputDb << ','
                       << db(em / ex) << ',' << db(eh / ex) << '\n';

            ex = em = eh = 0.0;
            path.flushDenormals();
        }
    }

    if (scoreFine)
        scoreFineDetail(row, output, places, score);

    return score;
}

/** Scores all rows on a pool of threads. */
std::vector<Score> evaluateAll(const std::vector<Row>& rows, const Params& p, long samples,
                               int threads, const FinePlaces& places)
{
    std::vector<Score> scores(rows.size());
    std::atomic<std::size_t> next{0};
    std::vector<std::thread> pool;

    for (int t = 0; t < threads; ++t)
        pool.emplace_back(
            [&]
            {
                for (std::size_t i = next++; i < rows.size(); i = next++)
                    scores[i] = evaluateRow(rows[i], p, samples, places);
            });

    for (auto& t : pool)
        t.join();

    return scores;
}

std::optional<double> totalRms(const std::vector<Score>& scores)
{
    double ss = 0.0;
    long frames = 0;

    for (const auto& s : scores)
    {
        ss += s.sumSquares;
        frames += s.frames;
    }

    return rootMean(ss, static_cast<double>(frames));
}

//==============================================================================
// "bass": where the sweep's harmonics come from. The same recordings twice through the plugin's own
// tubes and transformers: with the gain as the detector moves it, and with its movement within a
// cycle taken out. What the second still has isn't made by the gain's movement in this model. It says
// nothing about hardware stages that act only while the gain moves (docs/VALIDATION.md).

struct BassSums
{
    std::array<double, 2> hardware{}, live{}, held{}; ///< H2 and H3, %
    std::array<fine::Complex, 2> turn{};              ///< live over hardware, by size: its angle is the phase error
    std::array<double, 2> miss{};                     ///< what is left of the hardware's once the model's is taken off, %^2
    double ripple = 0.0;                              ///< of the live gain, dB peak to peak
    int windows = 0;
    double onsetError = 0.0;
    int onsetBins = 0;
    double recoveryError = 0.0, recoverySum = 0.0; ///< dB^2 and dB, model minus hardware
    int recoveryFrames = 0;

    /** One frequency of the sweep: H2 and H3 of the hardware, of the live and of the held gain. */
    struct Point
    {
        std::array<std::array<double, 2>, 3> size{};        ///< %
        std::array<std::array<fine::Complex, 2>, 3> sum{};  ///< its angle is the phase against the fundamental
        int rows = 0;
    };
    std::array<Point, fine::sweepHz.size()> points{};

    void add(const BassSums& o)
    {
        for (std::size_t w = 0; w < points.size(); ++w)
        {
            for (std::size_t which = 0; which < 3; ++which)
                for (std::size_t h = 0; h < 2; ++h)
                {
                    points[w].size[which][h] += o.points[w].size[which][h];
                    points[w].sum[which][h] += o.points[w].sum[which][h];
                }
            points[w].rows += o.points[w].rows;
        }
        for (std::size_t h = 0; h < 2; ++h)
        {
            hardware[h] += o.hardware[h];
            live[h] += o.live[h];
            held[h] += o.held[h];
            turn[h] += o.turn[h];
            miss[h] += o.miss[h];
        }
        ripple += o.ripple;
        windows += o.windows;
        onsetError += o.onsetError;
        onsetBins += o.onsetBins;
        recoveryError += o.recoveryError;
        recoverySum += o.recoverySum;
        recoveryFrames += o.recoveryFrames;
    }
};

/** Recovery: the 10 ms frames in which the input is at least 6 dB below the loudest of the half second
    before, and loud enough to measure. There the release decides the gain. */
void addRecovery(const Row& row, const std::vector<double>& gainDb, BassSums& sums)
{
    const long frames = static_cast<long>(gainDb.size()) / frameSamples;
    std::vector<double> input(static_cast<std::size_t>(frames)), error(input.size());

    for (long f = 0; f < frames; ++f)
    {
        double ex = 0.0, em = 0.0, eh = 0.0;
        for (long i = f * frameSamples; i < (f + 1) * frameSamples; ++i)
        {
            const double x = static_cast<double>(row.x[i]), y = static_cast<double>(row.y[i + 1]);
            const double model = row.referenceGain * dsp::dbToGain(gainDb[static_cast<std::size_t>(i)]) * x;
            ex += x * x;
            em += y * y;
            eh += model * model;
        }
        input[static_cast<std::size_t>(f)] = db(ex / frameSamples);
        error[static_cast<std::size_t>(f)] = db(eh) - db(em);
    }

    for (long f = static_cast<long>(warmupSeconds * sampleRate) / frameSamples + 50; f < frames; ++f)
    {
        const auto at = input.begin() + f;
        if (*at > minInputDbfs && *at < *std::max_element(at - 50, at) - 6.0)
        {
            const double e = error[static_cast<std::size_t>(f)];
            sums.recoveryError += e * e;
            sums.recoverySum += e;
            ++sums.recoveryFrames;
        }
    }
}

/** The mean over one period around every sample, twice: nothing of the period or its harmonics is left. */
std::vector<double> withoutRipple(std::vector<double> v, double hz)
{
    const long half = std::lround(0.5 * sampleRate / hz), n = static_cast<long>(v.size());

    for (int pass = 0; pass < 2; ++pass)
    {
        std::vector<double> sums(v.size() + 1);
        for (std::size_t i = 0; i < v.size(); ++i)
            sums[i + 1] = sums[i] + v[i];

        for (long i = 0; i < n; ++i)
        {
            const long from = std::max(0L, i - half), to = std::min(n, i + half);
            v[static_cast<std::size_t>(i)] = (sums[static_cast<std::size_t>(to)] - sums[static_cast<std::size_t>(from)]) /
                                             static_cast<double>(to - from);
        }
    }

    return v;
}

void addBass(const Row& row, const Params& p, const std::vector<double>& gainDb, const FinePlaces& places,
             BassSums& sums)
{
    const double level = dsp::dbToGain(p.datasetOffsetDbu - dsp::Calibration::dbuAtZeroDbfs);

    for (std::size_t w = 0; w < places.sweep.size(); ++w)
    {
        const auto& window = places.sweep[w];
        const long lead = static_cast<long>(0.7 * sampleRate), from = window.begin() - lead;
        const auto count = static_cast<std::size_t>(lead + window.length());
        // 0.1 s more than analysed, so that the means have their whole period.
        const std::vector<double> live(gainDb.begin() + from, gainDb.begin() + from + static_cast<long>(count) + 4800);
        const auto held = withoutRipple(live, fine::sweepHz[w]);

        const auto harmonics = [&](const std::vector<double>& gain)
        {
            dsp::AudioPath path;
            path.prepare(sampleRate);
            std::vector<double> out(count);
            for (std::size_t i = 0; i < count; ++i)
            {
                path.inputStage(level * static_cast<double>(row.x[from + static_cast<long>(i)]));
                out[i] = path.outputStages(dsp::dbToGain(gain[i]), 1.0);
            }
            return window.analyse(out.data() + lead);
        };

        const std::vector<double> measured(row.y + window.begin() + 1, row.y + window.begin() + 1 + window.length());
        const auto hardware = window.analyse(measured.data()), moving = harmonics(live), still = harmonics(held);

        for (std::size_t h = 0; h < 2; ++h)
        {
            sums.hardware[h] += 100.0 * std::abs(hardware[h]);
            sums.live[h] += 100.0 * std::abs(moving[h]);
            sums.held[h] += 100.0 * std::abs(still[h]);
            sums.turn[h] += moving[h] * std::conj(hardware[h]);
            sums.miss[h] += 1.0e4 * std::norm(hardware[h] - moving[h]);
        }

        auto& point = sums.points[w];
        ++point.rows;
        for (std::size_t h = 0; h < 2; ++h)
        {
            const std::array<fine::Complex, 3> each{hardware[h], moving[h], still[h]};
            for (std::size_t which = 0; which < 3; ++which)
            {
                point.size[which][h] += 100.0 * std::abs(each[which]);
                point.sum[which][h] += each[which];
            }
        }

        double low = 1.0e9, high = -1.0e9;
        for (std::size_t i = static_cast<std::size_t>(lead); i < count; ++i)
        {
            low = std::min(low, live[i] - held[i]);
            high = std::max(high, live[i] - held[i]);
        }
        sums.ripple += high - low;
        ++sums.windows;
    }
}

/** For --json: a number with ten digits, or null where nothing was measured. */
std::string json(std::optional<double> value)
{
    return value ? optofit::text(value, "%.10g") : "null";
}

std::string jsonPair(double a, double b)
{
    return "[" + json(a) + ", " + json(b) + "]";
}

void writeJson(const std::string& file, const std::string& text)
{
    std::ofstream out(file);
    out << text;
    if (!out.flush())
        throw std::runtime_error("can't write " + file);
}

std::string bassJson(const std::array<BassSums, 9>& pairs)
{
    const auto degrees = [](fine::Complex z) { return std::arg(z) * 180.0 / std::numbers::pi; };
    std::string text = "{\n  \"settings\": [\n";

    for (std::size_t k = 0; k < pairs.size(); ++k)
    {
        const auto& s = pairs[k];
        const double n = std::max(1, s.windows);
        const auto means = [&](const std::array<double, 2>& sums) { return jsonPair(sums[0] / n, sums[1] / n); };
        text += "    {\"attack_position\": " + json(0.5 * static_cast<double>(k / 3)) +
                ", \"release_position\": " + json(0.5 * static_cast<double>(k % 3)) +
                ",\n     \"h2_h3_percent\": {\"hardware\": " + means(s.hardware) + ", \"model\": " + means(s.live) +
                ", \"model_gain_held\": " + means(s.held) +
                "},\n     \"h2_h3_phase_error_degrees\": " + jsonPair(degrees(s.turn[0]), degrees(s.turn[1])) +
                ",\n     \"h2_h3_miss_percent\": " + jsonPair(std::sqrt(s.miss[0] / n), std::sqrt(s.miss[1] / n)) +
                ",\n     \"gain_movement_db\": " + json(s.ripple / n) +
                ", \"onsets_db\": " + json(rootMean(s.onsetError, s.onsetBins)) +
                ", \"recovery_rms_db\": " + json(rootMean(s.recoveryError, s.recoveryFrames)) +
                ", \"recovery_mean_db\": " +
                json(s.recoveryFrames > 0 ? std::optional(s.recoverySum / s.recoveryFrames) : std::nullopt) +
                ",\n     \"by_frequency\": [\n";

        for (std::size_t w = 0; w < s.points.size(); ++w)
        {
            const auto& point = s.points[w];
            const double count = std::max(1, point.rows);
            text += "       {\"hz\": " + json(fine::sweepHz[w]);
            const std::array<const char*, 3> names{"hardware", "model", "model_gain_held"};
            for (std::size_t which = 0; which < 3; ++which)
                text += std::string(", \"") + names[which] + "\": {\"percent\": " +
                        jsonPair(point.size[which][0] / count, point.size[which][1] / count) + ", \"phase_degrees\": " +
                        jsonPair(degrees(point.sum[which][0]), degrees(point.sum[which][1])) + "}";
            text += w + 1 < s.points.size() ? "},\n" : "}\n";
        }

        text += k + 1 < pairs.size() ? "     ]},\n" : "     ]}\n";
    }

    return text + "  ]\n}\n";
}

void runBass(const std::vector<Row>& rows, const Params& p, long samples, int threads, const FinePlaces& places,
             const std::string& jsonFile)
{
    std::array<BassSums, 9> pairs;
    std::array<std::mutex, 9> locks;
    std::atomic<std::size_t> next{0};
    std::vector<std::thread> pool;

    for (int t = 0; t < threads; ++t)
        pool.emplace_back(
            [&]
            {
                for (std::size_t i = next++; i < rows.size(); i = next++)
                {
                    if (rows[i].thresholdDbu >= -15.0)
                        continue;

                    BassSums sums;
                    std::vector<double> gainDb;
                    const auto score = evaluateRow(rows[i], p, samples, places, nullptr, &gainDb);
                    addBass(rows[i], p, gainDb, places, sums);
                    addRecovery(rows[i], gainDb, sums);
                    sums.onsetError = score.onsetError;
                    sums.onsetBins = score.onsetBins;

                    const auto pair = static_cast<std::size_t>(rows[i].attackIndex * 3 + rows[i].releaseIndex);
                    const std::lock_guard lock(locks[pair]);
                    pairs[pair].add(sums);
                }
            });

    for (auto& t : pool)
        t.join();

    if (!jsonFile.empty())
        writeJson(jsonFile, bassJson(pairs));

    std::printf("Bass sweep, 30 to 130 Hz, thresholds -20 and -30 dBu. Gain live: as the detector moves it; held: without\n"
                "its movement within a cycle. Both through the plugin's tubes and transformers.\n"
                "attack release |  H2 %%: hardware  live  held |  H3 %%: hardware  live  held | ripple dB p-p | onsets dB\n");
    const std::array<const char*, 3> names{"fast  ", "middle", "slow  "};

    for (std::size_t k = 0; k < pairs.size(); ++k)
    {
        const auto& s = pairs[k];
        const double n = std::max(1, s.windows);
        std::printf("%s %s  |        %5.2f  %5.2f %5.2f |        %5.2f  %5.2f %5.2f |         %5.2f |   %s\n",
                    names[k / 3], names[k % 3], s.hardware[0] / n, s.live[0] / n, s.held[0] / n, s.hardware[1] / n,
                    s.live[1] / n, s.held[1] / n, s.ripple / n,
                    optofit::text(rootMean(s.onsetError, s.onsetBins), "%5.2f").c_str());
    }

    // Together, so that nothing is improved by making another of them worse.
    std::printf("\nLive gain against the hardware. Phase: of the harmonic against the fundamental, model minus hardware,\n"
                "weighted by size. Miss: RMS of the difference as complex numbers, so size and phase count. Recovery: 10 ms\n"
                "frames 6 dB or more below the loudest of the half second before.\n"
                "attack release |  H2: phase   miss %% |  H3: phase   miss %% | onsets dB | recovery dB: RMS   mean\n");

    for (std::size_t k = 0; k < pairs.size(); ++k)
    {
        const auto& s = pairs[k];
        const double n = std::max(1, s.windows);
        const auto degrees = [&](std::size_t h) { return std::arg(s.turn[h]) * 180.0 / std::numbers::pi; };
        std::printf("%s %s  |     %+6.0f    %5.2f |     %+6.0f    %5.2f |   %s   |             %s  %s\n", names[k / 3],
                    names[k % 3], degrees(0), std::sqrt(s.miss[0] / n), degrees(1), std::sqrt(s.miss[1] / n),
                    optofit::text(rootMean(s.onsetError, s.onsetBins), "%5.2f").c_str(),
                    optofit::text(rootMean(s.recoveryError, s.recoveryFrames), "%5.2f").c_str(),
                    optofit::text(s.recoveryFrames > 0 ? std::optional(s.recoverySum / s.recoveryFrames) : std::nullopt,
                                  "%+5.2f").c_str());
    }
}

//==============================================================================
// The scores FineScores.h adds, over all rows.

struct FineTotals
{
    double harmonicError = 0.0; ///< % of the fundamental, RMS over the windows
    double harmonicSize = 0.0;  ///< the hardware's own harmonics, likewise
    double balanced = 0.0;      ///< see below
    std::array<std::array<double, 9>, 4> amounts{}; ///< model H2, hardware H2, model H3, hardware H3
    std::optional<double> onsetDb; ///< RMS over onsets and bins
};

/** balanced: per attack/release pair the harmonic error over the hardware's own harmonics (plus
    0.3 %, the level where the tubes and noise take over), RMS over the nine pairs. Without it only
    the fastest release would count: its distortion is several times the others'. The error counts
    the harmonics' sizes three times on top of the complex difference: on that alone the fit makes
    a harmonic too weak wherever its phase is off, and the ear hears the amount, not the phase. */
FineTotals fineTotals(const std::vector<Row>& rows, const std::vector<Score>& scores)
{
    FineTotals t;
    std::array<double, 9> error{}, amount{}, sizeOf{}, windows{};
    double onset = 0.0, bins = 0.0;

    for (std::size_t i = 0; i < rows.size(); ++i)
    {
        const auto pair = static_cast<std::size_t>(rows[i].attackIndex * 3 + rows[i].releaseIndex);
        error[pair] += scores[i].harmonicError;
        amount[pair] += scores[i].amountError;
        t.amounts[0][pair] += scores[i].modelAmount[0];
        t.amounts[1][pair] += scores[i].hardwareAmount[0];
        t.amounts[2][pair] += scores[i].modelAmount[1];
        t.amounts[3][pair] += scores[i].hardwareAmount[1];
        sizeOf[pair] += scores[i].harmonicSize;
        windows[pair] += scores[i].windows;
        onset += scores[i].onsetError;
        bins += scores[i].onsetBins;
    }

    t.onsetDb = rootMean(onset, bins);
    const double all = std::accumulate(windows.begin(), windows.end(), 0.0);

    if (all <= 0.0)
        return t;

    t.harmonicError = std::sqrt(std::accumulate(error.begin(), error.end(), 0.0) / all);
    t.harmonicSize = std::sqrt(std::accumulate(sizeOf.begin(), sizeOf.end(), 0.0) / all);

    for (std::size_t k = 0; k < 9; ++k)
        if (windows[k] > 0.0)
        {
            for (auto& a : t.amounts)
                a[k] /= windows[k];

            const double ratio = std::sqrt((error[k] + 3.0 * amount[k]) / windows[k]) /
                                 (std::sqrt(sizeOf[k] / windows[k]) + 0.3);
            t.balanced += ratio * ratio / 9.0;
        }

    t.balanced = std::sqrt(t.balanced);
    return t;
}

/** Seconds from 10 dB of GR to 0.25 dB at the slowest Release with no signal: the release law
    (dsp::TimingNetwork) solved for time. The service manual's calibration says "approx. 10 sec";
    ControlPathTests.cpp accepts 5...15 s. */
double manualCalibrationSeconds(const Params& p)
{
    return p.release[2] * ((10.0 - 0.25) / p.model.releaseKneeDb + std::log(10.0 / 0.25));
}

double steadyToneError(const Params& p)
{
    return fine::steadyToneError(p.model.kneeDb, p.model.slopeAtRatio2, p.model.slopePerRatioStep,
                                 p.datasetOffsetDbu);
}

void printFine(const Params& p, const FineTotals& t)
{
    if (t.harmonicSize > 0.0)
    {
        std::printf("  bass sweep: harmonic error %.3f %% (the hardware's harmonics: %.3f %%), "
                    "balanced %.3f\n",
                    t.harmonicError, t.harmonicSize, t.balanced);
        const std::array<const char*, 4> names{"H2 model   ", "H2 hardware", "H3 model   ",
                                               "H3 hardware"};
        std::printf("    %%, mean over the sweep: atk0 rel0/2/4, atk2 rel0/2/4, atk4 rel0/2/4\n");

        for (std::size_t n = 0; n < names.size(); ++n)
        {
            std::printf("    %s", names[n]);
            for (const double a : t.amounts[n])
                std::printf(" %5.2f", a);
            std::printf("\n");
        }
    }

    else
        std::printf("  bass sweep: %s\n", optofit::text(std::nullopt).c_str());

    std::printf("  onsets, first 30 ms: %s\n", optofit::text(t.onsetDb, "%.3f dB RMS").c_str());

    if (p.model.topology == dsp::Topology::FeedForward)
        std::printf("  steady tones %.3f dB RMS; slowest release, 10 dB to 0.25 dB: %.2f s\n",
                    steadyToneError(p), manualCalibrationSeconds(p));
}

std::string evalJson(const std::vector<Row>& rows, const std::vector<Score>& scores, const Params& p,
                     std::optional<double> total)
{
    // RMS of the envelope error over the rows that a test picks.
    const auto over = [&](const auto& picks)
    {
        double squares = 0.0, frames = 0.0;
        for (std::size_t i = 0; i < rows.size(); ++i)
            if (picks(rows[i]))
            {
                squares += scores[i].sumSquares;
                frames += static_cast<double>(scores[i].frames);
            }
        return json(rootMean(squares, frames));
    };

    std::string text = "{\n  \"constants\": {";
    const auto values = toVector(p);
    for (std::size_t i = 0; i < values.size(); ++i)
        text += (i > 0 ? ", \"" : "\"") + parameterNames[i] + "\": " + json(values[i]);

    text += "},\n  \"envelope_rms_db\": " + json(total) + ",\n  \"envelope_rms_db_by_timing\": [";
    for (int pair = 0; pair < 9; ++pair)
        text += (pair > 0 ? ", " : "") +
                over([pair](const Row& row) { return row.attackIndex * 3 + row.releaseIndex == pair; });

    text += "],\n  \"envelope_rms_db_by_threshold\": [";
    for (int step = 0; step < 4; ++step)
        text += (step > 0 ? ", " : "") +
                over([step](const Row& row) { return std::lround(row.thresholdDbu) == -10 * step; });

    text += "],\n  \"envelope_rms_db_by_ratio\": [";
    for (int step = 0; step < 3; ++step)
        text += (step > 0 ? ", " : "") +
                over([step](const Row& row) { return std::lround(row.ratio) == 2 + 4 * step; });

    // Worked out from constants that only this topology uses, as in printFine().
    const bool forward = p.model.topology == dsp::Topology::FeedForward;
    return text + "],\n  \"onsets_db\": " + json(fineTotals(rows, scores).onsetDb) +
           ",\n  \"steady_tones_db\": " + json(forward ? std::optional(steadyToneError(p)) : std::nullopt) +
           ",\n  \"slowest_release_seconds\": " +
           json(forward ? std::optional(manualCalibrationSeconds(p)) : std::nullopt) + "\n}\n";
}

//==============================================================================
// Reference gain per ratio: median frame gain of the threshold-0 rows with the input between -50
// and -30 dBFS.

void setReferenceGains(std::vector<Row>& rows, long samples)
{
    std::map<double, std::vector<double>> gains;

    for (const auto& row : rows)
    {
        if (row.thresholdDbu != 0.0)
            continue;

        const long n = std::min(samples, row.length - 1);

        for (long start = 0; start + frameSamples <= n; start += frameSamples)
        {
            double ex = 0.0, ey = 0.0;

            for (long i = start; i < start + frameSamples; ++i)
            {
                ex += static_cast<double>(row.x[i]) * row.x[i];
                ey += static_cast<double>(row.y[i + 1]) * row.y[i + 1];
            }

            const double level = db(ex / frameSamples);

            if (level > -50.0 && level < -30.0 && ey > 0.0)
                gains[row.ratio].push_back(db(ey) - db(ex));
        }
    }

    for (auto& row : rows)
    {
        auto& g = gains[row.ratio];

        if (g.empty())
            throw std::runtime_error("no quiet frames for the reference gain");

        std::nth_element(g.begin(), g.begin() + static_cast<long>(g.size() / 2), g.end());
        row.referenceGain = std::pow(10.0, g[g.size() / 2] / 20.0);
    }
}

std::vector<Row> loadRows(const std::string& root, const std::string& split, NpyArray& x,
                          NpyArray& y)
{
    x = mapNpy(root + "/" + split + "/x.npy");
    y = mapNpy(root + "/" + split + "/y.npy");
    const NpyArray z = mapNpy(root + "/" + split + "/z.npy");

    if (x.shape.size() != 2 || y.shape != x.shape || z.shape.size() != 2 || z.shape[1] != 4 ||
        z.shape[0] != x.shape[0] || x.fortranOrder || y.fortranOrder)
        throw std::runtime_error("unexpected array shapes");

    const std::size_t count = x.shape[0];
    const auto length = static_cast<long>(x.shape[1]);
    const auto zAt = [&](std::size_t r, std::size_t c)
    { return static_cast<double>(z.fortranOrder ? z.data[c * count + r] : z.data[r * 4 + c]); };

    std::vector<Row> rows;

    for (std::size_t r = 0; r < count; ++r)
    {
        Row row;
        row.index = static_cast<int>(r);
        // Columns [threshold, ratio, attack, release].
        row.thresholdDbu = -40.0 * zAt(r, 0);
        row.ratio = 2.0 + 8.0 * zAt(r, 1);
        row.attackIndex = static_cast<int>(std::lround(zAt(r, 2) * 2.0));
        row.releaseIndex = static_cast<int>(std::lround(zAt(r, 3) * 2.0));
        row.x = x.data + r * static_cast<std::size_t>(length);
        row.y = y.data + r * static_cast<std::size_t>(length);
        row.length = length;
        rows.push_back(row);
    }

    return rows;
}

//==============================================================================
// Nelder-Mead in log space over the free parameters.

std::vector<double> nelderMead(const std::function<double(const std::vector<double>&)>& f,
                               std::vector<double> start, double step, int iterations)
{
    const std::size_t n = start.size();
    std::vector<std::vector<double>> simplex{start};
    std::vector<double> values{f(start)};

    for (std::size_t i = 0; i < n; ++i)
    {
        auto v = start;
        v[i] += step;
        simplex.push_back(v);
        values.push_back(f(v));
    }

    const auto combine = [](const std::vector<double>& a, const std::vector<double>& b, double t)
    {
        std::vector<double> r(a.size());

        for (std::size_t i = 0; i < a.size(); ++i)
            r[i] = a[i] + t * (b[i] - a[i]);

        return r;
    };

    for (int it = 0; it < iterations; ++it)
    {
        std::vector<std::size_t> order(n + 1);
        std::iota(order.begin(), order.end(), 0);
        std::sort(order.begin(), order.end(),
                  [&](std::size_t a, std::size_t b) { return values[a] < values[b]; });
        std::vector<std::vector<double>> s2;
        std::vector<double> v2;

        for (auto i : order)
        {
            s2.push_back(simplex[i]);
            v2.push_back(values[i]);
        }

        simplex = std::move(s2);
        values = std::move(v2);

        if (it % 10 == 0)
            std::cerr << "iteration " << it << ": best " << values[0] << " dB, worst "
                      << values[n] << " dB\n";

        if (values[n] - values[0] < 1.0e-5)
            break;

        std::vector<double> centroid(n, 0.0);

        for (std::size_t i = 0; i < n; ++i)
            for (std::size_t j = 0; j < n; ++j)
                centroid[j] += simplex[i][j] / static_cast<double>(n);

        const auto reflected = combine(centroid, simplex[n], -1.0);
        const double fr = f(reflected);

        if (fr < values[0])
        {
            const auto expanded = combine(centroid, simplex[n], -2.0);
            const double fe = f(expanded);
            simplex[n] = fe < fr ? expanded : reflected;
            values[n] = std::min(fe, fr);
        }
        else if (fr < values[n - 1])
        {
            simplex[n] = reflected;
            values[n] = fr;
        }
        else
        {
            const auto contracted = combine(centroid, simplex[n], 0.5);
            const double fc = f(contracted);

            if (fc < values[n])
            {
                simplex[n] = contracted;
                values[n] = fc;
            }
            else
                for (std::size_t i = 1; i <= n; ++i)
                {
                    simplex[i] = combine(simplex[0], simplex[i], 0.5);
                    values[i] = f(simplex[i]);
                }
        }
    }

    const auto best = std::min_element(values.begin(), values.end()) - values.begin();
    return simplex[static_cast<std::size_t>(best)];
}

void printParams(const Params& p)
{
    std::printf("  attack  idx0 %.4g ms   idx2 %.4g ms   idx4 %.4g ms\n", p.attack[0] * 1e3,
                p.attack[1] * 1e3, p.attack[2] * 1e3);
    std::printf("  release idx0 %.4g s    idx2 %.4g s    idx4 %.4g s\n", p.release[0],
                p.release[1], p.release[2]);
    if (useScaleLaw)
        std::printf("  scale law: attack %.4g x marking, release %.4g x marking\n", p.attackScale,
                    p.releaseScale);

    if (p.model.topology != dsp::Topology::Network)
        std::printf("  release knee %.4g dB, detector's negative half x %.4g\n",
                    p.model.releaseKneeDb, p.model.detectorNegativeGain);

    std::printf("  static: knee %.4g dB, slope %.4g + %.4g (m - 2), dataset 0 dBFS = %.4g dBu\n",
                p.model.kneeDb, p.model.slopeAtRatio2, p.model.slopePerRatioStep,
                p.datasetOffsetDbu);
    if (p.model.topology == dsp::Topology::Network)
        std::printf("  network: gamma %.4g, Ratio %.4g / %.4g / %.4g ohm at 2 / 6 / 10, release "
                    "offset %.4g V\n",
                    p.model.cellGamma, p.model.ratioOhms[0], p.model.ratioOhms[1],
                    p.model.ratioOhms[2], p.model.releaseOffsetVolts);

    std::printf("  opto on %.4g ms, off %.4g ms, slow fraction %.4g, slow %.4g s; detector LPF "
                "%.4g Hz\n",
                p.model.optoOnSeconds * 1e3, p.model.optoOffSeconds * 1e3,
                p.model.optoSlowFraction, p.model.optoSlowSeconds, p.model.detectorLowpassHz);
}

void printTable(const std::vector<Row>& rows, const std::vector<Score>& scores)
{
    std::printf("  row  thr dBu  ratio  atk  rel   frames   RMS dB   mean dB\n");

    for (std::size_t i = 0; i < rows.size(); ++i)
        std::printf("  %3d  %6.0f  %5.0f  %3d  %3d  %7ld  %s  %s\n", rows[i].index,
                    rows[i].thresholdDbu, rows[i].ratio, rows[i].attackIndex * 2,
                    rows[i].releaseIndex * 2, scores[i].frames,
                    cell(scores[i].rms()).c_str(), cell(scores[i].mean(), "%+7.3f").c_str());

    // Per attack x release index: where the timing fits and where it doesn't.
    std::printf("  by attack/release index (RMS dB):\n          rel0    rel2    rel4\n");

    for (int a = 0; a < 3; ++a)
    {
        std::printf("  atk%d ", a * 2);

        for (int r = 0; r < 3; ++r)
        {
            double ss = 0.0;
            long frames = 0;

            for (std::size_t i = 0; i < rows.size(); ++i)
                if (rows[i].attackIndex == a && rows[i].releaseIndex == r)
                {
                    ss += scores[i].sumSquares;
                    frames += scores[i].frames;
                }

            std::printf(" %s", cell(rootMean(ss, static_cast<double>(frames))).c_str());
        }

        std::printf("\n");
    }
}

/** A string value from a flat JSON file as convert.py writes it. */
std::string jsonString(const std::string& path, const std::string& key)
{
    std::ifstream file(path);
    const std::string all((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    const auto at = all.find("\"" + key + "\": \"");
    if (at == std::string::npos)
        return "unknown";
    const auto start = at + key.size() + 5;
    return all.substr(start, all.find('"', start) - start);
}

int runOpto2a(const std::string& root, const std::vector<std::string>& args)
{
    const std::string command = args.empty() ? "" : args[0];
    const bool takesFile = command == "freeze" || command == "frozen";
    const std::string third = args.size() > 1 ? args[1] : "", fourth = args.size() > 2 ? args[2] : "";
    const int threads = std::max(2, static_cast<int>(std::thread::hardware_concurrency()) - 2);

    const auto splitOf = [](const std::string& name)
    {
        if (name != "train" && name != "test")
            throw std::runtime_error("opto2a: train or test, not '" + name + "'");
        return name == "test";
    };
    const auto recordings = [&](bool test, const optofit::References* known, optofit::References* measured)
    {
        const std::string folder = root + (test ? "/test/" : "/train/");
        const auto x = mapNpy(folder + "x.npy"), y = mapNpy(folder + "y.npy"), z = mapNpy(folder + "z.npy");
        if (x.fortranOrder || y.fortranOrder || z.fortranOrder || z.shape.at(1) != 2 || x.shape != y.shape)
            throw std::runtime_error(folder + ": not the LA-2A recordings as convert.py writes them");
        const auto stretch = test ? optofit::testStretch : optofit::trainingStretch;
        return optofit::load(x.data, y.data, z.data, x.shape.at(0), x.shape.at(1), stretch.fromSeconds,
                             stretch.seconds, !test, known, measured);
    };
    const auto printReport = [](const std::vector<optofit::Recording>& all, const optofit::Values& values)
    {
        optofit::Manifest m;
        m.values = values;
        optofit::report(optofit::evaluateFrozen(all, m));
    };

    if (takesFile && third.empty())
        throw std::runtime_error("opto2a " + command + ": which manifest?");

    if (command == "frozen")
    {
        const bool test = splitOf(fourth.empty() ? "test" : fourth);
        std::ifstream file(third);
        if (!file)
            throw std::runtime_error("cannot open " + third);
        const auto manifest = optofit::Manifest::read(file);
        optofit::References measured{};
        const auto all = recordings(test, &manifest.references, &measured);

        std::printf("FROZEN: every parameter from %s, found on the training recordings; %s recordings\n",
                    third.c_str(), test ? "test" : "training");
        for (const auto& [key, value] : manifest.notes)
            std::printf("  %s: %s\n", key.c_str(), value.c_str());
        if (!manifest.isShippedCell())
            std::puts("  NOTE: the cell in this manifest is not the one in the source code");
        std::printf("  gain without compression, frozen: %.3f and %.3f dB; in these recordings: %.3f and %.3f dB\n",
                    optofit::db(manifest.references[0]), optofit::db(manifest.references[1]),
                    optofit::db(measured[0]), optofit::db(measured[1]));
        optofit::report(optofit::evaluateFrozen(all, manifest));
        return 0;
    }

    const bool fit = command == "fit" || command == "fit-all";

    if (command != "matched" && command != "freeze" && !fit)
        throw std::runtime_error("opto2a: matched, fit, fit-all, freeze or frozen");

    if (fit && (third == "test" || fourth == "test"))
        throw std::runtime_error("opto2a: the cell is never fitted to the test recordings");

    const bool test = command == "matched" && !third.empty() && splitOf(third);
    const std::string roundsText = fit ? third : command == "matched" ? fourth : "";
    const int rounds = roundsText.empty() ? 10 : std::stoi(roundsText);
    optofit::References measured{};
    const auto all = recordings(test, nullptr, &measured);

    std::printf("MATCHED: threshold, ratio and knee%s adjusted to the %s recordings scored here (%d rounds)\n",
                fit ? " and the cell" : "", test ? "test" : "training", rounds);
    const auto values = optofit::match(all, fit, command == "fit-all" || test, rounds, threads);

    if (command == "matched")
        printReport(all, values);

    if (!test)
        optofit::printRecovery(all, values, threads);

    std::printf("values:");
    for (const double v : values.v)
        std::printf(" %.6g", v);
    std::puts("");

    if (command == "freeze")
    {
        optofit::Manifest m;
        m.values = values;
        m.references = measured;
        m.notes["dataset"] = "Optical Dynamic Range Compressors (LA-2A, CL 1B), version 1, DOI 10.34740/kaggle/dsv/8968089";
        m.notes["file"] = jsonString(root + "/train/index.json", "source") + ", SHA-256 " +
                          jsonString(root + "/train/index.json", "source_sha256");
        m.notes["stretch"] = "50 to 108 s of every training recording at Peak Reduction 3 to 10";
        m.notes["method"] = "positions 4, 5, 7, 8, 10: threshold per position, slope and knee per mode, " +
                            std::to_string(rounds) + " rounds; then the thresholds of 3, 6, 9, 8 rounds";
        m.notes["cell"] = "as shipped: dsp::TwoStageOptoParams, fitted to positions 4, 5, 7, 8, 10 of the same stretch";
        m.notes["version"] = fourth.empty() ? "not given" : fourth;
        std::ofstream file(third);
        m.write(file);
        if (!file.flush())
            throw std::runtime_error("cannot write " + third);
        std::printf("written: %s\n", third.c_str());
    }

    return 0;
}
} // namespace

int main(int argc, char** argv)
{
    try
    {
        if (argc < 3)
        {
            std::cerr << "usage: eburklangopto-fit <data/converted> eval|bass|fit [options]\n";
            return 1;
        }

        const std::string root = argv[1];
        const std::string mode = argv[2];

        if (mode == "opto2a")
        {
            return runOpto2a(root, std::vector<std::string>(argv + 3, argv + argc));
        }

        std::string split = "train";
        double seconds = 40.0;
        int threads = 16, iterations = 800;
        dsp::Topology topology = dsp::Topology::FeedForward;
        std::vector<std::string> frozen;
        Params start;

        // --topology net starts from the network's own fit (dsp::NetworkFit), not the
        // feed-forward one; --set still overrides it.
        for (int i = 3; i + 1 < argc; ++i)
            if (std::string(argv[i]) == "--topology" && std::string(argv[i + 1]) == "net")
            {
                start.model = dsp::networkFitModel();
                start.attack = dsp::NetworkFit::attackSeconds;
                start.release = dsp::NetworkFit::releaseSeconds;
                start.datasetOffsetDbu = dsp::NetworkFit::datasetDbuAtZeroDbfs;
            }

        auto startVector = toVector(start);
        bool envelopeOnly = false;
        int traceRow = -1;
        std::string traceFile, jsonFile;

        for (int i = 3; i < argc; ++i)
        {
            const std::string a = argv[i];
            const auto next = [&]
            {
                if (i + 1 >= argc)
                    throw std::runtime_error("missing value after " + a);
                return std::string(argv[++i]);
            };

            if (a == "--topology")
            {
                const auto t = next();
                topology = t == "fb"    ? dsp::Topology::Feedback
                           : t == "net" ? dsp::Topology::Network
                                        : dsp::Topology::FeedForward;
            }
            else if (a == "--split")
                split = next();
            else if (a == "--seconds")
                seconds = std::stod(next());
            else if (a == "--threads")
                threads = std::stoi(next());
            else if (a == "--iterations")
                iterations = std::stoi(next());
            else if (a == "--freeze")
            {
                std::stringstream list(next());
                std::string name;

                while (std::getline(list, name, ','))
                    frozen.push_back(name);
            }
            else if (a == "--set")
            {
                const auto kv = next();
                const auto eq = kv.find('=');
                const auto it = std::find(parameterNames.begin(), parameterNames.end(),
                                          kv.substr(0, eq));

                if (eq == std::string::npos || it == parameterNames.end())
                    throw std::runtime_error("bad --set " + kv);

                startVector[static_cast<std::size_t>(it - parameterNames.begin())] =
                    std::stod(kv.substr(eq + 1));
            }
            else if (a == "--law")
                useScaleLaw = next() == "scale";
            else if (a == "--loss")
                envelopeOnly = next() == "envelope";
            else if (a == "--trace")
            {
                traceRow = std::stoi(next());
                traceFile = next();
            }
            else if (a == "--json")
                jsonFile = next();
            else
                throw std::runtime_error("unknown option " + a);
        }

        NpyArray x, y;
        auto rows = loadRows(root, split, x, y);
        const auto samples = static_cast<long>(seconds * sampleRate);
        setReferenceGains(rows, samples);

        FinePlaces places;
        places.onsets = fine::findOnsets(rows.front().x, std::min(samples, rows.front().length));

        if (split == "train" && seconds >= 40.0)
            places.sweep = fine::sweepWindows(rows.front().x);

        std::printf("%s, %zu rows, %.0f s each, topology %s\n", split.c_str(), rows.size(),
                    seconds,
                    topology == dsp::Topology::Feedback  ? "feedback"
                    : topology == dsp::Topology::Network ? "network"
                                                         : "feed-forward");

        if (traceRow >= 0)
        {
            std::ofstream out(traceFile);
            out << "seconds,input_dbfs,measured_gain_db,model_gain_db\n";
            const auto p = fromVector(startVector, topology);
            const auto& row = rows.at(static_cast<std::size_t>(traceRow));
            const auto s = evaluateRow(row, p, samples, {}, &out);
            std::printf("trace of row %d written to %s (RMS %s)\n", traceRow,
                        traceFile.c_str(), optofit::text(s.rms(), "%.3f dB").c_str());
            return 0;
        }

        if (mode == "eval")
        {
            const auto p = fromVector(startVector, topology);
            printParams(p);
            const auto scores = evaluateAll(rows, p, samples, threads, places);
            printTable(rows, scores);
            printFine(p, fineTotals(rows, scores));
            std::printf("TOTAL RMS %s\n", optofit::text(totalRms(scores)).c_str());
            if (!jsonFile.empty())
                writeJson(jsonFile, evalJson(rows, scores, p, totalRms(scores)));
            return 0;
        }

        if (mode == "bass")
        {
            if (places.sweep.empty())
                throw std::runtime_error("bass needs --split train and --seconds 40 or more");

            runBass(rows, fromVector(startVector, topology), samples, threads, places, jsonFile);
            return 0;
        }

        if (mode != "fit")
            throw std::runtime_error("mode must be eval, bass or fit");

        // Free parameters in log space. The scale law and the per-index times exclude each other.
        const std::vector<const char*> perIndex{"a0", "a2", "a4", "r0", "r2", "r4"};
        const std::vector<const char*> scales{"ka", "kr"};

        for (const char* name : useScaleLaw ? perIndex : scales)
            frozen.emplace_back(name);

        // The static curve and the network's parameters belong to different topologies.
        const std::vector<const char*> staticCurve{"knee", "s2", "sb"};
        const std::vector<const char*> networkOnly{"gamma", "rr2", "rr6", "rr10", "vk"};
        const std::vector<const char*> decibelTiming{"neg", "rk"};

        for (const char* name : topology == dsp::Topology::Network ? staticCurve : networkOnly)
            frozen.emplace_back(name);

        if (topology == dsp::Topology::Network)
            for (const char* name : decibelTiming)
                frozen.emplace_back(name);

        if (!envelopeOnly && places.sweep.empty())
            throw std::runtime_error("--loss all needs --split train and --seconds 40 or more");

        std::vector<std::size_t> free;

        for (std::size_t i = 0; i < parameterNames.size(); ++i)
            if (std::find(frozen.begin(), frozen.end(), parameterNames[i]) == frozen.end())
                free.push_back(i);

        const auto expand = [&](const std::vector<double>& logFree)
        {
            auto v = startVector;

            for (std::size_t k = 0; k < free.size(); ++k)
                v[free[k]] = std::exp(logFree[k]);

            return v;
        };

        std::vector<double> logStart;

        for (auto i : free)
            logStart.push_back(std::log(startVector[i]));

        long evaluations = 0;
        const auto loss = [&](const std::vector<double>& logFree)
        {
            ++evaluations;
            const auto v = expand(logFree);

            // Keep the physics sane: the slow trap must be slower than the release, the low-pass
            // inside 20 kHz, the fraction below 1.
            if (v[8] > 1.0 || v[10] > 20000.0 || v[10] < 200.0)
                return 1.0e9;

            // The Ratio rheostat is 10 kOhm; the cell exponent stays physical.
            if (topology == dsp::Topology::Network &&
                (v[18] > 10.0e3 || v[19] > 10.0e3 || v[20] > 10.0e3 || v[17] < 0.2 || v[17] > 3.0))
                return 1.0e9;

            // The rectifier's halves are nearly equal, and "negative" is the weaker one.
            if (v[22] < 0.7 || v[22] > 1.0)
                return 1.0e9;

            const auto params = fromVector(v, topology);
            const auto scores = evaluateAll(rows, params, samples, threads, places);
            const double envelope = totalRms(scores).value_or(std::numeric_limits<double>::infinity());

            if (envelopeOnly)
                return envelope;

            // Weights: the envelope error stays the largest term (about 1 dB); the bass and onset
            // terms come to about a quarter and half of it. The last two only act as limits.
            const auto detail = fineTotals(rows, scores);
            const bool isFeedForward = topology == dsp::Topology::FeedForward;
            const double steady =
                isFeedForward ? 3.0 * std::max(0.0, steadyToneError(params) - 0.6) : 0.0;
            const double calibration =
                isFeedForward
                    ? 2.0 * std::max(0.0, std::log(5.5 / manualCalibrationSeconds(params)))
                    : 0.0;
            return std::hypot(std::hypot(envelope, 0.6 * detail.balanced, 0.25 * detail.onsetDb.value_or(0.0)),
                              steady, calibration);
        };

        const auto best = nelderMead(loss, logStart, 0.3, iterations);
        const auto p = fromVector(expand(best), topology);
        std::printf("fit done after %ld evaluations\n", evaluations);
        printParams(p);
        const auto scores = evaluateAll(rows, p, samples, threads, places);
        printTable(rows, scores);
        printFine(p, fineTotals(rows, scores));
        std::printf("TOTAL RMS %s\n", optofit::text(totalRms(scores)).c_str());

        std::printf("as options:");

        for (std::size_t i = 0; i < parameterNames.size(); ++i)
            std::printf(" --set %s=%.6g", parameterNames[i].c_str(), toVector(p)[i]);

        std::printf("\n");
        return 0;
    }
    catch (const std::exception& e)
    {
        std::cerr << "error: " << e.what() << '\n';
        return 1;
    }
}
