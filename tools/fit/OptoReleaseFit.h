// SPDX-FileCopyrightText: 2026 Holtackers
// SPDX-License-Identifier: AGPL-3.0-only

#pragma once

// FIX./2A's photocell (dsp::TwoStageOpto) against recordings of a hardware LA-2A, for lustreopto-fit.
//
// The recordings come from another unit than the CL 1B's, so only the release is wanted from them.
// Everything else stays the plugin's: its detector, fast branch and attenuator. What differs between
// the two units is matched, not modelled: one threshold per dial position, and one ratio and knee per
// mode (Compress, Limit).
//
// Scores, in dB RMS over 10 ms frames:
// - all frames;
// - after drops: frames at least 10 dB quieter than the loudest of the half second before;
// - recovery: the GR left 0.1, 0.45, 1.2 and 2.4 s after the two places where the programme drops and
//   stays quiet, one value per recording. It sees light compression as well as heavy.
// Dial positions 3, 6 and 9 stay out of a fit unless it is told to use all; there only the threshold
// is matched.

#include "dsp/ControlPath.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace optofit
{
namespace dsp = lustreopto::dsp;

inline constexpr double sampleRate = 48000.0;
inline constexpr int frameSamples = 480;
inline constexpr std::array<double, 4> recoverySeconds{0.1, 0.45, 1.2, 2.4};

struct Recording
{
    int position = 0, mode = 0; ///< Peak Reduction 3...10; 0 Compress, 1 Limit
    const float* x = nullptr;
    std::vector<float> level;          ///< the plugin's detector, dBFS
    std::vector<double> input, output; ///< energy per frame
    std::vector<char> scored, afterDrop;
    double reference = 1.0;     ///< output / input energy without compression
    std::vector<double> before; ///< GR (dB) before each drop
    std::vector<std::array<double, 4>> left;
    std::vector<long> dropFrames;
};

/** Everything a fit moves, in one vector: the cell, then ratio slopes, knees and thresholds. */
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

struct Score
{
    double all = 0.0, drops = 0.0, dropsBias = 0.0, recovery = 0.0;
    long frames = 0, dropFrames = 0, recoveries = 0;
    std::vector<std::array<double, 4>> left; ///< as Recording's

    void add(const Score& o)
    {
        all += o.all;
        drops += o.drops;
        dropsBias += o.dropsBias;
        recovery += o.recovery;
        frames += o.frames;
        dropFrames += o.dropFrames;
        recoveries += o.recoveries;
    }

    static double rms(double sum, long n) { return n > 0 ? std::sqrt(sum / static_cast<double>(n)) : 0.0; }
    double allDb() const { return rms(all, frames); }
    double dropsDb() const { return rms(drops, dropFrames); }
    double recoveryDb() const { return rms(recovery, recoveries); }
    double loss() const { return std::hypot(allDb(), dropsDb(), recoveryDb()); }
};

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

/** One stretch of every recording at Peak Reduction 3...10. x, y: rows x samples; z: rows x 2. */
inline std::vector<Recording> load(const float* x, const float* y, const float* z, std::size_t rows,
                                   std::size_t samples, double fromSeconds, double seconds, bool training)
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
    std::array<double, 2> reference{1.0, 1.0};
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

    std::vector<Recording> all;

    for (std::size_t r = 0; r < rows; ++r)
        if (z[2 * r] >= 3.0f)
        {
            Recording one;
            one.position = static_cast<int>(std::lround(z[2 * r]));
            one.mode = z[2 * r + 1] > 0.5f ? 1 : 0;
            one.reference = reference[static_cast<std::size_t>(one.mode)];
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

inline Score evaluate(const Recording& one, const Values& values)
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

        if (one.scored[f])
        {
            const double error = db(output[f]) - db(one.output[f]);
            score.all += error * error;
            ++score.frames;

            if (one.afterDrop[f])
            {
                score.drops += error * error;
                score.dropsBias += error;
                ++score.dropFrames;
            }
        }
    }

    for (std::size_t d = 0; d < one.dropFrames.size(); ++d)
    {
        std::array<double, 4> left{};

        for (std::size_t k = 0; k < left.size(); ++k)
        {
            left[k] = grAround(one.input, output, one.reference,
                               one.dropFrames[d] + std::lround(recoverySeconds[k] * 100.0));
            score.recovery += (left[k] - one.left[d][k]) * (left[k] - one.left[d][k]);
            ++score.recoveries;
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

/** Moves one value at a time, by a factor (thresholds: by dB), with a step of its own that grows on
    success and shrinks on failure. */
inline void search(Values& values, const std::vector<std::size_t>& free, int rounds,
                   const std::function<double(const Values&)>& loss)
{
    std::array<double, Values::count> step{};
    for (std::size_t i = 0; i < step.size(); ++i)
        step[i] = i < Values::thresholds ? 0.1 : 0.5;

    double best = loss(values);

    for (int round = 0; round < rounds; ++round)
    {
        for (const auto i : free)
        {
            bool better = false;

            for (const double direction : {1.0, -1.0})
            {
                auto tried = values;
                if (i < Values::thresholds)
                    tried.v[i] *= std::exp(direction * step[i]);
                else
                    tried.v[i] += direction * step[i];

                if (tried.v[Values::slopes] > 0.985 || tried.v[Values::slopes + 1] > 0.985)
                    continue;

                if (const double e = loss(tried); e < best)
                {
                    best = e;
                    values = tried;
                    better = true;
                    break;
                }
            }

            step[i] *= better ? 1.5 : 0.45;
        }
    }
}

inline void print(const char* title, const Score& s)
{
    std::printf("%-34s all %.4f dB, after drops %.4f dB (mean %+.3f), recovery %.4f dB\n", title, s.allDb(),
                s.dropsDb(), s.dropFrames > 0 ? s.dropsBias / static_cast<double>(s.dropFrames) : 0.0, s.recoveryDb());
}

/** lustreopto-fit <LA-2A data> opto2a eval|fit */
inline int run(std::vector<Recording>& all, bool fit, bool everyPosition, int rounds, int threads)
{
    std::vector<std::size_t> used, heldOut;
    for (std::size_t i = 0; i < all.size(); ++i)
        (all[i].position % 3 == 0 ? heldOut : used).push_back(i);

    Values values;
    const auto statics = [](bool out)
    {
        std::vector<std::size_t> f;
        for (std::size_t p = 3; p <= 10; ++p)
            if ((p % 3 == 0) == out)
                f.push_back(Values::thresholds + p - 3);
        return f;
    };
    const auto lossOver = [&](const std::vector<std::size_t>& which)
    { return [&, which](const Values& v) { return total(evaluateAll(all, v, which, threads)).loss(); }; };

    auto free = statics(false);
    for (std::size_t i = Values::slopes; i < Values::thresholds; ++i)
        free.push_back(i);

    if (everyPosition)
    {
        used.insert(used.end(), heldOut.begin(), heldOut.end());
        const auto more = statics(true);
        free.insert(free.end(), more.begin(), more.end());
    }

    if (fit)
        for (std::size_t i = 0; i < Values::cell; ++i)
            free.push_back(i);

    search(values, free, rounds, lossOver(used));
    print(everyPosition ? "all positions" : "positions 4, 5, 7, 8, 10", total(evaluateAll(all, values, used, threads)));

    if (!everyPosition)
    {
        search(values, statics(true), 8, lossOver(heldOut));
        print("held out: 3, 6, 9", total(evaluateAll(all, values, heldOut, threads)));
    }

    std::vector<std::size_t> each(all.size());
    for (std::size_t i = 0; i < each.size(); ++i)
        each[i] = i;
    const auto scores = evaluateAll(all, values, each, threads);

    std::puts("position mode   before | left after 0.1, 0.45, 1.2, 2.4 s: recorded | model");
    for (int position = 3; position <= 10; ++position)
        for (std::size_t i = 0; i < all.size(); ++i)
            if (all[i].position == position)
                for (std::size_t d = 0; d < scores[i].left.size(); ++d)
                {
                    std::printf("%5d %8s  %5.1f |", position, all[i].mode == 0 ? "Compress" : "Limit", all[i].before[d]);
                    for (const double v : all[i].left[d])
                        std::printf(" %5.2f", v);
                    std::printf(" |");
                    for (const double v : scores[i].left[d])
                        std::printf(" %5.2f", v);
                    std::puts("");
                }

    std::printf("values:");
    for (const double v : values.v)
        std::printf(" %.6g", v);
    std::puts("");
    return 0;
}
} // namespace optofit
