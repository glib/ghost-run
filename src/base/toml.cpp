#include "base/toml.h"

#include <algorithm>
#include <sstream>
#include <toml++/toml.hpp>

namespace ghostrun {

namespace {

bool bareKeyByte(char b)
{
    return (b >= 'A' && b <= 'Z') || (b >= 'a' && b <= 'z') || (b >= '0' && b <= '9') || b == '_' || b == '-';
}

} // namespace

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

namespace {

QString text(std::string_view s)
{
    return QString::fromUtf8(s.data(), static_cast<qsizetype>(s.size()));
}

Json node(const toml::node &n)
{
    if (const auto *s = n.as_string()) {
        return QString::fromStdString(s->get());
    }
    if (const auto *i = n.as_integer()) {
        return static_cast<std::int64_t>(i->get());
    }
    if (const auto *f = n.as_floating_point()) {
        return f->get();
    }
    if (const auto *b = n.as_boolean()) {
        return b->get();
    }
    if (const auto *a = n.as_array()) {
        Json::Array out;
        for (const auto &e : *a) {
            out.push_back(node(e));
        }
        return out;
    }
    if (const auto *t = n.as_table()) {
        Json::Object out;
        for (const auto &[k, v] : *t) {
            out.emplace_back(text(k.str()), node(v));
        }
        return out;
    }
    // A date or time, as TOML writes it.
    std::ostringstream s;
    n.visit([&](const auto &v) { s << v; });
    return QString::fromStdString(s.str());
}

} // namespace

Result<Json> tomlToJson(const QByteArray &bytes)
{
    try {
        const toml::table table
            = toml::parse(std::string_view(bytes.constData(), static_cast<std::size_t>(bytes.size())));
        return node(table);
    } catch (const toml::parse_error &e) {
        return fail(text(e.description()));
    }
}

} // namespace ghostrun
