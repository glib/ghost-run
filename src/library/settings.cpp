#include "library/settings.h"

#include "base/json.h"
#include "base/toml.h"
#include "ingest/paths.h"
#include "library/power.h"

#include <QDir>
#include <QFile>
#include <array>
#include <cerrno>
#include <cstdio>
#include <limits>

namespace ghostrun::library {

namespace paths = ingest::paths;

namespace {

const char *key(Appearance a)
{
    switch (a) {
    case Appearance::Light:
        return "light";
    case Appearance::System:
        return "system";
    case Appearance::Dark:
        break;
    }
    return "dark";
}

const char *key(UpdatePolicy u)
{
    switch (u) {
    case UpdatePolicy::Automatic:
        return "automatic";
    case UpdatePolicy::Off:
        return "off";
    case UpdatePolicy::Ask:
        break;
    }
    return "ask";
}

const char *key(Comparison c)
{
    return c == Comparison::Optimal ? "optimal" : "best_lap";
}

QString xdg(const char *var, const char *fallback)
{
    QString base = qEnvironmentVariable(var);
    if (base.isEmpty()) {
        const QString home = qEnvironmentVariable("HOME");
        base = qEnvironmentVariableIsSet("HOME") ? paths::join(home, QString::fromLatin1(fallback))
                                                 : QStringLiteral(".");
    }
    return paths::join(base, QStringLiteral("ghost-run"));
}

/// serde's errors for a field of the wrong type.
std::unexpected<Error> invalid(const QString &field, const char *expected)
{
    return fail(QStringLiteral("invalid type for `%1`, expected %2").arg(field, QLatin1StringView(expected)));
}

template<class E, std::size_t N>
Result<E> variant(const Json &v, const QString &field, const std::array<std::pair<const char *, E>, N> &names)
{
    const auto s = v.string();
    if (!s) {
        return invalid(field, "a string");
    }
    for (const auto &[name, value] : names) {
        if (*s == QLatin1StringView(name)) {
            return value;
        }
    }
    return fail(QStringLiteral("unknown variant `%1` for `%2`").arg(*s, field));
}

} // namespace

bool AppSettings::backgroundPreviews() const
{
    return previewsInBackground.value_or(!power::hasBattery());
}

std::uint64_t AppSettings::localCopiesLimit() const
{
    return std::uint64_t {localCopiesGb.value_or(LocalCopiesGb)} * 1'000'000'000;
}

QByteArray AppSettings::toToml() const
{
    QByteArray out = "footage_folders = ";
    if (footageFolders.isEmpty()) {
        out += "[]\n";
    } else {
        out += "[\n";
        for (const QString &f : footageFolders) {
            out += "    " + tomlString(f) + ",\n";
        }
        out += "]\n";
    }
    const auto text = [&](const char *name, const std::optional<QString> &v) {
        if (v) {
            out += QByteArray(name) + " = " + tomlString(*v) + "\n";
        }
    };
    const auto flag = [](bool b) { return QByteArray(b ? "true" : "false"); };
    text("run_database", runDatabase);
    text("resolve_template", resolveTemplate);
    text("overlay_folder", overlayFolder);
    out += QByteArray("comparison = \"") + key(comparison) + "\"\n";
    out += "ghost = " + flag(ghost) + "\n";
    text("resolve_container", resolveContainer);
    text("resolve_database", resolveDatabase);
    if (localCopiesGb) {
        out += "local_copies_gb = " + QByteArray::number(*localCopiesGb) + "\n";
    }
    text("kinds_folder", kindsFolder);
    text("brand_kit", brandKit);
    if (previewsInBackground) {
        out += "previews_in_background = " + flag(*previewsInBackground) + "\n";
    }
    out += QByteArray("updates = \"") + key(updates) + "\"\n";
    out += QByteArray("appearance = \"") + key(appearance) + "\"\n";
    if (textScale) {
        out += "text_scale = " + shortestDouble(*textScale) + "\n";
    }
    if (highContrast) {
        out += "high_contrast = " + flag(*highContrast) + "\n";
    }
    if (window) {
        out += "\n[window]\nwidth = " + QByteArray::number(window->width) + "\nheight = "
            + QByteArray::number(window->height) + "\nmaximized = " + flag(window->maximized) + "\n";
    }
    return out;
}

Result<AppSettings> AppSettings::fromToml(const QByteArray &bytes)
{
    auto doc = tomlToJson(bytes);
    if (!doc) {
        return std::unexpected(doc.error());
    }
    AppSettings s;
    const auto optText = [](const Json &v, const QString &field) -> Result<std::optional<QString>> {
        if (auto t = v.string()) {
            return std::optional<QString>(*t);
        }
        return invalid(field, "a string");
    };
    const auto boolean = [](const Json &v, const QString &field) -> Result<bool> {
        if (auto b = v.boolean()) {
            return *b;
        }
        return invalid(field, "a boolean");
    };
    for (const auto &[field, v] : *doc->object()) {
        if (field == QLatin1String("footage_folders")) {
            if (v.array() == nullptr) {
                return invalid(field, "a sequence");
            }
            for (const Json &f : *v.array()) {
                if (!f.string()) {
                    return invalid(field, "a string");
                }
                s.footageFolders << *f.string();
            }
            continue;
        }
        std::optional<QString> *text = field == QLatin1String("run_database") ? &s.runDatabase
            : field == QLatin1String("resolve_template")                      ? &s.resolveTemplate
            : field == QLatin1String("overlay_folder")                        ? &s.overlayFolder
            : field == QLatin1String("resolve_container")                     ? &s.resolveContainer
            : field == QLatin1String("resolve_database")                      ? &s.resolveDatabase
            : field == QLatin1String("kinds_folder")                          ? &s.kindsFolder
            : field == QLatin1String("brand_kit")                             ? &s.brandKit
                                                                              : nullptr;
        if (text != nullptr) {
            auto t = optText(v, field);
            if (!t) {
                return std::unexpected(t.error());
            }
            *text = *t;
        } else if (field == QLatin1String("comparison")) {
            auto c = variant<Comparison, 2>(
                v, field, {{{"best_lap", Comparison::BestLap}, {"optimal", Comparison::Optimal}}});
            if (!c) {
                return std::unexpected(c.error());
            }
            s.comparison = *c;
        } else if (field == QLatin1String("updates")) {
            auto u = variant<UpdatePolicy, 3>(v, field,
                {{{"ask", UpdatePolicy::Ask}, {"automatic", UpdatePolicy::Automatic},
                    {"off", UpdatePolicy::Off}}});
            if (!u) {
                return std::unexpected(u.error());
            }
            s.updates = *u;
        } else if (field == QLatin1String("appearance")) {
            auto a = variant<Appearance, 3>(v, field,
                {{{"dark", Appearance::Dark}, {"light", Appearance::Light}, {"system", Appearance::System}}});
            if (!a) {
                return std::unexpected(a.error());
            }
            s.appearance = *a;
        } else if (field == QLatin1String("ghost") || field == QLatin1String("previews_in_background")
            || field == QLatin1String("high_contrast")) {
            auto b = boolean(v, field);
            if (!b) {
                return std::unexpected(b.error());
            }
            if (field == QLatin1String("ghost")) {
                s.ghost = *b;
            } else if (field == QLatin1String("high_contrast")) {
                s.highContrast = *b;
            } else {
                s.previewsInBackground = *b;
            }
        } else if (field == QLatin1String("local_copies_gb")) {
            const auto n = v.u64();
            if (!n || *n > std::numeric_limits<std::uint32_t>::max()) {
                return invalid(field, "u32");
            }
            s.localCopiesGb = static_cast<std::uint32_t>(*n);
        } else if (field == QLatin1String("text_scale")) {
            const auto n = v.number();
            if (!n) {
                return invalid(field, "f64");
            }
            s.textScale = *n;
        } else if (field == QLatin1String("window")) {
            if (v.object() == nullptr) {
                return invalid(field, "struct WindowSize");
            }
            WindowSize w;
            for (const char *name : {"width", "height"}) {
                const Json *n = v.get(QLatin1StringView(name));
                if (n == nullptr) {
                    return fail(QStringLiteral("missing field `%1`").arg(QLatin1StringView(name)));
                }
                const auto i = n->i64();
                if (!i || *i < std::numeric_limits<std::int32_t>::min()
                    || *i > std::numeric_limits<std::int32_t>::max()) {
                    return invalid(QLatin1StringView(name).toString(), "i32");
                }
                (name[0] == 'w' ? w.width : w.height) = static_cast<std::int32_t>(*i);
            }
            if (const Json *m = v.get(QLatin1StringView("maximized"))) {
                auto b = boolean(*m, QStringLiteral("maximized"));
                if (!b) {
                    return std::unexpected(b.error());
                }
                w.maximized = *b;
            }
            s.window = w;
        }
    }
    return s;
}

QString configDir()
{
    return xdg("XDG_CONFIG_HOME", ".config");
}

QString dataDir()
{
    return xdg("XDG_DATA_HOME", ".local/share");
}

QString AppSettings::path()
{
    return paths::join(configDir(), QStringLiteral("settings.toml"));
}

Result<AppSettings> AppSettings::load()
{
    return loadFrom(path());
}

Result<void> AppSettings::save() const
{
    return saveTo(path());
}

Result<AppSettings> AppSettings::loadFrom(const QString &path)
{
    const QString what = QStringLiteral("reading %1").arg(path);
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (!file.exists()) {
            return AppSettings();
        }
        return std::unexpected(context(osError(EACCES), what));
    }
    return withContext(fromToml(file.readAll()), what);
}

Result<void> AppSettings::saveTo(const QString &path) const
{
    if (const auto dir = paths::parent(path); dir && !dir->isEmpty() && !QDir().mkpath(*dir)) {
        return fail(QStringLiteral("creating %1").arg(*dir));
    }
    // `with_extension("toml.tmp")`.
    const QString name = paths::fileName(path).value_or(QString());
    const QString tmp
        = paths::withFileName(path, paths::stem(name).value_or(name) + QStringLiteral(".toml.tmp"));
    QFile file(tmp);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) || file.write(toToml()) < 0) {
        return fail(QStringLiteral("writing %1: %2").arg(tmp, file.errorString()));
    }
    file.close();
    if (std::rename(QFile::encodeName(tmp).constData(), QFile::encodeName(path).constData()) != 0) {
        return std::unexpected(context(osError(errno), QStringLiteral("writing %1").arg(path)));
    }
    return {};
}

} // namespace ghostrun::library
