#include "timer/models.h"

#include "timer/capturetime.h"
#include "timer/py.h"

#include <QDate>
#include <QDateTime>
#include <QTimeZone>

namespace ghostrun::timer {

namespace {

Error invalid(const QString &field, const Value &value)
{
    return Error(QStringLiteral("%1 has an invalid value: %2").arg(field, py::repr(&value)));
}

Result<const Value *> required(const Mapping &data, const QString &key)
{
    const Value *v = data.get(key);
    if (v == nullptr) {
        return fail(QStringLiteral("'%1'").arg(key));
    }
    return v;
}

Result<QString> stringField(const Mapping &data, const QString &key)
{
    auto v = required(data, key);
    if (!v) {
        return std::unexpected(v.error());
    }
    auto s = py::toStr(**v);
    if (!s) {
        return std::unexpected(invalid(key, **v));
    }
    return *s;
}

/// Missing, null and empty are nothing.
Result<std::optional<QString>> optionalText(const Mapping &data, const QString &key)
{
    const Value *v = data.get(key);
    if (v == nullptr || v->isNull() || (v->isString() && v->asString()->isEmpty())) {
        return std::optional<QString>();
    }
    auto s = py::toStr(*v);
    if (!s) {
        return std::unexpected(invalid(key, *v));
    }
    return s;
}

} // namespace

Result<Course> Course::fromValue(const Value &value)
{
    const Mapping *data = value.asMapping();
    if (data == nullptr) {
        return std::unexpected(invalid(QStringLiteral("course"), value));
    }
    auto count = required(*data, QStringLiteral("sector_count"));
    if (!count) {
        return std::unexpected(count.error());
    }
    Course c;
    auto id = stringField(*data, QStringLiteral("id"));
    if (!id) {
        return std::unexpected(id.error());
    }
    auto name = stringField(*data, QStringLiteral("name"));
    if (!name) {
        return std::unexpected(name.error());
    }
    auto n = py::toInt(**count);
    if (!n) {
        return std::unexpected(invalid(QStringLiteral("sector_count"), **count));
    }
    c.id = *id;
    c.name = *name;
    c.sectorCount = *n;
    return c;
}

Value Course::toValue() const
{
    Mapping m;
    m.insert(QStringLiteral("id"), id);
    m.insert(QStringLiteral("name"), name);
    m.insert(QStringLiteral("sector_count"), sectorCount);
    return m;
}

RunRecord RunRecord::make(
    QString id, QString courseId, QString date, QString filename, double sourceFps, MarkerFrames markerFrames)
{
    RunRecord r;
    r.id = std::move(id);
    r.courseId = std::move(courseId);
    r.date = std::move(date);
    r.filename = std::move(filename);
    r.sourceFps = sourceFps;
    r.markerFrames = std::move(markerFrames);
    return r;
}

Result<RunRecord> RunRecord::fromValue(const Value &value)
{
    const Mapping *data = value.asMapping();
    if (data == nullptr) {
        return std::unexpected(invalid(QStringLiteral("run"), value));
    }
    RunRecord r;

    if (const Value *d = data->get(u"date"); d != nullptr && py::truthy(*d)) {
        auto s = py::toStr(*d);
        if (!s) {
            return std::unexpected(invalid(QStringLiteral("date"), *d));
        }
        r.date = *s;
    } else {
        r.date = localToday();
    }

    auto capture = capture_time::normalizeValue(data->get(u"capture_time"));
    if (!capture) {
        return std::unexpected(capture.error());
    }
    r.captureTime = *capture;
    auto source = optionalText(*data, QStringLiteral("capture_time_source"));
    if (!source) {
        return std::unexpected(source.error());
    }
    r.captureTimeSource = *source;
    if (!r.captureTime) {
        auto fallback = capture_time::fromDate(r.date);
        if (!fallback) {
            return std::unexpected(fallback.error());
        }
        r.captureTime = *fallback;
        if (!r.captureTimeSource) {
            r.captureTimeSource = QString::fromLatin1(capture_time::DateFallbackSource);
        }
    }

    auto fps = required(*data, QStringLiteral("source_fps"));
    if (!fps) {
        return std::unexpected(fps.error());
    }
    auto frames = required(*data, QStringLiteral("marker_frames"));
    if (!frames) {
        return std::unexpected(frames.error());
    }
    const Mapping *framesMap = (*frames)->asMapping();
    if (framesMap == nullptr) {
        return std::unexpected(invalid(QStringLiteral("marker_frames"), **frames));
    }
    for (const auto &[k, v] : framesMap->items()) {
        auto name = py::toStr(k);
        if (!name) {
            return std::unexpected(invalid(QStringLiteral("marker_frames"), k));
        }
        auto frame = py::toInt(v);
        if (!frame) {
            return std::unexpected(invalid(QStringLiteral("marker_frames"), v));
        }
        r.markerFrames[*name] = *frame;
    }

    if (const Value *m = data->get(u"metadata"); m != nullptr && py::truthy(*m)) {
        if (m->asMapping() == nullptr) {
            return std::unexpected(invalid(QStringLiteral("metadata"), *m));
        }
        r.metadata = *m->asMapping();
    }

    auto id = stringField(*data, QStringLiteral("id"));
    if (!id) {
        return std::unexpected(id.error());
    }
    r.id = *id;
    auto course = stringField(*data, QStringLiteral("course_id"));
    if (!course) {
        return std::unexpected(course.error());
    }
    r.courseId = *course;
    if (const Value *f = data->get(u"filename"); f != nullptr && py::truthy(*f)) {
        auto s = py::toStr(*f);
        if (!s) {
            return std::unexpected(invalid(QStringLiteral("filename"), *f));
        }
        r.filename = *s;
    }
    auto fpsValue = py::toFloat(**fps);
    if (!fpsValue) {
        return std::unexpected(invalid(QStringLiteral("source_fps"), **fps));
    }
    r.sourceFps = *fpsValue;
    for (auto [key, field] :
        { std::pair { u"source_path", &RunRecord::sourcePath }, std::pair { u"clip_id", &RunRecord::clipId },
            std::pair { u"fingerprint", &RunRecord::fingerprint } }) {
        auto text = optionalText(*data, QString::fromUtf16(key));
        if (!text) {
            return std::unexpected(text.error());
        }
        r.*field = *text;
    }
    const Value *committed = data->get(u"committed");
    r.committed = committed == nullptr || py::truthy(*committed);
    const Value *ignored = data->get(u"ignored");
    r.ignored = ignored != nullptr && py::truthy(*ignored);
    auto committedAt = optionalText(*data, QStringLiteral("committed_at"));
    if (!committedAt) {
        return std::unexpected(committedAt.error());
    }
    r.committedAt = *committedAt;
    return r;
}

Value RunRecord::toValue() const
{
    Mapping m;
    m.insert(QStringLiteral("id"), id);
    m.insert(QStringLiteral("course_id"), courseId);
    m.insert(QStringLiteral("date"), date);
    m.insert(QStringLiteral("filename"), filename);
    m.insert(QStringLiteral("source_fps"), sourceFps);
    m.insert(QStringLiteral("committed"), committed);
    m.insert(QStringLiteral("ignored"), ignored);
    Mapping frames;
    for (const auto &[name, frame] : markerFrames) {
        frames.insert(name, frame);
    }
    m.insert(QStringLiteral("marker_frames"), std::move(frames));
    const std::pair<const char16_t *, const std::optional<QString> *> optional[] = {
        { u"capture_time", &captureTime },
        { u"capture_time_source", &captureTimeSource },
        { u"source_path", &sourcePath },
        { u"clip_id", &clipId },
        { u"fingerprint", &fingerprint },
        { u"committed_at", &committedAt },
    };
    for (const auto &[key, value] : optional) {
        if (value->has_value() && !(*value)->isEmpty()) {
            m.insert(QString::fromUtf16(key), **value);
        }
    }
    if (!metadata.isEmpty()) {
        m.insert(QStringLiteral("metadata"), metadata);
    }
    return m;
}

QString localToday()
{
    return QDate::currentDate().toString(Qt::ISODate);
}

QString utcTimestamp()
{
    return QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyy-MM-dd'T'HH:mm:ss'Z'"));
}

} // namespace ghostrun::timer
