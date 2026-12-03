#include "base/json.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>
#include <QVariant>
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <format>
#include <limits>

namespace ghostrun {

Json Json::fromQt(const QJsonValue &value)
{
    switch (value.type()) {
    case QJsonValue::Bool:
        return value.toBool();
    case QJsonValue::Double: {
        // Qt keeps integers it read as integers; serde_json does too.
        const QVariant v = value.toVariant();
        if (v.typeId() == QMetaType::LongLong || v.typeId() == QMetaType::Int) {
            return Json(v.toLongLong());
        }
        if (v.typeId() == QMetaType::ULongLong) {
            return Json(static_cast<std::uint64_t>(v.toULongLong()));
        }
        return value.toDouble();
    }
    case QJsonValue::String:
        return value.toString();
    case QJsonValue::Array: {
        Array out;
        for (const auto &v : value.toArray()) {
            out.push_back(fromQt(v));
        }
        return out;
    }
    case QJsonValue::Object: {
        const QJsonObject o = value.toObject();
        QStringList keys = o.keys();
        // serde_json's map is a BTreeMap<String, _>: UTF-8 byte order.
        std::ranges::sort(keys, [](const QString &a, const QString &b) { return a.toUtf8() < b.toUtf8(); });
        Object out;
        for (const QString &k : keys) {
            out.emplace_back(k, fromQt(o.value(k)));
        }
        return out;
    }
    case QJsonValue::Null:
    case QJsonValue::Undefined:
        break;
    }
    return {};
}

std::optional<Json> Json::parse(const QByteArray &text, QString *error)
{
    // QJsonDocument takes only arrays and objects at the top: wrap the value.
    QJsonParseError e {};
    const QJsonDocument doc = QJsonDocument::fromJson("[" + text + "]", &e);
    if (e.error != QJsonParseError::NoError || !doc.isArray() || doc.array().size() != 1) {
        if (error != nullptr) {
            *error = e.error != QJsonParseError::NoError ? e.errorString()
                                                         : QStringLiteral("expected one value");
        }
        return std::nullopt;
    }
    return fromQt(doc.array().at(0));
}

std::optional<QString> Json::string() const
{
    if (const auto *s = std::get_if<QString>(&m_value)) {
        return *s;
    }
    return std::nullopt;
}

std::optional<std::uint64_t> Json::u64() const
{
    if (const auto *n = std::get_if<std::uint64_t>(&m_value)) {
        return *n;
    }
    if (const auto *n = std::get_if<std::int64_t>(&m_value); n != nullptr && *n >= 0) {
        return static_cast<std::uint64_t>(*n);
    }
    return std::nullopt;
}

std::optional<std::int64_t> Json::i64() const
{
    if (const auto *n = std::get_if<std::int64_t>(&m_value)) {
        return *n;
    }
    if (const auto *n = std::get_if<std::uint64_t>(&m_value);
        n != nullptr && *n <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
        return static_cast<std::int64_t>(*n);
    }
    return std::nullopt;
}

std::optional<double> Json::number() const
{
    if (const auto *n = std::get_if<double>(&m_value)) {
        return *n;
    }
    if (const auto *n = std::get_if<std::int64_t>(&m_value)) {
        return static_cast<double>(*n);
    }
    if (const auto *n = std::get_if<std::uint64_t>(&m_value)) {
        return static_cast<double>(*n);
    }
    return std::nullopt;
}

std::optional<bool> Json::boolean() const
{
    if (const auto *b = std::get_if<bool>(&m_value)) {
        return *b;
    }
    return std::nullopt;
}

const Json *Json::get(QAnyStringView key) const
{
    if (const auto *o = object()) {
        for (const auto &[k, v] : *o) {
            if (QAnyStringView(k) == key) {
                return &v;
            }
        }
    }
    return nullptr;
}

const Json &Json::operator[](QAnyStringView key) const
{
    static const Json Null;
    const Json *v = get(key);
    return v != nullptr ? *v : Null;
}

Json Json::sorted() const
{
    if (const auto *a = array()) {
        Array out;
        for (const Json &v : *a) {
            out.push_back(v.sorted());
        }
        return out;
    }
    if (const auto *o = object()) {
        Object out;
        for (const auto &[k, v] : *o) {
            out.emplace_back(k, v.sorted());
        }
        std::ranges::stable_sort(
            out, [](const auto &a, const auto &b) { return a.first.toUtf8() < b.first.toUtf8(); });
        return out;
    }
    return *this;
}

bool operator==(const Json &a, const Json &b)
{
    const auto ai = a.i64();
    const auto bi = b.i64();
    const bool aInt
        = std::holds_alternative<std::int64_t>(a.m_value) || std::holds_alternative<std::uint64_t>(a.m_value);
    const bool bInt
        = std::holds_alternative<std::int64_t>(b.m_value) || std::holds_alternative<std::uint64_t>(b.m_value);
    if (aInt || bInt) {
        if (!aInt || !bInt) {
            return false;
        }
        if (ai && bi) {
            return *ai == *bi;
        }
        return a.u64() == b.u64();
    }
    return a.m_value == b.m_value;
}

namespace {

/// The shortest digits that read back as |value| (non-zero, finite), and
/// the power of ten of their first digit: 1.25 is {"125", 0}.
std::pair<std::string, int> shortestDigits(double value)
{
    std::array<char, 64> buf {};
    const auto r
        = std::to_chars(buf.data(), buf.data() + buf.size(), std::abs(value), std::chars_format::scientific);
    const std::string_view sci(buf.data(), r.ptr);
    const auto e = sci.find('e');
    std::string digits;
    for (const char c : sci.substr(0, e)) {
        if (c != '.') {
            digits += c;
        }
    }
    int exponent = 0;
    std::from_chars(sci.data() + e + 1 + (sci[e + 1] == '+' ? 1 : 0), sci.data() + sci.size(), exponent);
    return {digits, exponent};
}

} // namespace

QByteArray shortestDouble(double value)
{
    if (value == 0) {
        return std::signbit(value) ? QByteArrayLiteral("-0.0") : QByteArrayLiteral("0.0");
    }
    const auto [digits, exponent] = shortestDigits(value);
    const int length = static_cast<int>(digits.size());
    const int k = exponent - (length - 1); // value = digits × 10^k
    const int kk = length + k;
    std::string out = value < 0 ? "-" : "";
    if (k >= 0 && kk <= 16) {
        out += digits + std::string(static_cast<std::size_t>(k), '0') + ".0";
    } else if (kk > 0 && kk <= 16) {
        out += digits.substr(0, static_cast<std::size_t>(kk)) + "."
            + digits.substr(static_cast<std::size_t>(kk));
    } else if (kk > -5 && kk <= 0) {
        out += "0." + std::string(static_cast<std::size_t>(-kk), '0') + digits;
    } else if (length == 1) {
        out += digits + "e" + std::to_string(kk - 1);
    } else {
        out += digits.substr(0, 1) + "." + digits.substr(1) + "e" + std::to_string(kk - 1);
    }
    return QByteArray::fromStdString(out);
}

QString displayDouble(double value)
{
    if (std::isnan(value)) {
        return QStringLiteral("NaN");
    }
    if (std::isinf(value)) {
        return value < 0 ? QStringLiteral("-inf") : QStringLiteral("inf");
    }
    if (value == 0) {
        return std::signbit(value) ? QStringLiteral("-0") : QStringLiteral("0");
    }
    const auto [digits, exponent] = shortestDigits(value);
    const int length = static_cast<int>(digits.size());
    const int point = exponent + 1; // digits before the decimal point
    std::string out = value < 0 ? "-" : "";
    if (point >= length) {
        out += digits + std::string(static_cast<std::size_t>(point - length), '0');
    } else if (point > 0) {
        out += digits.substr(0, static_cast<std::size_t>(point)) + "."
            + digits.substr(static_cast<std::size_t>(point));
    } else {
        out += "0." + std::string(static_cast<std::size_t>(-point), '0') + digits;
    }
    return QString::fromStdString(out);
}

namespace {

void writeString(QByteArray &out, const QString &s)
{
    static constexpr char Hex[] = "0123456789abcdef";
    out += '"';
    for (const char c : s.toUtf8()) {
        const auto b = static_cast<unsigned char>(c);
        switch (b) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\b':
            out += "\\b";
            break;
        case '\t':
            out += "\\t";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\f':
            out += "\\f";
            break;
        case '\r':
            out += "\\r";
            break;
        default:
            if (b < 0x20) {
                out += "\\u00";
                out += Hex[b >> 4];
                out += Hex[b & 0xF];
            } else {
                out += c;
            }
        }
    }
    out += '"';
}

void newline(QByteArray &out, int indent)
{
    out += '\n';
    out += QByteArray(qsizetype {2} * indent, ' ');
}

} // namespace

void Json::write(QByteArray &out, int indent) const
{
    // indent < 0: compact.
    const bool pretty = indent >= 0;
    std::visit(
        [&](const auto &v) {
            using T = std::decay_t<decltype(v)>;
            if constexpr (std::is_same_v<T, std::nullptr_t>) {
                out += "null";
            } else if constexpr (std::is_same_v<T, bool>) {
                out += v ? "true" : "false";
            } else if constexpr (std::is_same_v<T, std::int64_t> || std::is_same_v<T, std::uint64_t>) {
                out += QByteArray::number(v);
            } else if constexpr (std::is_same_v<T, double>) {
                out += std::isfinite(v) ? shortestDouble(v) : QByteArrayLiteral("null");
            } else if constexpr (std::is_same_v<T, QString>) {
                writeString(out, v);
            } else if constexpr (std::is_same_v<T, Array>) {
                out += '[';
                for (std::size_t i = 0; i < v.size(); ++i) {
                    if (i > 0) {
                        out += ',';
                    }
                    if (pretty) {
                        newline(out, indent + 1);
                    }
                    v[i].write(out, pretty ? indent + 1 : -1);
                }
                if (pretty && !v.empty()) {
                    newline(out, indent);
                }
                out += ']';
            } else {
                out += '{';
                for (std::size_t i = 0; i < v.size(); ++i) {
                    if (i > 0) {
                        out += ',';
                    }
                    if (pretty) {
                        newline(out, indent + 1);
                    }
                    writeString(out, v[i].first);
                    out += pretty ? ": " : ":";
                    v[i].second.write(out, pretty ? indent + 1 : -1);
                }
                if (pretty && !v.empty()) {
                    newline(out, indent);
                }
                out += '}';
            }
        },
        m_value);
}

QByteArray Json::compact() const
{
    QByteArray out;
    write(out, -1);
    return out;
}

QByteArray Json::pretty() const
{
    QByteArray out;
    write(out, 0);
    return out;
}

QString fixedDouble(double value, int digits)
{
    return QString::fromStdString(std::format("{:.{}f}", value, digits));
}

} // namespace ghostrun
