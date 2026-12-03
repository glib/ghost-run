#include "render/job.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <thread>

namespace ghostrun::render {

namespace {

/// The smallest stretch of frames worth its own ffmpeg.
constexpr std::int64_t MinChunkFrames = 120;

/// What every stretch of the overlay is drawn and encoded with.
struct Job {
    const timer::OverlayPayload *payload;
    std::uint32_t width;
    std::uint32_t height;
    FrameRate rate;
    Plan plan;
    Style style;

    static Result<Job> make(const Spec &spec)
    {
        const auto [width, height]
            = spec.source != nullptr ? std::pair(spec.source->width, spec.source->height) : spec.size;
        const FrameRate rate
            = spec.source != nullptr ? spec.source->rate : FrameRate::fromFps(spec.payload->sourceFps);
        if (spec.source != nullptr) {
            if (auto ok = checkFps(spec.payload->sourceFps, rate); !ok) {
                return std::unexpected(ok.error());
            }
        }
        const Plan planned = render::plan(width, height);
        return Job {spec.payload, width, height, rate,
            {std::max<std::size_t>(spec.jobs.value_or(planned.jobs), 1),
                std::max<std::size_t>(spec.threads.value_or(planned.threads), 1)},
            spec.style};
    }

    /// Clip frames `from..=to` into `path`, panel only (ffmpeg pads it out).
    /// Gives up as soon as `stopped()` says so.
    Result<void> encode(const QString &path, const std::optional<QString> &timecode, std::int64_t from,
        std::int64_t to, const std::function<void()> &tick, const std::function<bool()> &stopped) const
    {
        FrameRenderer renderer(*payload, width, height, style);
        QByteArray panel = renderer.blankPanel();
        auto encoder = Encoder::start(
            {path, width, height, renderer.layout().panel, rate, timecode, from, plan.threads});
        if (!encoder) {
            return std::unexpected(encoder.error());
        }
        for (std::int64_t n = from; n <= to; ++n) {
            if (stopped()) {
                // Closing ffmpeg's input ends it; the caller removes what it wrote.
                // Its exit after losing its input says nothing new.
                [[maybe_unused]] const auto closed = encoder->finish();
                return fail(CancelledError, QStringLiteral("stopped"));
            }
            renderer.renderPanel(n, panel);
            if (auto ok = encoder->writeFrame(panel); !ok) {
                return ok;
            }
            if (tick) {
                tick();
            }
        }
        return encoder->finish();
    }

    /// Each `(from, to)` stretch into `path(index)`, all at once; one failing
    /// stops the rest.
    Result<void> encodeAll(const std::vector<std::pair<std::int64_t, std::int64_t>> &bounds,
        const std::function<QString(std::size_t)> &path, const std::function<void()> &tick,
        const std::atomic<bool> &cancel) const
    {
        std::atomic<bool> failed = false;
        auto stopped = [&] {
            return cancel.load(std::memory_order_relaxed) || failed.load(std::memory_order_relaxed);
        };
        std::vector<Result<void>> results(bounds.size());
        {
            std::vector<std::jthread> workers;
            workers.reserve(bounds.size());
            for (std::size_t k = 0; k < bounds.size(); ++k) {
                workers.emplace_back([&, k] {
                    auto r = encode(path(k), std::nullopt, bounds[k].first, bounds[k].second, tick, stopped);
                    if (!r && r.error().kind != CancelledError) {
                        failed.store(true, std::memory_order_relaxed);
                    }
                    results[k] = std::move(r);
                });
            }
        }
        if (cancel.load(std::memory_order_relaxed)) {
            return fail(CancelledError, QStringLiteral("stopped"));
        }
        // The real failure, not the stretches it stopped.
        bool stoppedEarly = false;
        for (auto &r : results) {
            if (!r) {
                if (r.error().kind == CancelledError) {
                    stoppedEarly = true;
                } else {
                    return r;
                }
            }
        }
        if (stoppedEarly) {
            return fail(CancelledError, QStringLiteral("stopped"));
        }
        return {};
    }
};

} // namespace

Result<void> checkFps(double fps, FrameRate rate)
{
    const double actual = rate.fps();
    if (std::abs((fps - actual) / actual) <= 1e-4) {
        return {};
    }
    return fail(FrameRateError,
        QStringLiteral(
            "the run is timed at %1 fps but the clip is %2 fps: the timer would run at the wrong speed")
            .arg(trim(fps), trim(actual)));
}

QString trim(double fps)
{
    QString s = QString::number(fps, 'f', 3);
    while (s.endsWith(QLatin1Char('0'))) {
        s.chop(1);
    }
    while (s.endsWith(QLatin1Char('.'))) {
        s.chop(1);
    }
    return s;
}

QString partialPath(const QString &out)
{
    const QFileInfo info(out);
    return info.dir().filePath(QStringLiteral(".%1.partial.mov").arg(info.completeBaseName()));
}

std::vector<std::pair<std::int64_t, std::int64_t>> split(
    std::int64_t first, std::int64_t count, std::size_t jobs)
{
    const auto n = std::int64_t(std::max<std::size_t>(jobs, 1));
    std::vector<std::pair<std::int64_t, std::int64_t>> bounds;
    bounds.reserve(std::size_t(n));
    for (std::int64_t k = 0; k < n; ++k) {
        bounds.emplace_back(first + count * k / n, first + count * (k + 1) / n - 1);
    }
    return bounds;
}

Result<Report> render(const Spec &spec, const Progress &progress, const std::atomic<bool> &cancel)
{
    auto job = Job::make(spec);
    if (!job) {
        return std::unexpected(job.error());
    }
    const std::int64_t start = spec.payload->startFrame;
    const std::int64_t finish = spec.payload->finishFrame;
    const double fps = spec.payload->sourceFps;
    const std::int64_t first
        = std::max<std::int64_t>(start - std::int64_t(std::round(std::max(spec.preRoll, 0.0) * fps)), 0);
    std::int64_t last = finish + std::int64_t(std::round(std::max(spec.hold, 0.0) * fps));
    if (spec.source != nullptr && spec.source->frames) {
        last = std::max(std::min(last, *spec.source->frames - 1), first);
    }
    Timecode sourceTc;
    if (spec.source != nullptr && spec.source->timecode) {
        auto tc = Timecode::parse(*spec.source->timecode, job->rate);
        if (!tc) {
            return std::unexpected(tc.error());
        }
        sourceTc = *tc;
    }
    const QString timecode = sourceTc.plus(first).format(job->rate);
    const std::int64_t count = last - first + 1;
    Plan plan = job->plan;
    plan.jobs = std::min(plan.jobs, std::size_t(std::max<std::int64_t>(count / MinChunkFrames, 1)));
    job->plan.jobs = plan.jobs;

    QElapsedTimer began;
    began.start();
    std::atomic<std::uint64_t> done = 0;
    const auto total = std::uint64_t(count);
    const std::function<void()> tick = [&] {
        const std::uint64_t n = done.fetch_add(1, std::memory_order_relaxed) + 1;
        if (n % 8 == 0 || n == total) {
            if (progress) {
                progress(n, total);
            }
        }
    };
    const bool sequence = spec.out.contains(QLatin1Char('%'));
    if (sequence) {
        const auto bounds = split(first, count, plan.jobs);
        if (auto ok = job->encodeAll(bounds, [&](std::size_t) { return spec.out; }, tick, cancel); !ok) {
            return std::unexpected(ok.error());
        }
    } else {
        const QString partial = partialPath(spec.out);
        const QString partsDir = partial.chopped(4) + QStringLiteral(".parts");
        Result<void> result;
        if (plan.jobs == 1) {
            result = job->encode(
                partial, timecode, first, last, tick, [&] { return cancel.load(std::memory_order_relaxed); });
        } else if (!QDir().mkpath(partsDir)) {
            return fail(IoError, QStringLiteral("could not create %1").arg(partsDir));
        } else {
            auto part = [&](std::size_t k) {
                return QDir(partsDir).filePath(QStringLiteral("part_%1.mov").arg(k, 3, 10, QLatin1Char('0')));
            };
            const auto bounds = split(first, count, plan.jobs);
            result = job->encodeAll(bounds, part, tick, cancel);
            if (result) {
                QStringList parts;
                for (std::size_t k = 0; k < bounds.size(); ++k) {
                    parts << part(k);
                }
                result = concat(parts, partial, timecode);
            }
        }
        QDir(partsDir).removeRecursively();
        if (!result) {
            QFile::remove(partial);
            return std::unexpected(result.error());
        }
        // rename(2) replaces an existing file, as Rust's fs::rename did.
        if (std::rename(QFile::encodeName(partial).constData(), QFile::encodeName(spec.out).constData())
            != 0) {
            const int e = errno;
            QFile::remove(partial);
            return fail(IoError,
                QStringLiteral("could not write %1: %2 (os error %3)").arg(spec.out, osErrorText(e)).arg(e));
        }
    }
    return Report {
        first, last, timecode, job->width, job->height, job->rate, plan, double(began.nsecsElapsed()) / 1e9};
}

Result<void> still(const Spec &spec, std::int64_t n)
{
    auto job = Job::make(spec);
    if (!job) {
        return std::unexpected(job.error());
    }
    return job->encode(spec.out, std::nullopt, n, n, {}, [] { return false; });
}

} // namespace ghostrun::render
