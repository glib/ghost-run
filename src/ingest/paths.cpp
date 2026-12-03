#include "ingest/paths.h"

namespace ghostrun::ingest::paths {

std::vector<Component> components(const QString &path)
{
    std::vector<Component> out;
    const QStringList parts = path.split(QLatin1Char('/'));
    if (path.startsWith(QLatin1Char('/'))) {
        out.push_back({Part::Root, {}});
    }
    for (qsizetype i = 0; i < parts.size(); ++i) {
        const QString &p = parts[i];
        if (p.isEmpty()) {
            continue;
        }
        if (p == QLatin1String(".")) {
            if (i == 0) {
                out.push_back({Part::Current, {}});
            }
            continue;
        }
        out.push_back({p == QLatin1String("..") ? Part::Parent : Part::Normal, p});
    }
    return out;
}

namespace {

QString render(const std::vector<Component> &parts, std::size_t from)
{
    QString out;
    for (std::size_t i = from; i < parts.size(); ++i) {
        const Component &c = parts[i];
        if (c.part == Part::Root) {
            out += QLatin1Char('/');
            continue;
        }
        if (!out.isEmpty() && !out.endsWith(QLatin1Char('/'))) {
            out += QLatin1Char('/');
        }
        out += c.part == Part::Current ? QStringLiteral(".") : c.name;
    }
    return out;
}

/// The last component's text, if it's a file name (Rust: not after `..`).
std::optional<QString> lastNormal(const QString &path)
{
    const auto parts = components(path);
    if (parts.empty() || parts.back().part != Part::Normal) {
        return std::nullopt;
    }
    return parts.back().name;
}

/// Splits a file name at its last dot as Rust does: ".x" has no extension.
std::pair<QString, std::optional<QString>> splitName(const QString &name)
{
    if (name == QLatin1String("..")) {
        return {name, std::nullopt};
    }
    const qsizetype dot = name.lastIndexOf(QLatin1Char('.'));
    if (dot <= 0) {
        return {name, std::nullopt};
    }
    return {name.left(dot), name.mid(dot + 1)};
}

} // namespace

bool startsWith(const QString &path, const QString &base)
{
    const auto a = components(path);
    const auto b = components(base);
    if (b.size() > a.size()) {
        return false;
    }
    return std::equal(b.begin(), b.end(), a.begin());
}

std::optional<QString> stripPrefix(const QString &path, const QString &base)
{
    if (!startsWith(path, base)) {
        return std::nullopt;
    }
    return render(components(path), components(base).size());
}

QString join(const QString &base, const QString &relative)
{
    if (relative.startsWith(QLatin1Char('/'))) {
        return relative;
    }
    if (base.isEmpty() || base.endsWith(QLatin1Char('/'))) {
        return base + relative;
    }
    return base + QLatin1Char('/') + relative;
}

std::optional<QString> fileName(const QString &path)
{
    return lastNormal(path);
}

std::optional<QString> parent(const QString &path)
{
    const auto parts = components(path);
    if (parts.empty() || parts.back().part == Part::Root) {
        return std::nullopt;
    }
    std::vector<Component> head(parts.begin(), parts.end() - 1);
    return render(head, 0);
}

std::optional<QString> stem(const QString &path)
{
    const auto name = lastNormal(path);
    if (!name) {
        return std::nullopt;
    }
    return splitName(*name).first;
}

std::optional<QString> extension(const QString &path)
{
    const auto name = lastNormal(path);
    if (!name) {
        return std::nullopt;
    }
    return splitName(*name).second;
}

QString withFileName(const QString &path, const QString &name)
{
    if (lastNormal(path)) {
        return join(*parent(path), name);
    }
    return join(path, name);
}

int compare(const QString &a, const QString &b)
{
    const auto x = components(a);
    const auto y = components(b);
    for (std::size_t i = 0; i < x.size() && i < y.size(); ++i) {
        if (x[i].part != y[i].part) {
            return x[i].part < y[i].part ? -1 : 1;
        }
        const QByteArray p = x[i].name.toUtf8();
        const QByteArray q = y[i].name.toUtf8();
        if (p != q) {
            return p < q ? -1 : 1;
        }
    }
    if (x.size() == y.size()) {
        return 0;
    }
    return x.size() < y.size() ? -1 : 1;
}

bool same(const QString &a, const QString &b)
{
    return components(a) == components(b);
}

QString debug(const QString &path)
{
    QString out = QStringLiteral("\"");
    for (const char32_t c : path.toUcs4()) {
        switch (c) {
        case U'"':
            out += QStringLiteral("\\\"");
            break;
        case U'\\':
            out += QStringLiteral("\\\\");
            break;
        case U'\n':
            out += QStringLiteral("\\n");
            break;
        case U'\r':
            out += QStringLiteral("\\r");
            break;
        case U'\t':
            out += QStringLiteral("\\t");
            break;
        default:
            if (c < 0x20 || c == 0x7F) {
                out += QStringLiteral("\\u{%1}").arg(static_cast<uint>(c), 0, 16);
            } else {
                out += QString::fromUcs4(&c, 1);
            }
        }
    }
    return out + QLatin1Char('"');
}

} // namespace ghostrun::ingest::paths
