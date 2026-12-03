#include "align/align.h"

#include <algorithm>
#include <cmath>
#include <compare>
#include <limits>
#include <optional>
#include <unordered_map>

namespace ghostrun::align {

namespace {

/// Coarse alignment works on about this many frames a second.
constexpr double CoarseRate = 10.0;
/// The steepest speed difference allowed between the two runs.
constexpr std::size_t MaxSlope = 3;
/// Reference footage kept either side of Start and Finish (seconds).
constexpr double Context = 1.0;
/// How far from the coarse estimate a marker may move (seconds, each way).
constexpr double Search = 0.5;
/// Frames compared around a marker to refine it (seconds, each way).
constexpr double Window = 0.25;
/// Passes of `subsequenceDtw` at most; it usually settles in three or four.
constexpr std::size_t MaxPasses = 12;

constexpr float Inf = std::numeric_limits<float>::infinity();

/// Frames skipped between coarse samples, for about `CoarseRate` a second.
std::size_t step(double fps)
{
    const double s = std::round(fps / CoarseRate);
    return std::max<std::size_t>(s > 0 ? std::size_t(s) : 0, 1);
}

void normalize(float *v, std::size_t n)
{
    float sum = 0.0F;
    for (std::size_t i = 0; i < n; ++i) {
        sum += v[i];
    }
    const float mean = sum / float(std::max<std::size_t>(n, 1));
    for (std::size_t i = 0; i < n; ++i) {
        v[i] -= mean;
    }
    float squares = 0.0F;
    for (std::size_t i = 0; i < n; ++i) {
        squares += v[i] * v[i];
    }
    const float norm = std::sqrt(squares);
    if (norm > 1e-3F) {
        for (std::size_t i = 0; i < n; ++i) {
            v[i] /= norm;
        }
    } else {
        std::fill_n(v, n, 0.0F); // a flat frame matches nothing
    }
}

float dot(const float *a, const float *b, std::size_t n)
{
    float sum = 0.0F;
    for (std::size_t i = 0; i < n; ++i) {
        sum += a[i] * b[i];
    }
    return sum;
}

/// Each frame as a zero-mean, unit-length vector, so `1 − a·b` compares
/// pictures regardless of brightness and contrast.
struct Descriptors {
    std::size_t dim = 0;
    std::vector<float> values;

    /// The frames at `indices`, shrunk by `shrink` each way.
    Descriptors(const Frames &frames, const std::vector<std::size_t> &indices, std::size_t shrink)
    {
        const std::size_t w = frames.width / shrink;
        const std::size_t h = frames.height / shrink;
        dim = w * h;
        values.reserve(indices.size() * dim);
        for (const std::size_t i : indices) {
            const std::uint8_t *src = frames.frame(i);
            const std::size_t start = values.size();
            for (std::size_t y = 0; y < h; ++y) {
                for (std::size_t x = 0; x < w; ++x) {
                    std::uint32_t sum = 0;
                    for (std::size_t dy = 0; dy < shrink; ++dy) {
                        for (std::size_t dx = 0; dx < shrink; ++dx) {
                            sum += src[(y * shrink + dy) * frames.width + x * shrink + dx];
                        }
                    }
                    values.push_back(float(sum) / float(shrink * shrink));
                }
            }
            normalize(values.data() + start, dim);
        }
    }

    [[nodiscard]] std::size_t size() const { return values.size() / std::max<std::size_t>(dim, 1); }
    [[nodiscard]] const float *get(std::size_t i) const { return values.data() + i * dim; }
    /// 0 for the same picture, about 1 for unrelated ones, 2 for opposites.
    [[nodiscard]] float distance(std::size_t i, const Descriptors &other, std::size_t j) const
    {
        return 1.0F - dot(get(i), other.get(j), dim);
    }
};

/// Full-size frame descriptors, made when first asked for.
struct FineFrames {
    const Frames *frames;
    std::unordered_map<std::size_t, std::vector<float>> made;

    [[nodiscard]] std::size_t size() const { return frames->size(); }
    const std::vector<float> &get(std::size_t i)
    {
        auto it = made.find(i);
        if (it == made.end()) {
            const std::size_t n = frames->width * frames->height;
            std::vector<float> v(n);
            const std::uint8_t *src = frames->frame(i);
            for (std::size_t k = 0; k < n; ++k) {
                v[k] = float(src[k]);
            }
            normalize(v.data(), n);
            it = made.emplace(i, std::move(v)).first;
        }
        return it->second;
    }
};

float fineDistance(FineFrames &a, std::size_t i, FineFrames &b, std::size_t j)
{
    const std::vector<float> &x = a.get(i);
    const std::vector<float> &y = b.get(j);
    return 1.0F - dot(x.data(), y.data(), std::min(x.size(), y.size()));
}

using Path = std::vector<std::pair<std::size_t, std::size_t>>;

/// One pass of `subsequenceDtw`: the path with the lowest total of
/// `local − lambda` over its weight, with its mean `local`.
std::pair<Path, double> dtwPass(const std::vector<float> &local, std::size_t n, std::size_t m, float lambda)
{
    const std::size_t k = MaxSlope;
    auto d = [&](std::size_t i, std::size_t j) { return local[i * m + j] - lambda; };
    // Steps: 0 = start of the path (row 0); 1..=k: (1, s); k+1..=2k-1: (s, 1) for s in 2..=k.
    std::vector<std::uint8_t> back(n * m, 0);
    // Rolling rows (the last k + 1) of the cost so far and the path's start column.
    std::vector<std::vector<float>> cost(k + 1, std::vector<float>(m, Inf));
    std::vector<std::vector<std::uint32_t>> start(k + 1, std::vector<std::uint32_t>(m, 0));
    for (std::size_t i = 0; i < n; ++i) {
        const std::size_t row = i % (k + 1);
        for (std::size_t j = 0; j < m; ++j) {
            const float here = d(i, j);
            if (i == 0) {
                cost[row][j] = 2.0F * here;
                start[row][j] = std::uint32_t(j);
                continue;
            }
            float bestCost = Inf;
            std::uint8_t bestStep = 0;
            std::uint32_t bestStart = 0;
            // (1, s): one reference sample, s clip samples.
            const std::size_t prev = (i - 1) % (k + 1);
            for (std::size_t s = 1; s <= k; ++s) {
                if (j < s) {
                    break;
                }
                float skipped = 0.0F;
                for (std::size_t t = 1; t < s; ++t) {
                    skipped += d(i, j - t);
                }
                const float c = cost[prev][j - s] + skipped + 2.0F * here;
                if (c < bestCost) {
                    bestCost = c;
                    bestStep = std::uint8_t(s);
                    bestStart = start[prev][j - s];
                }
            }
            // (s, 1): s reference samples, one clip sample.
            for (std::size_t s = 2; s <= k; ++s) {
                if (i < s || j < 1) {
                    break;
                }
                const std::size_t from = (i - s) % (k + 1);
                float skipped = 0.0F;
                for (std::size_t t = 1; t < s; ++t) {
                    skipped += d(i - t, j);
                }
                const float c = cost[from][j - 1] + skipped + 2.0F * here;
                if (c < bestCost) {
                    bestCost = c;
                    bestStep = std::uint8_t(k + s - 1);
                    bestStart = start[from][j - 1];
                }
            }
            cost[row][j] = bestCost;
            back[i * m + j] = bestStep;
            start[row][j] = bestStart;
        }
    }

    const std::size_t last = (n - 1) % (k + 1);
    auto weight = [&](std::size_t j) { return double(2 + (n - 1) + (j - start[last][j])); };
    // Lowest total of `local − lambda`; with lambda = 0 (the first pass),
    // the lowest mean of the paths found.
    auto score = [&](std::size_t j) {
        const double c = double(cost[last][j]);
        return lambda == 0.0F ? c / weight(j) : c;
    };
    // The first of equal scores, as Rust's `min_by` keeps (`total_cmp`).
    std::optional<std::size_t> end;
    for (std::size_t j = 0; j < m; ++j) {
        if (!std::isfinite(cost[last][j])) {
            continue;
        }
        if (!end || std::is_lt(std::strong_order(score(j), score(*end)))) {
            end = j;
        }
    }
    const std::size_t e = *end; // a path exists: the clip was checked long enough
    const double mean = double(cost[last][e]) / weight(e) + double(lambda);

    Path path;
    std::size_t i = n - 1;
    std::size_t j = e;
    for (;;) {
        path.emplace_back(i, j);
        const std::size_t b = back[i * m + j];
        if (i == 0 || b == 0) {
            break;
        }
        if (b <= k) {
            for (std::size_t t = 1; t < b; ++t) {
                path.emplace_back(i, j - t);
            }
            i -= 1;
            j -= b;
        } else {
            const std::size_t s = b - k + 1;
            for (std::size_t t = 1; t < s; ++t) {
                path.emplace_back(i - t, j);
            }
            i -= s;
            j -= 1;
        }
    }
    std::reverse(path.begin(), path.end());
    return {std::move(path), mean};
}

/// Aligns all of `r` with the best-matching stretch of `q`.
///
/// Steps move one sample in one sequence and 1..=3 in the other, so neither
/// run can be more than 3× faster than the other. Each step's cost is
/// weighted by the samples it covers in both sequences, so every alignment of
/// `r` with a stretch of `q` is weighted by `len(r) + len(stretch)`, and the
/// best stretch is the one with the lowest cost per unit of weight.
///
/// The lowest *mean* is found exactly (Dinkelbach's method): one pass finds
/// the path with the lowest total of `cost − λ` per unit of weight, λ becomes
/// that path's mean, and passes repeat until no path beats it. Keeping only
/// the lowest *total* into each cell instead favours paths squeezed through
/// the fewest clip samples, so a rider stopping mid-run once made the whole
/// first half of a run be skipped (#27).
///
/// Returns the path as (r index, q index) cells, and the mean cost along it.
std::pair<Path, double> subsequenceDtw(const Descriptors &r, const Descriptors &q)
{
    const std::size_t n = r.size();
    const std::size_t m = q.size();
    std::vector<float> local(n * m);
    for (std::size_t i = 0; i < n; ++i) {
        for (std::size_t j = 0; j < m; ++j) {
            local[i * m + j] = r.distance(i, q, j);
        }
    }
    float lambda = 0.0F;
    std::optional<std::pair<Path, double>> best;
    for (std::size_t pass = 0; pass < MaxPasses; ++pass) {
        auto [path, mean] = dtwPass(local, n, m, lambda);
        if (best && mean >= best->second - 1e-6) {
            break;
        }
        lambda = float(mean);
        best = std::pair(std::move(path), mean);
    }
    return std::move(*best);
}

/// The alignment as a function: reference sample (fractional) → clip sample.
struct PathCurve {
    /// Mean clip sample matched to each reference sample.
    std::vector<double> points;

    PathCurve(const Path &path, std::size_t n)
    {
        std::vector<std::pair<double, std::uint32_t>> sums(n, {0.0, 0});
        for (const auto &[i, j] : path) {
            sums[i].first += double(j);
            sums[i].second += 1;
        }
        points.reserve(n);
        for (const auto &[s, c] : sums) {
            points.push_back(s / double(std::max<std::uint32_t>(c, 1)));
        }
    }

    [[nodiscard]] double clamp(double x) const { return std::clamp(x, 0.0, double(points.size() - 1)); }

    [[nodiscard]] double at(double x) const
    {
        x = clamp(x);
        const auto lo = std::size_t(std::floor(x));
        const double frac = x - std::trunc(x);
        const std::size_t hi = std::min(lo + 1, points.size() - 1);
        return points[lo] * (1.0 - frac) + points[hi] * frac;
    }
};

/// Rust's `f64::round() as i64` (half away from zero, saturating).
std::int64_t roundI64(double v)
{
    return std::int64_t(std::round(v));
}

/// The clip frame near `estimate` whose surrounding frames best match those
/// around `refFrame`, with `ratio` clip frames per reference frame. Returns it
/// with a confidence: 1 − best score ÷ the median score of the frames searched.
std::pair<std::size_t, double> refine(
    FineFrames &reference, std::size_t refFrame, FineFrames &clip, double estimate, double ratio)
{
    const std::int64_t window = roundI64(Window * reference.frames->fps);
    const std::int64_t search = roundI64(Search * clip.frames->fps);
    const std::int64_t centre = roundI64(estimate);
    const auto clipLen = std::int64_t(clip.size());
    std::vector<std::pair<std::int64_t, double>> scores;
    for (std::int64_t candidate = centre - search; candidate <= centre + search; ++candidate) {
        if (candidate < 0 || candidate >= clipLen) {
            continue;
        }
        double total = 0.0;
        std::uint32_t count = 0;
        for (std::int64_t k = -window; k <= window; ++k) {
            const std::int64_t r = std::int64_t(refFrame) + k;
            const std::int64_t c = candidate + roundI64(double(k) * ratio);
            if (r < 0 || r >= std::int64_t(reference.size()) || c < 0 || c >= clipLen) {
                continue;
            }
            total += double(fineDistance(reference, std::size_t(r), clip, std::size_t(c)));
            count += 1;
        }
        if (count > 0) {
            scores.emplace_back(candidate, total / double(count));
        }
    }
    if (scores.empty()) {
        return {std::size_t(std::clamp<std::int64_t>(centre, 0, clipLen - 1)), 0.0};
    }
    // The first of equal scores, as Rust's `min_by` (`total_cmp`).
    auto best = scores.begin();
    for (auto it = scores.begin(); it != scores.end(); ++it) {
        if (std::is_lt(std::strong_order(it->second, best->second))) {
            best = it;
        }
    }
    std::vector<double> sorted;
    sorted.reserve(scores.size());
    for (const auto &s : scores) {
        sorted.push_back(s.second);
    }
    std::stable_sort(
        sorted.begin(), sorted.end(), [](double a, double b) { return std::is_lt(std::strong_order(a, b)); });
    const double median = sorted[sorted.size() / 2];
    const double confidence = median > 1e-9 ? std::clamp(1.0 - best->second / median, 0.0, 1.0) : 0.0;
    return {std::size_t(best->first), confidence};
}

} // namespace

Result<Alignment> align(
    const Frames &reference, const std::vector<std::pair<QString, std::int64_t>> &markers, const Frames &clip)
{
    if (markers.empty()) {
        return fail(NoMarkers, QStringLiteral("no markers to place"));
    }
    for (const auto &[name, frame] : markers) {
        if (frame < 0 || std::size_t(frame) >= reference.size()) {
            return fail(MarkerOutsideReference,
                QStringLiteral("the reference clip has %1 frames, but marker %2 is at frame %3")
                    .arg(reference.size())
                    .arg(name)
                    .arg(frame));
        }
    }
    const std::int64_t firstFrame = markers.front().second;
    const std::int64_t lastFrame = markers.back().second;

    // Coarse.
    const std::size_t refStep = step(reference.fps);
    const std::size_t clipStep = step(clip.fps);
    const std::int64_t context = roundI64(Context * reference.fps);
    const auto refFrom = std::size_t(std::max<std::int64_t>(firstFrame - context, 0));
    const std::size_t refTo = std::min(std::size_t(lastFrame + context), reference.size() - 1);
    std::vector<std::size_t> refSamples;
    for (std::size_t i = refFrom; i <= refTo; i += refStep) {
        refSamples.push_back(i);
    }
    std::vector<std::size_t> clipSamples;
    for (std::size_t i = 0; i < clip.size(); i += clipStep) {
        clipSamples.push_back(i);
    }
    if (clipSamples.size() * MaxSlope < refSamples.size()) {
        return fail(ClipTooShort, QStringLiteral("the new clip is too short to hold the run"));
    }
    const Descriptors coarseRef(reference, refSamples, 2);
    const Descriptors coarseClip(clip, clipSamples, 2);
    const auto [path, matchCost] = subsequenceDtw(coarseRef, coarseClip);
    const PathCurve curve(path, refSamples.size());

    // Fine: full-size frames, converted only where they're compared.
    FineFrames fineRef {&reference, {}};
    FineFrames fineClip {&clip, {}};
    Alignment result;
    result.matchCost = matchCost;
    result.markers.reserve(markers.size());
    for (const auto &[name, refFrame] : markers) {
        const double x = double(std::size_t(refFrame) - refFrom) / double(refStep);
        const double estimate = curve.at(x) * double(clipStep);
        // Clip frames per reference frame, around this marker.
        const double half = std::max(CoarseRate * Context, 1.0);
        const double slope = (curve.at(x + half) - curve.at(x - half))
            / std::max(curve.clamp(x + half) - curve.clamp(x - half), 1e-9);
        const double ratio = std::clamp(slope * double(clipStep) / double(refStep), 0.2, 5.0);
        const auto [frame, confidence] = refine(fineRef, std::size_t(refFrame), fineClip, estimate, ratio);
        result.markers.push_back({name, std::int64_t(frame), confidence});
    }
    return result;
}

} // namespace ghostrun::align
