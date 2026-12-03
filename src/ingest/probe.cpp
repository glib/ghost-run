#include "ingest/probe.h"

#include <charconv>
#include <cmath>

namespace ghostrun::ingest {

std::optional<double> number(const std::optional<QString> &text)
{
    if (!text) {
        return std::nullopt;
    }
    QByteArray bytes = text->toUtf8();
    // Rust takes one leading '+', which from_chars doesn't.
    if (bytes.startsWith('+')) {
        bytes.remove(0, 1);
        if (bytes.startsWith('-') || bytes.startsWith('+')) {
            return std::nullopt;
        }
    }
    double v = 0;
    const auto r = std::from_chars(bytes.constData(), bytes.constData() + bytes.size(), v);
    if (r.ec != std::errc() || r.ptr != bytes.constData() + bytes.size() || !std::isfinite(v)) {
        return std::nullopt;
    }
    return v;
}

std::optional<double> rate(const QString &text)
{
    const qsizetype slash = text.indexOf(QLatin1Char('/'));
    if (slash < 0) {
        return std::nullopt;
    }
    const auto b = number(text.mid(slash + 1));
    if (!b || *b <= 0.) {
        return std::nullopt;
    }
    const auto a = number(text.left(slash));
    if (!a) {
        return std::nullopt;
    }
    return *a / *b;
}

const Stream *Probe::video() const
{
    for (const Stream &s : streams) {
        if (s.codecType == QLatin1String("video") && s.disposition["attached_pic"].u64().value_or(0) == 0) {
            return &s;
        }
    }
    return nullptr;
}

std::vector<const Stream *> Probe::audio() const
{
    std::vector<const Stream *> out;
    for (const Stream &s : streams) {
        if (s.codecType == QLatin1String("audio")) {
            out.push_back(&s);
        }
    }
    return out;
}

double Probe::duration() const
{
    return number(format["duration"].string()).value_or(0.);
}

std::uint64_t Probe::estimate(std::uint64_t sourceSize) const
{
    double pcm = 0;
    for (const Stream *s : audio()) {
        pcm += duration() * number(s->sampleRate).value_or(192000.)
            * static_cast<double>(s->channels.value_or(8)) * 3.;
    }
    const double v = std::ceil((static_cast<double>(sourceSize) + pcm) * 1.15 + 1024. * 1024.);
    // Rust's saturating `as u64`.
    if (!(v > 0)) {
        return 0;
    }
    if (v >= 18446744073709551616.0) {
        return UINT64_MAX;
    }
    return static_cast<std::uint64_t>(v);
}

QStringList Probe::notices() const
{
    QStringList n;
    if (audio().empty()) {
        n << QStringLiteral("No audio track: video is remuxed without adding audio.");
    }
    const Stream *v = video();
    for (const Stream &s : streams) {
        if (s.codecType != QLatin1String("audio") && (v == nullptr || s.index != v->index)) {
            n << QStringLiteral(
                "Stream %1 (%2/%3) is omitted from the editing copy; preserved in the original.")
                     .arg(s.index)
                     .arg(s.codecType, s.codecName);
        }
    }
    return n;
}

namespace {

Json opt(const std::optional<QString> &v)
{
    return orNull(v);
}

Json opt(const std::optional<std::uint64_t> &v)
{
    return v ? Json(*v) : Json();
}

Json toJson(const Stream &s)
{
    return Json::Object {
        {QStringLiteral("index"), static_cast<std::uint64_t>(s.index)},
        {QStringLiteral("codec_type"), s.codecType},
        {QStringLiteral("codec_name"), s.codecName},
        {QStringLiteral("width"), opt(s.width)},
        {QStringLiteral("height"), opt(s.height)},
        {QStringLiteral("pix_fmt"), opt(s.pixFmt)},
        {QStringLiteral("sample_rate"), opt(s.sampleRate)},
        {QStringLiteral("channels"), opt(s.channels)},
        {QStringLiteral("channel_layout"), opt(s.channelLayout)},
        {QStringLiteral("avg_frame_rate"), opt(s.avgFrameRate)},
        {QStringLiteral("duration"), opt(s.duration)},
        {QStringLiteral("start_time"), opt(s.startTime)},
        {QStringLiteral("disposition"), s.disposition},
        {QStringLiteral("tags"), s.tags},
        {QStringLiteral("side_data_list"), s.sideDataList},
        {QStringLiteral("color_range"), opt(s.colorRange)},
        {QStringLiteral("color_space"), opt(s.colorSpace)},
        {QStringLiteral("color_transfer"), opt(s.colorTransfer)},
        {QStringLiteral("color_primaries"), opt(s.colorPrimaries)},
    };
}

Result<Stream> streamFromJson(const Json &json)
{
    if (json.object() == nullptr) {
        return fail(QStringLiteral("invalid type: expected struct Stream"));
    }
    QString error;
    const auto missing = [&](const char *name) {
        if (error.isEmpty()) {
            error = QStringLiteral("missing field `%1`").arg(QLatin1String(name));
        }
    };
    const auto wrong = [&](const char *name, const char *expected) {
        if (error.isEmpty()) {
            error = QStringLiteral("invalid type for `%1`: expected %2")
                        .arg(QLatin1String(name), QLatin1String(expected));
        }
    };
    const auto text = [&](const char *name) -> std::optional<QString> {
        const Json *v = json.get(QLatin1String(name));
        if (v == nullptr || v->isNull()) {
            return std::nullopt;
        }
        auto s = v->string();
        if (!s) {
            wrong(name, "a string");
        }
        return s;
    };
    const auto count = [&](const char *name) -> std::optional<std::uint64_t> {
        const Json *v = json.get(QLatin1String(name));
        if (v == nullptr || v->isNull()) {
            return std::nullopt;
        }
        auto n = v->u64();
        if (!n) {
            wrong(name, "u64");
        }
        return n;
    };
    Stream s;
    const auto index = count("index");
    if (json.get(u"index") == nullptr) {
        missing("index");
    } else if (!index || *index > UINT32_MAX) {
        wrong("index", "u32");
    } else {
        s.index = static_cast<std::uint32_t>(*index);
    }
    if (auto t = text("codec_type")) {
        s.codecType = *t;
    } else {
        missing("codec_type");
    }
    if (auto t = text("codec_name")) {
        s.codecName = *t;
    }
    s.width = count("width");
    s.height = count("height");
    s.pixFmt = text("pix_fmt");
    s.sampleRate = text("sample_rate");
    s.channels = count("channels");
    s.channelLayout = text("channel_layout");
    s.avgFrameRate = text("avg_frame_rate");
    s.duration = text("duration");
    s.startTime = text("start_time");
    s.disposition = json["disposition"];
    s.tags = json["tags"];
    s.sideDataList = json["side_data_list"];
    s.colorRange = text("color_range");
    s.colorSpace = text("color_space");
    s.colorTransfer = text("color_transfer");
    s.colorPrimaries = text("color_primaries");
    if (!error.isEmpty()) {
        return fail(error);
    }
    return s;
}

} // namespace

Json toJson(const Probe &probe)
{
    Json::Array streams;
    for (const Stream &s : probe.streams) {
        streams.push_back(toJson(s));
    }
    return Json::Object {
        {QStringLiteral("streams"), std::move(streams)}, {QStringLiteral("format"), probe.format}};
}

Result<Probe> probeFromJson(const Json &json)
{
    if (json.object() == nullptr) {
        return fail(QStringLiteral("invalid type: expected struct Probe"));
    }
    const Json *streams = json.get(u"streams");
    if (streams == nullptr) {
        return fail(QStringLiteral("missing field `streams`"));
    }
    if (streams->array() == nullptr) {
        return fail(QStringLiteral("invalid type for `streams`: expected a sequence"));
    }
    Probe p;
    for (const Json &s : *streams->array()) {
        auto stream = streamFromJson(s);
        if (!stream) {
            return std::unexpected(stream.error());
        }
        p.streams.push_back(std::move(*stream));
    }
    p.format = json["format"];
    return p;
}

} // namespace ghostrun::ingest
