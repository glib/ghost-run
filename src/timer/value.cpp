#include "timer/value.h"

#include "timer/py.h"

#include <QRegularExpression>
#include <cmath>
#include <limits>
#include <string>
#include <yaml-cpp/yaml.h>

namespace ghostrun::timer {

// --- Mapping, Value ---------------------------------------------------------

const Value *Mapping::get(QStringView key) const
{
    for (const auto &[k, v] : m_items) {
        if (const QString *s = k.asString(); s != nullptr && *s == key) {
            return &v;
        }
    }
    return nullptr;
}

const Value *Mapping::find(const Value &key) const
{
    for (const auto &[k, v] : m_items) {
        if (k == key) {
            return &v;
        }
    }
    return nullptr;
}

void Mapping::insert(Value key, Value value) // NOLINT(performance-unnecessary-value-param): moved in
{
    for (auto &[k, v] : m_items) {
        if (k == key) {
            v = std::move(value);
            return;
        }
    }
    m_items.emplace_back(std::move(key), std::move(value));
}

void Mapping::insert(const QString &key, Value value)
{
    insert(Value(key), std::move(value));
}

bool Mapping::operator==(const Mapping &other) const
{
    return m_items == other.m_items;
}

std::optional<double> Value::numberAsDouble() const
{
    if (const auto *i = asInt()) {
        return double(*i);
    }
    if (const auto *u = asUInt()) {
        return double(*u);
    }
    if (const auto *f = asFloat()) {
        return *f;
    }
    return std::nullopt;
}

// --- Reading ------------------------------------------------------------------

namespace {

bool digitsButNotNumber(QStringView s)
{
    if (s.startsWith(u'-') || s.startsWith(u'+')) {
        s = s.mid(1);
    }
    if (s.size() <= 1 || !s.startsWith(u'0')) {
        return false;
    }
    for (QChar c : s.mid(1)) {
        if (c < u'0' || c > u'9') {
            return false;
        }
    }
    return true;
}

bool startsWithSign(QStringView s)
{
    return s.startsWith(u'+') || s.startsWith(u'-');
}

// Rust's from_str_radix for u64 (optional leading '+', no '-').
std::optional<std::uint64_t> radixU64(QStringView s, int radix)
{
    if (s.startsWith(u'+')) {
        s = s.mid(1);
    }
    if (s.isEmpty()) {
        return std::nullopt;
    }
    std::uint64_t out = 0;
    for (QChar c : s) {
        int d = -1;
        const char16_t u = c.unicode();
        if (u >= u'0' && u <= u'9') {
            d = u - u'0';
        } else if (u >= u'a' && u <= u'z') {
            d = u - u'a' + 10;
        } else if (u >= u'A' && u <= u'Z') {
            d = u - u'A' + 10;
        }
        if (d < 0 || d >= radix) {
            return std::nullopt;
        }
        if (out > (std::numeric_limits<std::uint64_t>::max() - std::uint64_t(d)) / std::uint64_t(radix)) {
            return std::nullopt;
        }
        out = out * std::uint64_t(radix) + std::uint64_t(d);
    }
    return out;
}

// Rust's from_str_radix for i64 (optional sign).
std::optional<std::int64_t> radixI64(QStringView s, int radix)
{
    bool negative = false;
    if (s.startsWith(u'-')) {
        negative = true;
        s = s.mid(1);
    } else if (s.startsWith(u'+')) {
        s = s.mid(1);
    }
    if (s.startsWith(u'+') || s.startsWith(u'-')) {
        return std::nullopt;
    }
    const auto magnitude = radixU64(s, radix);
    if (!magnitude) {
        return std::nullopt;
    }
    if (negative) {
        if (*magnitude > std::uint64_t(INT64_MAX) + 1) {
            return std::nullopt;
        }
        return *magnitude == std::uint64_t(INT64_MAX) + 1 ? INT64_MIN : -std::int64_t(*magnitude);
    }
    if (*magnitude > std::uint64_t(INT64_MAX)) {
        return std::nullopt;
    }
    return std::int64_t(*magnitude);
}

std::optional<std::uint64_t> parseUnsignedInt(QStringView scalar)
{
    const QStringView unpositive = scalar.startsWith(u'+') ? scalar.mid(1) : scalar;
    for (auto [prefix, radix] : { std::pair { u"0x", 16 }, std::pair { u"0o", 8 }, std::pair { u"0b", 2 } }) {
        if (unpositive.startsWith(QStringView(prefix))) {
            const QStringView rest = unpositive.mid(2);
            if (startsWithSign(rest)) {
                return std::nullopt;
            }
            if (auto v = radixU64(rest, radix)) {
                return v;
            }
        }
    }
    if (startsWithSign(unpositive) || digitsButNotNumber(scalar)) {
        return std::nullopt;
    }
    return radixU64(unpositive, 10);
}

std::optional<std::int64_t> parseNegativeInt(QStringView scalar)
{
    for (auto [prefix, radix] :
        { std::pair { u"-0x", 16 }, std::pair { u"-0o", 8 }, std::pair { u"-0b", 2 } }) {
        if (scalar.startsWith(QStringView(prefix))) {
            if (auto v = radixI64(QStringLiteral("-") + scalar.mid(3).toString(), radix)) {
                return v;
            }
        }
    }
    if (digitsButNotNumber(scalar)) {
        return std::nullopt;
    }
    return radixI64(scalar, 10);
}

std::optional<double> parseF64(QStringView scalar)
{
    QStringView unpositive = scalar;
    if (scalar.startsWith(u'+')) {
        unpositive = scalar.mid(1);
        if (startsWithSign(unpositive)) {
            return std::nullopt;
        }
    }
    if (unpositive == u".inf" || unpositive == u".Inf" || unpositive == u".INF") {
        return std::numeric_limits<double>::infinity();
    }
    if (scalar == u"-.inf" || scalar == u"-.Inf" || scalar == u"-.INF") {
        return -std::numeric_limits<double>::infinity();
    }
    if (scalar == u".nan" || scalar == u".NaN" || scalar == u".NAN") {
        return std::numeric_limits<double>::quiet_NaN();
    }
    // Rust's `str::parse::<f64>` on the rest, kept only if finite.
    const auto f = py::toFloat(Value(unpositive.toString()));
    // py::toFloat trims and drops '_', which Rust's parse doesn't: refuse those.
    if (unpositive.contains(u'_') || unpositive.trimmed().size() != unpositive.size()) {
        return std::nullopt;
    }
    if (f && std::isfinite(*f)) {
        return f;
    }
    return std::nullopt;
}

Value fromNode(const YAML::Node &node, QString *error);

Value scalarValue(const YAML::Node &node)
{
    const QString text = QString::fromStdString(node.Scalar());
    const std::string &tag = node.Tag();
    if (tag == "?") {
        return resolvePlainScalar(text);
    }
    if (tag == "tag:yaml.org,2002:null" || tag == "tag:yaml.org,2002:bool" || tag == "tag:yaml.org,2002:int"
        || tag == "tag:yaml.org,2002:float") {
        return resolvePlainScalar(text);
    }
    return Value(text); // quoted, block or !!str
}

QString keyText(const Value &key)
{
    if (const QString *s = key.asString()) {
        return *s;
    }
    return py::toStr(key).value_or(QStringLiteral("..."));
}

Value fromNode(const YAML::Node &node, QString *error)
{
    switch (node.Type()) {
    case YAML::NodeType::Undefined:
    case YAML::NodeType::Null:
        return Value();
    case YAML::NodeType::Scalar:
        return scalarValue(node);
    case YAML::NodeType::Sequence: {
        Sequence items;
        items.reserve(node.size());
        for (const auto &child : node) {
            items.push_back(fromNode(child, error));
        }
        return Value(std::move(items));
    }
    case YAML::NodeType::Map: {
        Mapping m;
        for (const auto &kv : node) {
            Value key = fromNode(kv.first, error);
            if (m.find(key) != nullptr && error->isEmpty()) {
                *error = QStringLiteral("duplicate entry with key \"%1\"").arg(keyText(key));
            }
            m.insert(std::move(key), fromNode(kv.second, error));
        }
        return Value(std::move(m));
    }
    }
    return Value();
}

} // namespace

Value resolvePlainScalar(const QString &v)
{
    if (v.isEmpty() || v == u"null" || v == u"Null" || v == u"NULL" || v == u"~") {
        return Value();
    }
    if (v == u"true" || v == u"True" || v == u"TRUE") {
        return Value(true);
    }
    if (v == u"false" || v == u"False" || v == u"FALSE") {
        return Value(false);
    }
    if (auto u = parseUnsignedInt(v)) {
        return Value(*u);
    }
    if (auto i = parseNegativeInt(v)) {
        return Value(*i);
    }
    if (!digitsButNotNumber(v)) {
        if (auto f = parseF64(v)) {
            return Value(*f);
        }
    }
    return Value(v);
}

Result<Value> parseYaml(const QString &text)
{
    try {
        const std::vector<YAML::Node> docs = YAML::LoadAll(text.toStdString());
        if (docs.empty()) {
            return Value();
        }
        if (docs.size() > 1) {
            return fail(
                QStringLiteral("deserializing from YAML containing more than one document is not supported"));
        }
        QString error;
        Value v = fromNode(docs.front(), &error);
        if (!error.isEmpty()) {
            return fail(error);
        }
        return v;
    } catch (const YAML::Exception &e) {
        return fail(QString::fromStdString(e.what()));
    }
}

// --- Writing ------------------------------------------------------------------

namespace {

// PyYAML's implicit resolvers for plain scalars: anything matching isn't read
// back as a string by the Python tool (YAML 1.1).
const QRegularExpression &yaml11NonString()
{
    static const QRegularExpression re(QStringLiteral(
        R"(\A(?:)"
        R"(yes|Yes|YES|no|No|NO|true|True|TRUE|false|False|FALSE|on|On|ON|off|Off|OFF)"
        R"(|[-+]?(?:[0-9][0-9_]*)\.[0-9_]*(?:[eE][-+][0-9]+)?)"
        R"(|\.[0-9][0-9_]*(?:[eE][-+][0-9]+)?)"
        R"(|[-+]?[0-9][0-9_]*(?::[0-5]?[0-9])+\.[0-9_]*)"
        R"(|[-+]?\.(?:inf|Inf|INF)|\.(?:nan|NaN|NAN))"
        R"(|[-+]?0b[0-1_]+|[-+]?0[0-7_]+|[-+]?(?:0|[1-9][0-9_]*)|[-+]?0x[0-9a-fA-F_]+)"
        R"(|[-+]?[1-9][0-9_]*(?::[0-5]?[0-9])+)"
        R"(|<<|~|null|Null|NULL|=)"
        R"(|[0-9]{4}-[0-9]{2}-[0-9]{2})"
        R"(|[0-9]{4}-[0-9]{1,2}-[0-9]{1,2}(?:[Tt]|[ \t]+)[0-9]{1,2}:[0-9]{2}:[0-9]{2}(?:\.[0-9]*)?(?:[ \t]*(?:Z|[-+][0-9]{1,2}(?::[0-9]{2})?))?)"
        R"()\z)"));
    return re;
}

bool printableAscii(QChar c)
{
    return c.unicode() >= 0x20 && c.unicode() <= 0x7e;
}

bool plainOk(const QString &s)
{
    if (s.isEmpty()) {
        return false;
    }
    const QChar first = s.front();
    if (s.startsWith(QLatin1Char(' ')) || s.endsWith(QLatin1Char(' '))) {
        return false;
    }
    if (QStringLiteral("#,[]{}&*!|>'\"%@`").contains(first)) {
        return false;
    }
    if (QStringLiteral("-?:").contains(first) && (s.size() == 1 || s.at(1) == QLatin1Char(' '))) {
        return false;
    }
    if (s.contains(QLatin1String(": ")) || s.contains(QLatin1String(" #")) || s.endsWith(QLatin1Char(':'))
        || s.startsWith(QLatin1String("---")) || s.startsWith(QLatin1String("..."))) {
        return false;
    }
    if (yaml11NonString().match(s).hasMatch()) {
        return false;
    }
    // And a YAML 1.2 reader must also see this string.
    const auto back = parseYaml(s);
    return back.has_value() && back->asString() != nullptr && *back->asString() == s;
}

QString doubleQuoted(const QString &s)
{
    QString out = QStringLiteral("\"");
    const auto ucs4 = s.toUcs4();
    for (const char32_t c : ucs4) {
        switch (c) {
        case U'"':
            out += QLatin1String("\\\"");
            continue;
        case U'\\':
            out += QLatin1String("\\\\");
            continue;
        case U'\n':
            out += QLatin1String("\\n");
            continue;
        case U'\t':
            out += QLatin1String("\\t");
            continue;
        case U'\r':
            out += QLatin1String("\\r");
            continue;
        case U'\0':
            out += QLatin1String("\\0");
            continue;
        case 0x07:
            out += QLatin1String("\\a");
            continue;
        case 0x08:
            out += QLatin1String("\\b");
            continue;
        case 0x0b:
            out += QLatin1String("\\v");
            continue;
        case 0x0c:
            out += QLatin1String("\\f");
            continue;
        case 0x1b:
            out += QLatin1String("\\e");
            continue;
        case 0x85:
            out += QLatin1String("\\N");
            continue;
        case 0xa0:
            out += QLatin1String("\\_");
            continue;
        case 0x2028:
            out += QLatin1String("\\L");
            continue;
        case 0x2029:
            out += QLatin1String("\\P");
            continue;
        default:
            break;
        }
        if (c >= 0x20 && c <= 0x7e) {
            out += QChar(char16_t(c));
        } else if (c <= 0xff) {
            out += QStringLiteral("\\x")
                + QStringLiteral("%1").arg(uint(c), 2, 16, QLatin1Char('0')).toUpper();
        } else if (c <= 0xffff) {
            out += QStringLiteral("\\u")
                + QStringLiteral("%1").arg(uint(c), 4, 16, QLatin1Char('0')).toUpper();
        } else {
            out += QStringLiteral("\\U")
                + QStringLiteral("%1").arg(uint(c), 8, 16, QLatin1Char('0')).toUpper();
        }
    }
    out += QLatin1Char('"');
    return out;
}

QString scalar(const Value &value)
{
    switch (value.type()) {
    case Value::Type::Null:
        return QStringLiteral("null");
    case Value::Type::Bool:
        return *value.asBool() ? QStringLiteral("true") : QStringLiteral("false");
    case Value::Type::Int:
    case Value::Type::UInt:
    case Value::Type::Float:
        return yamlNumber(value);
    case Value::Type::String:
        return yamlString(*value.asString());
    case Value::Type::Map:
        return QStringLiteral("{}");
    case Value::Type::Seq:
        return QStringLiteral("[]");
    }
    return {};
}

bool isBlock(const Value &value)
{
    if (const auto *m = value.asMapping()) {
        return !m->isEmpty();
    }
    if (const auto *s = value.asSequence()) {
        return !s->empty();
    }
    return false;
}

void sequence(const Sequence &items, int indent, bool inlineFirst, QString &out);

void mapping(const Mapping &m, int indent, bool inlineFirst, QString &out)
{
    bool first = true;
    for (const auto &[key, value] : m.items()) {
        if (!(inlineFirst && first)) {
            out += QString(indent, QLatin1Char(' '));
        }
        first = false;
        out += scalar(key);
        out += QLatin1Char(':');
        if (const auto *child = value.asMapping(); child != nullptr && !child->isEmpty()) {
            out += QLatin1Char('\n');
            mapping(*child, indent + 2, false, out);
        } else if (const auto *items = value.asSequence(); items != nullptr && !items->empty()) {
            out += QLatin1Char('\n');
            sequence(*items, indent, false, out);
        } else {
            out += QLatin1Char(' ');
            out += scalar(value);
            out += QLatin1Char('\n');
        }
    }
}

void sequence(const Sequence &items, int indent, bool inlineFirst, QString &out)
{
    bool first = true;
    for (const Value &item : items) {
        if (!(inlineFirst && first)) {
            out += QString(indent, QLatin1Char(' '));
        }
        first = false;
        out += QLatin1String("- ");
        if (const auto *child = item.asMapping(); child != nullptr && isBlock(item)) {
            mapping(*child, indent + 2, true, out);
        } else if (const auto *seq = item.asSequence(); seq != nullptr && isBlock(item)) {
            sequence(*seq, indent + 2, true, out);
        } else {
            out += scalar(item);
            out += QLatin1Char('\n');
        }
    }
}

} // namespace

QString yamlNumber(const Value &number)
{
    if (const auto *i = number.asInt()) {
        return QString::number(*i);
    }
    if (const auto *u = number.asUInt()) {
        return QString::number(*u);
    }
    const double f = number.numberAsDouble().value_or(NAN);
    if (std::isnan(f)) {
        return QStringLiteral(".nan");
    }
    if (std::isinf(f)) {
        return f > 0 ? QStringLiteral(".inf") : QStringLiteral("-.inf");
    }
    QString repr = py::floatRepr(f);
    const qsizetype e = repr.indexOf(QLatin1Char('e'));
    if (e < 0) {
        return repr;
    }
    QString mantissa = repr.left(e);
    QString exp = repr.mid(e + 1);
    if (!mantissa.contains(QLatin1Char('.'))) {
        mantissa += QLatin1String(".0");
    }
    if (!exp.startsWith(QLatin1Char('-'))) {
        exp.prepend(QLatin1Char('+'));
    }
    return mantissa + QLatin1Char('e') + exp;
}

QString yamlString(const QString &s)
{
    for (QChar c : s) {
        if (!printableAscii(c)) {
            return doubleQuoted(s);
        }
    }
    if (plainOk(s)) {
        return s;
    }
    QString escaped = s;
    escaped.replace(QLatin1Char('\''), QLatin1String("''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

QString emitYaml(const Value &value)
{
    QString out;
    if (const auto *m = value.asMapping(); m != nullptr && !m->isEmpty()) {
        mapping(*m, 0, false, out);
    } else if (const auto *s = value.asSequence(); s != nullptr && !s->empty()) {
        sequence(*s, 0, false, out);
    } else {
        out = scalar(value) + QLatin1Char('\n');
    }
    return out;
}

} // namespace ghostrun::timer
