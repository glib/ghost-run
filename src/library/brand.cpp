#include "library/brand.h"

#include "base/toml.h"
#include "ingest/paths.h"

#include <QFile>
#include <QFileInfo>

namespace ghostrun::library::brand {

namespace paths = ingest::paths;

namespace {

/// An optional string field; a field of another type fails as serde would.
Result<std::optional<QString>> optString(const Json &table, const char *key, const char *where)
{
    const Json *v = table.get(QLatin1StringView(key));
    if (v == nullptr) {
        return std::optional<QString>();
    }
    if (!v->string()) {
        return fail(QStringLiteral("invalid type for `%1.%2`: expected a string")
                .arg(QLatin1StringView(where), QLatin1StringView(key)));
    }
    return v->string();
}

Result<QString> string(const Json &table, const char *key, const char *where)
{
    GR_LET(v, optString(table, key, where));
    if (!v) {
        return fail(QStringLiteral("missing field `%1` in `%2`")
                .arg(QLatin1StringView(key), QLatin1StringView(where)));
    }
    return *v;
}

/// A table, or an empty one when it's missing (`#[serde(default)]`).
Result<Json> table(const Json &root, const char *key, bool required)
{
    const Json *v = root.get(QLatin1StringView(key));
    if (v == nullptr) {
        if (required) {
            return fail(QStringLiteral("missing field `%1`").arg(QLatin1StringView(key)));
        }
        return Json(Json::Object {});
    }
    if (v->object() == nullptr) {
        return fail(QStringLiteral("invalid type for `%1`: expected a table").arg(QLatin1StringView(key)));
    }
    return *v;
}

} // namespace

Result<Brand> Brand::load(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        return fail(QStringLiteral("reading %1: %2").arg(path, f.errorString()));
    }
    const auto dir = paths::parent(path);
    return parse(f.readAll(), dir && !dir->isEmpty() ? *dir : QStringLiteral("."));
}

Result<Brand> Brand::parse(const QByteArray &text, const QString &dir)
{
    GR_LET(root, tomlToJson(text));
    const Json *version = root.get(u"version");
    if (version == nullptr) {
        return fail(QStringLiteral("missing field `version`"));
    }
    const auto v = version->u64();
    if (!v || *v > UINT32_MAX) {
        return fail(QStringLiteral("invalid type for `version`: expected u32"));
    }
    if (*v != 1) {
        return fail(QStringLiteral("brand kit format %1 isn't one Ghost Run knows (1)").arg(*v));
    }
    Brand b;
    GR_LET(name, optString(root, "name", ""));
    b.name = name.value_or(QString());
    GR_LET(colors, table(root, "colors", true));
    GR_LET(fonts, table(root, "fonts", false));
    GR_LET(logo, table(root, "logo", false));
    GR_LET(textHex, string(colors, "text", "colors"));
    GR_LET(backgroundHex, string(colors, "background", "colors"));
    GR_LET(accentHex, string(colors, "accent", "colors"));
    GR_LET(neutralHex, optString(colors, "neutral", "colors"));
    GR_LET(headline, optString(fonts, "headline", "fonts"));
    GR_LET(label, optString(fonts, "label", "fonts"));
    GR_LET(full, optString(logo, "full", "logo"));
    GR_LET(small, optString(logo, "small", "logo"));
    const auto file = [&](const std::optional<QString> &p) -> std::optional<QString> {
        if (!p) {
            return std::nullopt;
        }
        QString joined = paths::join(dir, *p);
        return QFileInfo(joined).isFile() ? std::optional<QString>(std::move(joined)) : std::nullopt;
    };
    GR_LET(textColour, colour(textHex));
    b.text = textColour;
    GR_LET(background, colour(backgroundHex));
    b.background = background;
    GR_LET(accent, colour(accentHex));
    b.accent = accent;
    if (neutralHex) {
        GR_LET(neutral, colour(*neutralHex));
        b.neutral = neutral;
    } else {
        b.neutral = b.text;
    }
    b.headline = file(headline);
    b.label = file(label);
    b.logo = file(full);
    b.logoSmall = file(small);
    return b;
}

Result<Rgb> colour(const QString &hex)
{
    QString h = hex.trimmed();
    while (h.startsWith(QLatin1Char('#'))) {
        h.remove(0, 1);
    }
    const bool ok = h.size() == 6 && std::ranges::all_of(h, [](QChar c) {
        return (c >= QLatin1Char('0') && c <= QLatin1Char('9'))
            || (c >= QLatin1Char('a') && c <= QLatin1Char('f'))
            || (c >= QLatin1Char('A') && c <= QLatin1Char('F'));
    });
    if (!ok) {
        return fail(QStringLiteral("%1 isn't a #rrggbb colour").arg(hex));
    }
    const auto byte
        = [&](qsizetype i) { return static_cast<double>(h.mid(i, 2).toInt(nullptr, 16)) / 255.0; };
    return Rgb {byte(0), byte(2), byte(4)};
}

} // namespace ghostrun::library::brand
