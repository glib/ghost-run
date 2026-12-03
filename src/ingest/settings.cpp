#include "ingest/settings.h"

#include "ingest/fd.h"
#include "ingest/model.h"
#include "ingest/paths.h"
#include "ingest/storage.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <toml++/toml.hpp>

namespace ghostrun::ingest {

Result<Destination> Destination::select(const QString &path, bool requireCifs)
{
    auto resolved = withContext(
        canonicalize(path), QStringLiteral("Location unavailable. Select the current mounted folder."));
    if (!resolved) {
        return std::unexpected(resolved.error());
    }
    auto mount = mountFor(*resolved);
    if (!mount) {
        return std::unexpected(mount.error());
    }
    const QString &type = mount->fsType;
    if (type == QLatin1String("nfs") || type == QLatin1String("nfs4") || type == QLatin1String("9p")
        || type == QLatin1String("ceph") || type == QLatin1String("afs")) {
        return fail(QStringLiteral(
            "This network filesystem is unsupported. Select local storage or an OS-mounted CIFS share."));
    }
    if (type.startsWith(QLatin1String("fuse"))) {
        return fail(QStringLiteral("GVfs/FUSE is unsupported. Select an OS-mounted CIFS folder."));
    }
    const bool shared = type == QLatin1String("cifs") || type == QLatin1String("smb3");
    if (requireCifs && !shared) {
        return fail(
            QStringLiteral("Archive must be on an OS-mounted CIFS share. Mount the share first, then select "
                           "its folder."));
    }
    Destination d;
    d.path = *resolved;
    d.expectedMount = mount->stable();
    d.shared = shared;
    return d;
}

// ---- JSON (inside each batch) ----

namespace {

Json toJson(const std::optional<Destination> &d)
{
    if (!d) {
        return {};
    }
    return Json::Object {
        {QStringLiteral("path"), d->path},
        {QStringLiteral("expected_mount"), d->expectedMount},
        {QStringLiteral("shared"), d->shared},
    };
}

QString workflowKey(Workflow w)
{
    return w == Workflow::Convert ? QStringLiteral("Convert") : QStringLiteral("Ingest");
}

Result<std::optional<Destination>> destinationFromJson(const Json *json)
{
    if (json == nullptr || json->isNull()) {
        return std::optional<Destination>();
    }
    const auto path = (*json)["path"].string();
    const auto mount = (*json)["expected_mount"].string();
    const auto shared = (*json)["shared"].boolean();
    if (json->object() == nullptr || !path || !mount || !shared) {
        return fail(QStringLiteral("invalid destination: expected path, expected_mount and shared"));
    }
    Destination d;
    d.path = *path;
    d.expectedMount = *mount;
    d.shared = *shared;
    return std::optional<Destination>(d);
}

} // namespace

Json toJson(const Settings &s)
{
    return Json::Object {
        {QStringLiteral("version"), static_cast<std::uint64_t>(s.version)},
        {QStringLiteral("source"), s.source},
        {QStringLiteral("archive"), toJson(s.archive)},
        {QStringLiteral("editing"), toJson(s.editing)},
        {QStringLiteral("high_contrast"), s.highContrast},
        {QStringLiteral("text_scale"), s.textScale},
        {QStringLiteral("workflow"), workflowKey(s.workflow)},
    };
}

Result<Settings> settingsFromJson(const Json &json)
{
    // #[serde(default)]: every field may be missing.
    if (json.object() == nullptr) {
        return fail(QStringLiteral("invalid type: expected struct Settings"));
    }
    Settings s;
    if (const Json *v = json.get(u"version")) {
        const auto n = v->u64();
        if (!n || *n > UINT32_MAX) {
            return fail(QStringLiteral("invalid type for `version`: expected u32"));
        }
        s.version = static_cast<std::uint32_t>(*n);
    }
    if (const Json *v = json.get(u"source")) {
        if (!v->string()) {
            return fail(QStringLiteral("invalid type for `source`: expected a string"));
        }
        s.source = *v->string();
    }
    for (auto [key, target] : {std::pair {u"archive", &s.archive}, std::pair {u"editing", &s.editing}}) {
        auto d = destinationFromJson(json.get(key));
        if (!d) {
            return std::unexpected(d.error());
        }
        *target = *d;
    }
    if (const Json *v = json.get(u"high_contrast")) {
        if (!v->boolean()) {
            return fail(QStringLiteral("invalid type for `high_contrast`: expected a boolean"));
        }
        s.highContrast = *v->boolean();
    }
    if (const Json *v = json.get(u"text_scale")) {
        if (!v->number()) {
            return fail(QStringLiteral("invalid type for `text_scale`: expected f64"));
        }
        s.textScale = *v->number();
    }
    if (const Json *v = json.get(u"workflow")) {
        const auto w = v->string();
        if (w == QLatin1String("Ingest")) {
            s.workflow = Workflow::Ingest;
        } else if (w == QLatin1String("Convert")) {
            s.workflow = Workflow::Convert;
        } else {
            return fail(QStringLiteral("unknown variant `%1`, expected `Ingest` or `Convert`")
                    .arg(w.value_or(QString())));
        }
    }
    return s;
}

// ---- TOML ----

namespace {

bool bareKeyByte(char b)
{
    return (b >= 'A' && b <= 'Z') || (b >= 'a' && b <= 'z') || (b >= '0' && b <= '9') || b == '_' || b == '-';
}

/// toml_writer's choice of string form (`TomlStringBuilder::as_default`) and its escapes.
QByteArray tomlString(const QString &text)
{
    const QByteArray s = text.toUtf8();
    if (std::ranges::all_of(
            s, [](char b) { return bareKeyByte(b) || b == '.' || b == '/' || b == ' ' || b == ':'; })) {
        return '"' + s + '"';
    }
    int maxSingle = 0;
    int maxDouble = 0;
    int single = 0;
    int dbl = 0;
    bool escapeCodes = false;
    bool escape = false;
    bool newline = false;
    for (const char c : s) {
        const auto b = static_cast<unsigned char>(c);
        single = b == '\'' ? single + 1 : 0;
        maxSingle = std::max(maxSingle, single);
        dbl = b == '"' ? dbl + 1 : 0;
        maxDouble = std::max(maxDouble, dbl);
        if (b == '\\') {
            escape = true;
        } else if (b == '\n') {
            newline = true;
        } else if (b != '\t' && (b <= 0x1f || b == 0x7f)) {
            escapeCodes = true;
        }
    }
    enum class Form : std::uint8_t { Literal, Basic, MlLiteral, MlBasic };
    Form form = Form::Basic;
    if (!escapeCodes && !escape && maxDouble == 0 && !newline) {
        form = Form::Basic;
    } else if (!escapeCodes && maxSingle == 0 && !newline) {
        form = Form::Literal;
    } else if (!escapeCodes && !escape && maxDouble <= 2) {
        form = Form::MlBasic;
    } else if (!escapeCodes && maxSingle <= 2) {
        form = Form::MlLiteral;
    } else {
        form = newline ? Form::MlBasic : Form::Basic;
    }
    const bool ml = form == Form::MlLiteral || form == Form::MlBasic;
    const char *delimiter = form == Form::Literal ? "'"
        : form == Form::Basic                     ? "\""
        : form == Form::MlLiteral                 ? "'''"
                                                  : "\"\"\"";
    QByteArray out = delimiter;
    if (newline && ml) {
        out += '\n';
    }
    if (form == Form::Literal || form == Form::MlLiteral) {
        out += s;
    } else {
        const int maxQuotes = ml ? 2 : 0;
        int quotes = 0;
        for (const char c : s) {
            const auto b = static_cast<unsigned char>(c);
            quotes = b == '"' ? quotes + 1 : 0;
            if (b == '"' && quotes > maxQuotes) {
                out += "\\\"";
                // toml_writer restarts its count after an escape.
                quotes = 0;
                continue;
            }
            switch (b) {
            case 0x8:
                out += "\\b";
                break;
            case 0x9:
                out += "\\t";
                break;
            case 0xa:
                out += ml ? QByteArray("\n") : QByteArray("\\n");
                break;
            case 0xc:
                out += "\\f";
                break;
            case 0xd:
                out += "\\r";
                break;
            case 0x5c:
                out += "\\\\";
                break;
            default:
                if (b <= 0x1f || b == 0x7f) {
                    out += "\\u" + QByteArray::number(b, 16).toUpper().rightJustified(4, '0');
                } else {
                    out += c;
                }
            }
        }
    }
    return out + delimiter;
}

QByteArray tomlTable(const char *name, const Destination &d)
{
    return QByteArray("\n[") + name + "]\npath = " + tomlString(d.path) + "\nexpected_mount = "
        + tomlString(d.expectedMount) + "\nshared = " + (d.shared ? "true" : "false") + "\n";
}

} // namespace

QByteArray Settings::toToml() const
{
    QByteArray out = "version = " + QByteArray::number(version) + "\n";
    out += "source = " + tomlString(source) + "\n";
    out += QByteArray("high_contrast = ") + (highContrast ? "true" : "false") + "\n";
    out += "text_scale = " + shortestDouble(textScale) + "\n";
    out += "workflow = " + tomlString(workflowKey(workflow)) + "\n";
    if (archive) {
        out += tomlTable("archive", *archive);
    }
    if (editing) {
        out += tomlTable("editing", *editing);
    }
    return out;
}

Result<Settings> Settings::fromToml(const QByteArray &text)
{
    toml::table table;
    try {
        table = toml::parse(std::string_view(text.constData(), static_cast<std::size_t>(text.size())));
    } catch (const toml::parse_error &e) {
        return fail(
            QString::fromUtf8(e.description().data(), static_cast<qsizetype>(e.description().size())));
    }
    // The same rules as the batch's JSON: read it through that.
    Json::Object fields;
    for (const auto &[key, node] : table) {
        const QString k = QString::fromUtf8(key.str().data(), static_cast<qsizetype>(key.str().size()));
        if (const auto *str = node.as_string()) {
            fields.emplace_back(k, QString::fromStdString(str->get()));
        } else if (const auto *integer = node.as_integer()) {
            fields.emplace_back(k, static_cast<std::int64_t>(integer->get()));
        } else if (const auto *real = node.as_floating_point()) {
            fields.emplace_back(k, real->get());
        } else if (const auto *flag = node.as_boolean()) {
            fields.emplace_back(k, flag->get());
        } else if (const auto *t = node.as_table()) {
            Json::Object inner;
            for (const auto &[ik, in] : *t) {
                const QString name
                    = QString::fromUtf8(ik.str().data(), static_cast<qsizetype>(ik.str().size()));
                if (const auto *inText = in.as_string()) {
                    inner.emplace_back(name, QString::fromStdString(inText->get()));
                } else if (const auto *inFlag = in.as_boolean()) {
                    inner.emplace_back(name, inFlag->get());
                }
            }
            fields.emplace_back(k, std::move(inner));
        }
    }
    return settingsFromJson(Json(std::move(fields)));
}

// ---- Folders ----

namespace {

QString xdg(const char *var, const char *fallback)
{
    QString value = qEnvironmentVariable(var);
    if (!value.isEmpty() && value.startsWith(QLatin1Char('/'))) {
        return value;
    }
    return paths::join(qEnvironmentVariable("HOME"), QString::fromLatin1(fallback));
}

Result<void> createDirAll(const QString &path)
{
    if (!QDir().mkpath(path)) {
        return fail(QStringLiteral("couldn't create %1").arg(path));
    }
    return {};
}

} // namespace

QString configDir()
{
    return paths::join(xdg("XDG_CONFIG_HOME", ".config"), QStringLiteral("ghost-run/import"));
}

QString dataDir()
{
    return paths::join(xdg("XDG_DATA_HOME", ".local/share"), QStringLiteral("ghost-run/import"));
}

Result<void> moveFromResolveIngest()
{
    const std::array<std::tuple<const char *, const char *, QString>, 2> moves {{
        {"XDG_CONFIG_HOME", ".config", configDir()},
        {"XDG_DATA_HOME", ".local/share", dataDir()},
    }};
    for (const auto &[var, fallback, to] : moves) {
        const QString from = paths::join(xdg(var, fallback), QStringLiteral("resolve-ingest"));
        if (auto r = moveDir(from, to); !r) {
            return std::unexpected(
                context(r.error(), QStringLiteral("couldn't move %1 to %2").arg(from, to)));
        }
    }
    return {};
}

Result<void> moveDir(const QString &from, const QString &to)
{
    if (!QFileInfo(from).isDir() || QFileInfo::exists(to)) {
        return {};
    }
    const auto parent = paths::parent(to);
    if (!parent) {
        return fail(QStringLiteral("no parent folder"));
    }
    if (auto r = createDirAll(*parent); !r) {
        return r;
    }
    // Same filesystem in practice (both under the home folder): a rename.
    if (::rename(QFile::encodeName(from).constData(), QFile::encodeName(to).constData()) == 0) {
        return {};
    }
    // `with_extension("moving")`.
    const QString name = paths::fileName(to).value_or(QString());
    const QString tmp = paths::withFileName(to, paths::stem(name).value_or(name) + QStringLiteral(".moving"));
    QDir(tmp).removeRecursively();
    if (auto r = copyDir(from, tmp); !r) {
        return r;
    }
    if (::rename(QFile::encodeName(tmp).constData(), QFile::encodeName(to).constData()) != 0) {
        return std::unexpected(lastOsError());
    }
    if (!QDir(from).removeRecursively()) {
        return fail(QStringLiteral("couldn't remove %1").arg(from));
    }
    return {};
}

Result<void> copyDir(const QString &from, const QString &to)
{
    if (auto r = createDirAll(to); !r) {
        return r;
    }
    const QDir dir(from);
    if (!dir.exists()) {
        return std::unexpected(osError(ENOENT));
    }
    // Folders come before what's in them; symlinks are copied, not followed.
    QDirIterator it(from, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
        QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QFileInfo entry = it.nextFileInfo();
        const QString target = paths::join(to, dir.relativeFilePath(entry.filePath()));
        if (entry.isDir() && !entry.isSymLink()) {
            if (auto r = createDirAll(target); !r) {
                return r;
            }
        } else {
            QFile::remove(target);
            if (!QFile::copy(entry.filePath(), target)) {
                return fail(QStringLiteral("couldn't copy %1").arg(entry.filePath()));
            }
        }
    }
    return {};
}

// ---- Load and save ----

Result<Settings> Settings::load()
{
    const QString path = paths::join(configDir(), QStringLiteral("settings.toml"));
    QFile file(path);
    if (!file.exists()) {
        return Settings();
    }
    if (!file.open(QIODevice::ReadOnly)) {
        return fail(file.errorString());
    }
    auto s = fromToml(file.readAll());
    if (!s) {
        return s;
    }
    if (s->version != 1) {
        return fail(QStringLiteral("Unsupported settings version %1").arg(s->version));
    }
    if (!std::isfinite(s->textScale) || s->textScale < 1.0 || s->textScale > 2.0) {
        return fail(QStringLiteral("Text scale must be between 1 and 2"));
    }
    return s;
}

Result<void> Settings::save() const
{
    const QString dir = configDir();
    if (auto r = createDirAll(dir); !r) {
        return r;
    }
    const QString tmp = paths::join(dir, QStringLiteral("settings-%1.tmp").arg(newId()));
    auto file = Fd::open(tmp, O_WRONLY | O_CREAT | O_EXCL, 0666);
    if (!file) {
        return std::unexpected(file.error());
    }
    const QByteArray text = toToml();
    if (auto r = file->writeAll(text); !r) {
        return r;
    }
    if (auto r = file->sync(); !r) {
        return r;
    }
    const QString target = paths::join(dir, QStringLiteral("settings.toml"));
    if (::rename(QFile::encodeName(tmp).constData(), QFile::encodeName(target).constData()) != 0) {
        return std::unexpected(lastOsError());
    }
    auto folder = Fd::open(dir, O_RDONLY);
    if (!folder) {
        return std::unexpected(folder.error());
    }
    return folder->sync();
}

} // namespace ghostrun::ingest
