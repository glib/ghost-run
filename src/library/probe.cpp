#include "library/probe.h"

#include <QProcess>
#include <algorithm>
#include <cerrno>
#include <limits>

namespace ghostrun::library {

double MediaInfo::fps() const
{
    return static_cast<double>(fpsNum) / static_cast<double>(std::max<std::uint32_t>(fpsDen, 1));
}

Json toJson(const MediaInfo &v)
{
    return Json(Json::Object {
        {QStringLiteral("codec"), v.codec},
        {QStringLiteral("width"), v.width},
        {QStringLiteral("height"), v.height},
        {QStringLiteral("fps_num"), v.fpsNum},
        {QStringLiteral("fps_den"), v.fpsDen},
        {QStringLiteral("frames"), orNull(v.frames)},
        {QStringLiteral("duration_seconds"), orNull(v.durationSeconds)},
        {QStringLiteral("timecode"), orNull(v.timecode)},
        {QStringLiteral("rotation"), static_cast<std::int64_t>(v.rotation)},
        {QStringLiteral("creation_time"), orNull(v.creationTime)},
        {QStringLiteral("has_audio"), v.hasAudio},
    });
}

namespace {

Result<std::uint32_t> u32Field(const Json &json, const char *key)
{
    const Json *v = json.get(QLatin1StringView(key));
    const auto n = v != nullptr ? v->u64() : std::nullopt;
    if (!n || *n > std::numeric_limits<std::uint32_t>::max()) {
        return fail(QStringLiteral("invalid or missing field `%1`").arg(QLatin1StringView(key)));
    }
    return static_cast<std::uint32_t>(*n);
}

Result<std::optional<QString>> optString(const Json &json, const char *key)
{
    const Json *v = json.get(QLatin1StringView(key));
    if (v == nullptr || v->isNull()) {
        return std::optional<QString>();
    }
    if (auto s = v->string()) {
        return std::optional<QString>(*s);
    }
    return fail(QStringLiteral("invalid type for `%1`").arg(QLatin1StringView(key)));
}

} // namespace

Result<MediaInfo> mediaInfoFromJson(const Json &json)
{
    if (json.object() == nullptr) {
        return fail(QStringLiteral("expected a struct MediaInfo"));
    }
    MediaInfo m;
    const Json *codec = json.get(QLatin1StringView("codec"));
    if (codec == nullptr || !codec->string()) {
        return fail(QStringLiteral("invalid or missing field `codec`"));
    }
    m.codec = *codec->string();
    for (auto [key, out] : {std::pair {"width", &m.width}, std::pair {"height", &m.height},
             std::pair {"fps_num", &m.fpsNum}, std::pair {"fps_den", &m.fpsDen}}) {
        auto n = u32Field(json, key);
        if (!n) {
            return std::unexpected(n.error());
        }
        *out = *n;
    }
    if (const Json *f = json.get(QLatin1StringView("frames")); f != nullptr && !f->isNull()) {
        if (!f->i64()) {
            return fail(QStringLiteral("invalid type for `frames`"));
        }
        m.frames = *f->i64();
    }
    if (const Json *d = json.get(QLatin1StringView("duration_seconds")); d != nullptr && !d->isNull()) {
        if (!d->number()) {
            return fail(QStringLiteral("invalid type for `duration_seconds`"));
        }
        m.durationSeconds = *d->number();
    }
    for (auto [key, out] :
        {std::pair {"timecode", &m.timecode}, std::pair {"creation_time", &m.creationTime}}) {
        auto s = optString(json, key);
        if (!s) {
            return std::unexpected(s.error());
        }
        *out = *s;
    }
    const Json *rotation = json.get(QLatin1StringView("rotation"));
    const auto r = rotation != nullptr ? rotation->i64() : std::nullopt;
    if (!r || *r < std::numeric_limits<std::int32_t>::min()
        || *r > std::numeric_limits<std::int32_t>::max()) {
        return fail(QStringLiteral("invalid or missing field `rotation`"));
    }
    m.rotation = static_cast<std::int32_t>(*r);
    const Json *audio = json.get(QLatin1StringView("has_audio"));
    if (audio == nullptr || !audio->boolean()) {
        return fail(QStringLiteral("invalid or missing field `has_audio`"));
    }
    m.hasAudio = *audio->boolean();
    return m;
}

namespace probe {

namespace {

/// Runs ffprobe; its standard output, or its error text.
Result<QByteArray> ffprobe(const QStringList &args, const QString &cannot)
{
    QProcess p;
    p.start(QStringLiteral("ffprobe"), args);
    if (!p.waitForStarted()) {
        return std::unexpected(context(osError(ENOENT), cannot));
    }
    p.closeWriteChannel();
    p.waitForFinished(-1);
    if (p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
        return fail(QString::fromUtf8(p.readAllStandardError()).trimmed());
    }
    return p.readAllStandardOutput();
}

/// Rust's `str::parse::<u32>`: digits, with one optional leading `+`.
std::optional<std::uint32_t> parseU32(QStringView s)
{
    if (s.startsWith(QLatin1Char('+'))) {
        s = s.mid(1);
    }
    if (s.isEmpty()
        || !std::ranges::all_of(s, [](QChar c) { return c >= QLatin1Char('0') && c <= QLatin1Char('9'); })) {
        return std::nullopt;
    }
    bool ok = false;
    const qulonglong n = s.toULongLong(&ok);
    if (!ok || n > std::numeric_limits<std::uint32_t>::max()) {
        return std::nullopt;
    }
    return static_cast<std::uint32_t>(n);
}

/// Rust's `str::parse::<i64>`: an optional sign and digits.
std::optional<std::int64_t> parseI64(QStringView s)
{
    QStringView digits = s;
    if (digits.startsWith(QLatin1Char('+')) || digits.startsWith(QLatin1Char('-'))) {
        digits = digits.mid(1);
    }
    if (digits.isEmpty() || !std::ranges::all_of(digits, [](QChar c) {
            return c >= QLatin1Char('0') && c <= QLatin1Char('9');
        })) {
        return std::nullopt;
    }
    bool ok = false;
    const qlonglong n = s.toLongLong(&ok);
    return ok ? std::optional<std::int64_t>(n) : std::nullopt;
}

std::optional<double> number(const Json &v)
{
    const auto s = v.string();
    if (!s) {
        return std::nullopt;
    }
    bool ok = false;
    const double d = s->toDouble(&ok);
    return ok ? std::optional<double>(d) : std::nullopt;
}

} // namespace

Result<MediaInfo> probe(const QString &path)
{
    auto out = ffprobe(
        {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-show_entries"),
            QStringLiteral("stream=codec_type,codec_name,width,height,r_frame_rate,nb_frames,duration"
                           ":stream_disposition=attached_pic:stream_tags=timecode,creation_time"
                           ":stream_side_data=rotation:format=duration:format_tags=timecode,creation_time"),
            QStringLiteral("-of"), QStringLiteral("json"), path},
        QStringLiteral("could not run ffprobe (is FFmpeg installed?)"));
    if (!out) {
        return std::unexpected(out.error());
    }
    QString error;
    const auto json = Json::parse(*out, &error);
    if (!json) {
        return fail(error);
    }
    return parse(*json);
}

Result<MediaInfo> parse(const Json &json)
{
    static const Json::Array None;
    const Json::Array *streams = json["streams"].array();
    if (streams == nullptr) {
        streams = &None;
    }
    const auto video = std::ranges::find_if(*streams, [](const Json &s) {
        return s["codec_type"].string() == QLatin1String("video")
            && s["disposition"]["attached_pic"].i64() != 1;
    });
    if (video == streams->end()) {
        return fail(QStringLiteral("no video stream"));
    }
    const Json &v = *video;
    std::optional<std::pair<std::uint32_t, std::uint32_t>> rate;
    if (const auto r = v["r_frame_rate"].string()) {
        if (const qsizetype slash = r->indexOf(QLatin1Char('/')); slash >= 0) {
            const auto n = parseU32(QStringView(*r).left(slash));
            const auto d = parseU32(QStringView(*r).mid(slash + 1));
            if (n && d && *n > 0 && *d > 0) {
                rate = {*n, *d};
            }
        }
    }
    if (!rate) {
        return fail(QStringLiteral("no frame rate"));
    }
    const auto tag = [&](const char *key) -> std::optional<QString> {
        if (auto s = v["tags"][key].string()) {
            return s;
        }
        return json["format"]["tags"][key].string();
    };
    std::int64_t rotation = 0;
    if (const Json::Array *side = v["side_data_list"].array()) {
        for (const Json &d : *side) {
            if (const auto r = d["rotation"].i64()) {
                rotation = *r;
                break;
            }
        }
    }
    const auto width = v["width"].u64();
    if (!width) {
        return fail(QStringLiteral("no width"));
    }
    const auto height = v["height"].u64();
    if (!height) {
        return fail(QStringLiteral("no height"));
    }
    MediaInfo m;
    m.codec = v["codec_name"].string().value_or(QString());
    // `as u32`: the low bits.
    m.width = static_cast<std::uint32_t>(*width);
    m.height = static_cast<std::uint32_t>(*height);
    m.fpsNum = rate->first;
    m.fpsDen = rate->second;
    if (const auto n = v["nb_frames"].string()) {
        m.frames = parseI64(*n);
    }
    m.durationSeconds = number(v["duration"]);
    if (!m.durationSeconds) {
        m.durationSeconds = number(json["format"]["duration"]);
    }
    m.timecode = tag("timecode");
    m.rotation = static_cast<std::int32_t>(rotation);
    m.creationTime = tag("creation_time");
    m.hasAudio = std::ranges::any_of(
        *streams, [](const Json &s) { return s["codec_type"].string() == QLatin1String("audio"); });
    return m;
}

Result<std::int64_t> countFrames(const QString &path)
{
    auto out = ffprobe(
        {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-select_streams"),
            QStringLiteral("v:0"), QStringLiteral("-count_packets"), QStringLiteral("-show_entries"),
            QStringLiteral("stream=nb_read_packets"), QStringLiteral("-of"), QStringLiteral("csv=p=0"), path},
        QStringLiteral("could not run ffprobe"));
    if (!out) {
        return std::unexpected(out.error());
    }
    QString text = QString::fromUtf8(*out).trimmed();
    while (text.endsWith(QLatin1Char(','))) {
        text.chop(1);
    }
    if (auto n = parseI64(text)) {
        return *n;
    }
    return fail(QStringLiteral("ffprobe gave no frame count"));
}

Result<std::int64_t> frames(const QString &path, const MediaInfo &info)
{
    if (info.frames) {
        return *info.frames;
    }
    return countFrames(path);
}

} // namespace probe

} // namespace ghostrun::library
