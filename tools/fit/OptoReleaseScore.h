// SPDX-FileCopyrightText: 2026 Holtackers
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

// FIX./2A's photocell (dsp::TwoStageOpto) against recordings of a hardware LA-2A: loading, scoring and
// the frozen evaluation (docs/VALIDATION.md). Nothing in this file searches or changes a parameter;
// OptoReleaseFit.h does that, and includes this file, never the other way round.
//
// Everything but the photocell stays the plugin's: its detector, fast branch and attenuator. What
// differs between the LA-2A and the CL 1B is described by one threshold per dial position, and one ratio
// and knee per mode (Compress, Limit).
//
// Scores, in dB over 10 ms frames:
// - all frames;
// - after drops: frames at least 10 dB quieter than the loudest of the half second before;
// - recovery: the GR left 0.1, 0.45, 1.2 and 2.4 s after the two places in the training recordings where
//   the programme drops and stays quiet. It sees light compression as well as heavy.

#include "dsp/ControlPath.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <limits>
#include <map>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace optofit
{
namespace dsp = eburklangopto::dsp;

inline constexpr double sampleRate = 48000.0;
inline constexpr int frameSamples = 480;
inline constexpr std::array<double, 4> recoverySeconds{0.1, 0.45, 1.2, 2.4};

/** What is read of a recording: training is music, bass and the two clean drops. */
struct Stretch
{
    double fromSeconds, seconds;
};

inline constexpr Stretch trainingStretch{50.0, 58.0}, testStretch{0.0, 60.0};

struct Recording
{
    int position = 0, mode = 0; ///< Peak Reduction 3...10; 0 Compress, 1 Limit
    double fromSeconds = 0.0;   ///< where this stretch starts in the recording
    const float* x = nullptr;
    std::vector<float> level;          ///< the plugin's detector, dBFS
    std::vector<double> input, output; ///< energy per frame
    std::vector<char> scored, afterDrop;
    double reference = 1.0;     ///< output / input energy without compression
    std::vector<double> before; ///< GR (dB) before each drop
    std::vector<std::array<double, 4>> left;
    std::vector<long> dropFrames;
};

/** Every parameter of the model, in one vector: the cell, then ratio slopes and knees per mode, and
    thresholds per dial position. The defaults are the shipped cell and starting points for the rest. */
struct Values
{
    static constexpr int cell = 10, slopes = cell, knees = cell + 2, thresholds = cell + 4,
                         count = thresholds + 8;
    std::array<double, count> v{};

    Values()
    {
        const dsp::TwoStageOptoParams p;
        v = {p.decaySeconds, p.bound,         p.boundHalf,    p.slowDensity, p.slowCapture,
             p.slowSeconds,  p.quickDensity,  p.quickCapture, p.quickSeconds, p.loopGain,
             0.701,          0.766,           13.1,           14.4,           -15.8,
             -21.6,          -26.6,           -30.7,          -36.1,          -40.4,
             -46.2,          -49.3};
    }

    dsp::TwoStageOptoParams params() const
    {
        return {v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9]};
    }
};

/** A mean over observations, or nothing: without observations there is no error, not an error of 0. */
struct Mean
{
    double sum = 0.0;
    long count = 0;

    void add(double value)
    {
        sum += value;
        ++count;
    }

    void add(const Mean& other)
    {
        sum += other.sum;
        count += other.count;
    }

    std::optional<double> mean() const
    {
        return count > 0 ? std::optional(sum / static_cast<double>(count)) : std::nullopt;
    }

    /** Of added squares. */
    std::optional<double> root() const
    {
        return count > 0 ? std::optional(std::sqrt(sum / static_cast<double>(count))) : std::nullopt;
    }
};

struct Score
{
    Mean all, drops, recovery; ///< squared errors
    Mean dropsBias;
    std::vector<std::array<double, 4>> left; ///< as Recording's

    void add(const Score& o)
    {
        all.add(o.all);
        drops.add(o.drops);
        recovery.add(o.recovery);
        dropsBias.add(o.dropsBias);
    }

    /** What a fit minimises, over the groups that have observations; infinite without any. */
    double loss() const
    {
        double sum = 0.0;
        bool any = false;

        for (const auto* group : {&all, &drops, &recovery})
            if (const auto e = group->root())
            {
                sum += *e * *e;
                any = true;
            }

        return any ? std::sqrt(sum) : std::numeric_limits<double>::infinity();
    }
};

/** One scored frame. */
struct FrameError
{
    int position = 0, mode = 0;
    long frame = 0;
    int sinceDrop = 0; ///< frames since the level dropped; 0 = not after a drop
    double error = 0.0, gr = 0.0, inputDbfs = 0.0, seconds = 0.0; ///< gr: the hardware's
};

/** "0.1234 dB", or "N/A (0 observations)". */
inline std::string text(std::optional<double> value, const char* format = "%.4f dB")
{
    if (!value)
        return "N/A (0 observations)";

    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), format, *value);
    return buffer;
}

/** Element i of a vector, by a signed index. */
template <typename V>
auto& at(V& values, long i) { return values[static_cast<std::size_t>(i)]; }

inline double db(double power) { return 10.0 * std::log10(power + 1.0e-20); }

/** GR (dB) over five frames around one, from input and output energies. */
inline double grAround(const std::vector<double>& in, const std::vector<double>& out, double reference, long frame)
{
    double a = 0.0, b = 0.0;

    for (long f = frame - 2; f <= frame + 2; ++f)
    {
        a += at(in, f);
        b += at(out, f);
    }

    return db(a * reference) - db(b);
}

/** The two clean drops of the training recordings, as frames from their start. */
inline const std::vector<long>& cleanDrops()
{
    static const std::vector<long> frames{10105, 10526};
    return frames;
}

/** Output / input energy without compression, per mode: the recordings at Peak Reduction 0. */
using References = std::array<double, 2>;

/** One stretch of every recording at Peak Reduction 3...10. x, y: rows x samples; z: rows x 2.
    known: use these references instead of the ones measured here; measured: receives the latter. */
inline std::vector<Recording> load(const float* x, const float* y, const float* z, std::size_t rows,
                                   std::size_t samples, double fromSeconds, double seconds, bool training,
                                   const References* known = nullptr, References* measured = nullptr)
{
    const long first = std::lround(fromSeconds * 100.0);
    const long frames = std::min(std::lround(seconds * 100.0),
                                 static_cast<long>(samples) / frameSamples - first);
    const auto energies = [&](const float* a)
    {
        std::vector<double> e(static_cast<std::size_t>(frames));
        for (long f = 0; f < frames; ++f)
            for (long i = 0; i < frameSamples; ++i)
            {
                const double v = a[(first + f) * frameSamples + i];
                at(e, f) += v * v;
            }
        return e;
    };

    // Without compression: the insertion gain per mode, and faulty frames (off by more than 1 dB).
    References reference{1.0, 1.0};
    std::vector<char> good(static_cast<std::size_t>(frames), 1);

    for (std::size_t r = 0; r < rows; ++r)
    {
        if (z[2 * r] != 0.0f)
            continue;

        const auto in = energies(x + r * samples), out = energies(y + r * samples);
        std::vector<double> gains;
        for (long f = 0; f < frames; ++f)
            if (db(at(in, f) / frameSamples) > -50.0)
                gains.push_back(db(at(out, f)) - db(at(in, f)));
        std::nth_element(gains.begin(), gains.begin() + static_cast<long>(gains.size() / 2), gains.end());
        const double median = gains[gains.size() / 2];
        reference[z[2 * r + 1] > 0.5f ? 1 : 0] = std::pow(10.0, median / 10.0);

        for (long f = 0; f < frames; ++f)
            if (db(at(in, f) / frameSamples) > -60.0 &&
                std::abs(db(at(out, f)) - db(at(in, f)) - median) > 1.0)
                for (long k = std::max(0L, f - 3); k <= std::min(frames - 1, f + 3); ++k)
                    at(good, k) = 0;
    }

    if (measured != nullptr)
        *measured = reference;

    if (known != nullptr)
        reference = *known;

    std::vector<Recording> all;

    for (std::size_t r = 0; r < rows; ++r)
        if (z[2 * r] >= 3.0f)
        {
            Recording one;
            one.position = static_cast<int>(std::lround(z[2 * r]));
            one.mode = z[2 * r + 1] > 0.5f ? 1 : 0;
            one.reference = reference[static_cast<std::size_t>(one.mode)];
            one.fromSeconds = fromSeconds;
            one.x = x + r * samples + first * frameSamples;
            all.push_back(one);
            all.back().output = energies(y + r * samples);
            all.back().input = energies(x + r * samples);
        }

    std::vector<std::thread> workers;

    for (auto& one : all)
        workers.emplace_back(
            [&one, &good, frames, first, training]
            {
                dsp::Detector detector;
                detector.prepare(sampleRate);
                one.level.resize(static_cast<std::size_t>(frames * frameSamples));
                for (std::size_t i = 0; i < one.level.size(); ++i)
                    one.level[i] = static_cast<float>(detector.process(one.x[i]));

                one.scored.assign(static_cast<std::size_t>(frames), 0);
                one.afterDrop.assign(static_cast<std::size_t>(frames), 0);

                for (long f = 100; f < frames; ++f) // the model starts from rest
                {
                    at(one.scored, f) = at(good, f) && db(at(one.input, f) / frameSamples) > -50.0;
                    const auto here = one.input.begin() + f;
                    at(one.afterDrop, f) = *std::max_element(here - 2, here + 1) <
                                           0.1 * *std::max_element(here - 49, here - 1);
                }

                if (training)
                    for (const long drop : cleanDrops())
                    {
                        const long d = drop - first;
                        if (d < 100 || d + 245 >= frames)
                            continue;

                        // The frame in which the level falls most, near the marked place.
                        long fall = d;
                        double steepest = 0.0;
                        for (long f = d - 25; f < d + 45; ++f)
                        {
                            const double step = db(at(one.input, f + 1)) - db(at(one.input, f - 1));
                            if (step < steepest)
                            {
                                steepest = step;
                                fall = f;
                            }
                        }

                        one.before.push_back(grAround(one.input, one.output, one.reference, fall - 5));
                        std::array<double, 4> left{};
                        for (std::size_t k = 0; k < left.size(); ++k)
                            left[k] = grAround(one.input, one.output, one.reference,
                                               fall + std::lround(recoverySeconds[k] * 100.0));
                        one.left.push_back(left);
                        one.dropFrames.push_back(fall);
                    }
            });

    for (auto& w : workers)
        w.join();

    return all;
}

/** Runs the plugin's own stages over one recording. errors: receives every scored frame. */
inline Score evaluate(const Recording& one, const Values& values, std::vector<FrameError>* errors = nullptr)
{
    const auto mode = static_cast<std::size_t>(one.mode);
    const double slope = values.v[Values::slopes + mode], knee = values.v[Values::knees + mode];
    dsp::GainComputer curve;
    curve.set(values.v[static_cast<std::size_t>(Values::thresholds + one.position - 3)], 2.0, knee, slope, 0.0);

    // As ControlPath sets them up, feed-forward.
    const dsp::ModelParams model;
    using HW = dsp::HardwareRanges;
    dsp::TimingNetwork timing;
    timing.setMode(dsp::TimingMode::FixedOpto);
    timing.prepare(sampleRate);
    timing.setReleaseKneeDb(model.releaseKneeDb);
    timing.setOptoParams(values.params());
    timing.setFixedTimes(model.attackTimeConstant(HW::fixedAttackMs * 1.0e-3),
                         model.releaseTimeConstant(HW::fixedReleaseMs * 1.0e-3));
    dsp::OptoCell cell;
    cell.prepare(sampleRate);

    Score score;
    std::vector<double> output(one.input.size());
    int sinceDrop = 0;

    for (std::size_t f = 0; f < output.size(); ++f)
    {
        double energy = 0.0;

        for (std::size_t i = f * frameSamples; i < (f + 1) * frameSamples; ++i)
        {
            const double target = dsp::softCeiling(curve.gainReductionDb(static_cast<double>(one.level[i])),
                                                   dsp::OptoConstants::maxGainReductionDb,
                                                   dsp::OptoConstants::ceilingKneeDb);
            const double y = cell.process(timing.process(target)) * one.x[i];
            energy += y * y;
        }

        output[f] = energy * one.reference;
        sinceDrop = one.afterDrop[f] ? sinceDrop + 1 : 0;

        if (one.scored[f])
        {
            const double error = db(output[f]) - db(one.output[f]);
            score.all.add(error * error);

            if (one.afterDrop[f])
            {
                score.drops.add(error * error);
                score.dropsBias.add(error);
            }

            if (errors != nullptr)
                errors->push_back({one.position, one.mode, static_cast<long>(f), sinceDrop, error,
                                   db(one.input[f] * one.reference) - db(one.output[f]),
                                   db(one.input[f] / frameSamples),
                                   one.fromSeconds + 0.01 * static_cast<double>(f)});
        }
    }

    for (std::size_t d = 0; d < one.dropFrames.size(); ++d)
    {
        std::array<double, 4> left{};

        for (std::size_t k = 0; k < left.size(); ++k)
        {
            left[k] = grAround(one.input, output, one.reference,
                               one.dropFrames[d] + std::lround(recoverySeconds[k] * 100.0));
            score.recovery.add((left[k] - one.left[d][k]) * (left[k] - one.left[d][k]));
        }

        score.left.push_back(left);
    }

    return score;
}

inline std::vector<Score> evaluateAll(const std::vector<Recording>& all, const Values& values,
                                      const std::vector<std::size_t>& which, int threads)
{
    std::vector<Score> scores(which.size());
    std::atomic<std::size_t> next{0};
    std::vector<std::thread> workers;

    for (int t = 0; t < threads; ++t)
        workers.emplace_back(
            [&]
            {
                for (std::size_t i; (i = next++) < which.size();)
                    scores[i] = evaluate(all[which[i]], values);
            });

    for (auto& w : workers)
        w.join();

    return scores;
}

inline Score total(const std::vector<Score>& scores)
{
    Score sum;
    for (const auto& s : scores)
        sum.add(s);
    return sum;
}

inline void print(const char* title, const Score& s)
{
    std::printf("%-34s all %s, after drops %s (mean %s), recovery %s\n", title, text(s.all.root()).c_str(),
                text(s.drops.root()).c_str(), text(s.dropsBias.mean(), "%+.3f").c_str(),
                text(s.recovery.root()).c_str());
}

//==============================================================================
// The report

struct Summary
{
    long count = 0;
    std::optional<double> rms, mean, median, p95, worst; ///< median and p95 of the absolute error
};

inline Summary summarise(std::vector<double> errors)
{
    Summary s;
    s.count = static_cast<long>(errors.size());

    if (errors.empty())
        return s;

    Mean squares, plain;
    for (auto& e : errors)
    {
        squares.add(e * e);
        plain.add(e);
        e = std::abs(e);
    }

    std::sort(errors.begin(), errors.end());
    // The nearest-rank percentile.
    const auto rank = [&](double p)
    { return errors[static_cast<std::size_t>(std::ceil(p * static_cast<double>(errors.size()))) - 1]; };
    s.rms = squares.root();
    s.mean = plain.mean();
    s.median = rank(0.5);
    s.p95 = rank(0.95);
    s.worst = errors.back();
    return s;
}

/** A 95 % interval of the RMS error from drawing whole blocks of 2 s with replacement, the same blocks
    in every recording: neighbouring frames, and the same programme at other settings, aren't
    independent. It covers the choice of programme, not other units. */
inline std::optional<std::array<double, 2>> interval(const std::vector<FrameError>& errors)
{
    std::map<long, Mean> blocks;
    for (const auto& e : errors)
        blocks[e.frame / 200].add(e.error * e.error);

    if (blocks.size() < 5)
        return std::nullopt;

    std::vector<Mean> list;
    for (const auto& [index, block] : blocks)
        list.push_back(block);

    std::vector<double> results;
    unsigned random = 1;
    for (int draw = 0; draw < 4000; ++draw)
    {
        Mean sum;
        for (std::size_t i = 0; i < list.size(); ++i)
        {
            random = random * 1664525u + 1013904223u;
            sum.add(list[static_cast<std::size_t>((static_cast<unsigned long long>(random) * list.size()) >> 32)]);
        }
        results.push_back(*sum.root());
    }

    std::sort(results.begin(), results.end());
    return std::array{results[100], results[3899]};
}

inline void report(const std::vector<FrameError>& errors)
{
    std::printf("%-26s %8s %8s %8s %8s %8s %8s\n", "dB", "frames", "RMS", "mean", "median", "95 %", "largest");

    const auto line = [&](const std::string& name, auto belongs)
    {
        std::vector<double> chosen;
        for (const auto& e : errors)
            if (belongs(e))
                chosen.push_back(e.error);

        const auto s = summarise(std::move(chosen));

        if (s.count == 0)
            std::printf("%-26s N/A (0 observations)\n", name.c_str());
        else
            std::printf("%-26s %8ld %8.3f %+8.3f %8.3f %8.3f %8.3f\n", name.c_str(), s.count, *s.rms, *s.mean,
                        *s.median, *s.p95, *s.worst);
    };

    line("all", [](const FrameError&) { return true; });
    line("after drops", [](const FrameError& e) { return e.sinceDrop > 0; });
    line("Compress", [](const FrameError& e) { return e.mode == 0; });
    line("Limit", [](const FrameError& e) { return e.mode == 1; });

    for (int p = 3; p <= 10; ++p)
        line("Peak Reduction " + std::to_string(p), [p](const FrameError& e) { return e.position == p; });

    constexpr std::array grEdges{-100.0, 1.0, 3.0, 6.0, 10.0, 15.0, 20.0, 100.0};
    for (std::size_t i = 0; i + 1 < grEdges.size(); ++i)
    {
        const double a = grEdges[i], b = grEdges[i + 1];
        const auto name = i == 0 ? std::string("GR below 1 dB")
                          : b > 99.0 ? "GR above 20 dB"
                                     : "GR " + text(a, "%.0f") + " to " + text(b, "%.0f dB");
        line(name, [a, b](const FrameError& e) { return e.gr >= a && e.gr < b; });
    }

    constexpr std::array edges{1, 6, 11, 21, 51};
    for (std::size_t i = 0; i + 1 < edges.size(); ++i)
    {
        const int a = edges[i], b = edges[i + 1];
        line("after a drop, " + std::to_string((a - 1) * 10) + " to " + std::to_string((b - 1) * 10) + " ms",
             [a, b](const FrameError& e) { return e.sinceDrop >= a && e.sinceDrop < b; });
    }

    if (const auto i = interval(errors))
        std::printf("95 %% interval of the RMS over the programme: %.3f to %.3f dB\n", (*i)[0], (*i)[1]);

    auto sorted = errors;
    std::sort(sorted.begin(), sorted.end(),
              [](const FrameError& a, const FrameError& b) { return std::abs(a.error) > std::abs(b.error); });
    std::puts("largest errors (at most one per half second of programme):");
    std::vector<long> shown;
    for (const auto& e : sorted)
    {
        if (std::any_of(shown.begin(), shown.end(), [&](long f) { return std::abs(f - e.frame) < 50; }))
            continue;

        std::printf("  %+.2f dB at %.2f s, Peak Reduction %d %s: input %.1f dBFS, GR %.1f dB, %s\n", e.error,
                    e.seconds, e.position, e.mode == 0 ? "Compress" : "Limit", e.inputDbfs, e.gr,
                    e.sinceDrop > 0 ? (std::to_string(e.sinceDrop * 10) + " ms after a drop").c_str()
                                    : "not after a drop");
        shown.push_back(e.frame);
        if (shown.size() == 5)
            break;
    }
}

//==============================================================================
// Frozen parameters

/** Every number the model needs, found on the training recordings only, with where they came from. */
struct Manifest
{
    std::map<std::string, std::string> notes;
    Values values;
    References references{1.0, 1.0};

    static std::vector<std::string> names()
    {
        std::vector<std::string> n{"decaySeconds", "bound",        "boundHalf",    "slowDensity",  "slowCapture",
                                   "slowSeconds",  "quickDensity", "quickCapture", "quickSeconds", "loopGain",
                                   "slope.compress", "slope.limit", "knee.compress", "knee.limit"};
        for (int p = 3; p <= 10; ++p)
            n.push_back("threshold." + std::to_string(p));
        return n;
    }

    void write(std::ostream& out) const
    {
        out << "# FIX./2A against the LA-2A recordings: parameters found on the training recordings only.\n"
               "# Written by eburklangopto-fit <data> opto2a freeze; read by opto2a frozen. See docs/VALIDATION.md.\n";
        for (const auto& [key, value] : notes)
            out << "note." << key << " = " << value << "\n";

        out.precision(17);
        const auto n = names();
        for (std::size_t i = 0; i < n.size(); ++i)
            out << n[i] << " = " << values.v[i] << "\n";

        out << "reference.compress = " << references[0] << "\nreference.limit = " << references[1] << "\n";
    }

    /** Throws if a value is missing, unknown, given twice or not a number. */
    static Manifest read(std::istream& in)
    {
        Manifest m;
        std::map<std::string, double> found;
        std::string line;

        while (std::getline(in, line))
        {
            if (line.empty() || line[0] == '#')
                continue;

            const auto equals = line.find(" = ");
            if (equals == std::string::npos)
                throw std::runtime_error("manifest: no value in: " + line);

            const auto key = line.substr(0, equals), value = line.substr(equals + 3);

            if (key.rfind("note.", 0) == 0)
            {
                m.notes[key.substr(5)] = value;
                continue;
            }

            std::size_t used = 0;
            const double number = std::stod(value, &used);
            if (used != value.size() || !std::isfinite(number) || !found.emplace(key, number).second)
                throw std::runtime_error("manifest: bad line: " + line);
        }

        const auto take = [&](const std::string& key)
        {
            const auto it = found.find(key);
            if (it == found.end())
                throw std::runtime_error("manifest: missing " + key);
            const double v = it->second;
            found.erase(it);
            return v;
        };

        const auto n = names();
        for (std::size_t i = 0; i < n.size(); ++i)
            m.values.v[i] = take(n[i]);
        m.references = {take("reference.compress"), take("reference.limit")};

        if (!found.empty())
            throw std::runtime_error("manifest: unknown " + found.begin()->first);
        return m;
    }

    /** True if the cell in here is the one the plugin ships. */
    bool isShippedCell() const
    {
        const Values shipped;
        return std::equal(shipped.v.begin(), shipped.v.begin() + Values::cell, values.v.begin());
    }
};

/** The frozen evaluation: these parameters, these recordings, one pass. */
inline std::vector<FrameError> evaluateFrozen(const std::vector<Recording>& all, const Manifest& manifest)
{
    std::vector<std::vector<FrameError>> each(all.size());
    std::vector<std::thread> workers;

    for (std::size_t i = 0; i < all.size(); ++i)
        workers.emplace_back([&, i] { evaluate(all[i], manifest.values, &each[i]); });

    for (auto& w : workers)
        w.join();

    std::vector<FrameError> errors;
    for (const auto& e : each)
        errors.insert(errors.end(), e.begin(), e.end());
    return errors;
}
} // namespace optofit
