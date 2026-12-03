#include "timer/py.h"

#include <charconv>
#include <cmath>
#include <string>

namespace ghostrun::timer::py {

namespace {

std::optional<double> parseRustFloat(const QString &text)
{
    // Rust's f64 parser: decimal or exponent forms, `inf`/`infinity`/`nan`
    // (any case), an optional sign; no hex, no spaces.
    const QString &t = text;
    if (t.isEmpty()) {
        return std::nullopt;
    }
    const QString lower = t.toLower();
    QString body = lower;
    double sign = 1.0;
    if (body.startsWith(QLatin1Char('+')) || body.startsWith(QLatin1Char('-'))) {
        sign = body.startsWith(QLatin1Char('-')) ? -1.0 : 1.0;
        body.remove(0, 1);
    }
    if (body == QLatin1String("inf") || body == QLatin1String("infinity")) {
        return sign * INFINITY;
    }
    if (body == QLatin1String("nan")) {
        return std::copysign(NAN, sign);
    }
    for (QChar c : body) {
        if (!(c.isDigit() && c.unicode() < 128) && c != QLatin1Char('.') && c != QLatin1Char('e')
            && c != QLatin1Char('+') && c != QLatin1Char('-')) {
            return std::nullopt;
        }
    }
    if (body.isEmpty() || body == QLatin1String(".")) {
        return std::nullopt;
    }
    // Rust needs a digit in the mantissa (".e5" and "e5" fail).
    const qsizetype e = body.indexOf(QLatin1Char('e'));
    const QString mantissa = e < 0 ? body : body.left(e);
    bool anyDigit = false;
    for (QChar c : mantissa) {
        anyDigit = anyDigit || c.isDigit();
    }
    if (!anyDigit) {
        return std::nullopt;
    }
    const std::string s = body.toStdString();
    double out = 0;
    const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), out);
    if (ec == std::errc::result_out_of_range) {
        // Overflow is infinity, underflow zero, as in Rust.
        const bool negativeExponent = e >= 0 && body.mid(e + 1).startsWith(QLatin1Char('-'));
        return sign * (negativeExponent ? 0.0 : INFINITY);
    }
    if (ec != std::errc() || ptr != s.data() + s.size()) {
        return std::nullopt;
    }
    return sign * out;
}

} // namespace

std::optional<QString> toStr(const Value &value)
{
    switch (value.type()) {
    case Value::Type::String:
        return *value.asString();
    case Value::Type::Bool:
        return *value.asBool() ? QStringLiteral("True") : QStringLiteral("False");
    case Value::Type::Null:
        return QStringLiteral("None");
    case Value::Type::Int:
        return QString::number(*value.asInt());
    case Value::Type::UInt:
        return QString::number(*value.asUInt());
    case Value::Type::Float:
        return floatRepr(*value.asFloat());
    case Value::Type::Seq:
    case Value::Type::Map:
        break;
    }
    return std::nullopt;
}

std::optional<std::int64_t> toInt(const Value &value)
{
    switch (value.type()) {
    case Value::Type::Int:
        return *value.asInt();
    case Value::Type::UInt:
        return std::nullopt; // doesn't fit, as serde's as_i64
    case Value::Type::Float: {
        const double f = *value.asFloat();
        if (!std::isfinite(f)) {
            return std::nullopt;
        }
        const double t = std::trunc(f);
        // Rust's `as i64` saturates.
        if (t >= 9223372036854775807.0) {
            return INT64_MAX;
        }
        if (t <= -9223372036854775808.0) {
            return INT64_MIN;
        }
        return std::int64_t(t);
    }
    case Value::Type::String: {
        QString s = value.asString()->trimmed();
        s.remove(QLatin1Char('_'));
        const std::string bytes = s.toStdString();
        const char *begin = bytes.data();
        const char *end = begin + bytes.size();
        if (begin != end && *begin == '+') {
            ++begin;
            if (begin != end && (*begin == '+' || *begin == '-')) {
                return std::nullopt;
            }
        }
        std::int64_t out = 0;
        const auto [ptr, ec] = std::from_chars(begin, end, out);
        if (ec != std::errc() || ptr != end || begin == end) {
            return std::nullopt;
        }
        return out;
    }
    case Value::Type::Bool:
        return *value.asBool() ? 1 : 0;
    case Value::Type::Null:
    case Value::Type::Seq:
    case Value::Type::Map:
        break;
    }
    return std::nullopt;
}

std::optional<double> toFloat(const Value &value)
{
    switch (value.type()) {
    case Value::Type::Int:
    case Value::Type::UInt:
    case Value::Type::Float:
        return value.numberAsDouble();
    case Value::Type::String: {
        const QString t = value.asString()->trimmed().toLower();
        if (t == QLatin1String("nan") || t == QLatin1String("+nan") || t == QLatin1String("-nan")) {
            return NAN;
        }
        if (t == QLatin1String("inf") || t == QLatin1String("+inf") || t == QLatin1String("infinity")
            || t == QLatin1String("+infinity")) {
            return INFINITY;
        }
        if (t == QLatin1String("-inf") || t == QLatin1String("-infinity")) {
            return -INFINITY;
        }
        QString cleaned = t;
        cleaned.remove(QLatin1Char('_'));
        return parseRustFloat(cleaned);
    }
    case Value::Type::Bool:
        return *value.asBool() ? 1.0 : 0.0;
    case Value::Type::Null:
    case Value::Type::Seq:
    case Value::Type::Map:
        break;
    }
    return std::nullopt;
}

bool truthy(const Value &value)
{
    switch (value.type()) {
    case Value::Type::Null:
        return false;
    case Value::Type::Bool:
        return *value.asBool();
    case Value::Type::Int:
    case Value::Type::UInt:
    case Value::Type::Float: {
        const auto f = value.numberAsDouble();
        return f.has_value() && *f != 0.0;
    }
    case Value::Type::String:
        return !value.asString()->isEmpty();
    case Value::Type::Seq:
        return !value.asSequence()->empty();
    case Value::Type::Map:
        return !value.asMapping()->isEmpty();
    }
    return false;
}

QString repr(const Value *value)
{
    if (value == nullptr) {
        return QStringLiteral("None");
    }
    if (const QString *s = value->asString()) {
        return QLatin1Char('\'') + *s + QLatin1Char('\'');
    }
    return toStr(*value).value_or(QStringLiteral("..."));
}

QString floatRepr(double f)
{
    if (std::isnan(f)) {
        return QStringLiteral("nan");
    }
    if (std::isinf(f)) {
        return f > 0 ? QStringLiteral("inf") : QStringLiteral("-inf");
    }
    if (f == 0.0) {
        return std::signbit(f) ? QStringLiteral("-0.0") : QStringLiteral("0.0");
    }
    // Shortest round-trip digits and the decimal exponent.
    char buf[64];
    const auto res = std::to_chars(buf, buf + sizeof buf, f, std::chars_format::scientific);
    std::string sci(buf, res.ptr);
    const bool negative = sci.front() == '-';
    if (negative) {
        sci.erase(0, 1);
    }
    const auto ePos = sci.find('e');
    std::string digits = sci.substr(0, ePos);
    digits.erase(std::remove(digits.begin(), digits.end(), '.'), digits.end());
    const int exp = std::stoi(sci.substr(ePos + 1));
    std::string out = negative ? "-" : "";
    const double a = std::fabs(f);
    if (a >= 1e16 || a < 1e-4) {
        out += digits.substr(0, 1);
        if (digits.size() > 1) {
            out += "." + digits.substr(1);
        }
        out += "e" + std::to_string(exp);
    } else if (exp >= 0) {
        const auto intLen = std::size_t(exp) + 1;
        if (digits.size() <= intLen) {
            out += digits + std::string(intLen - digits.size(), '0') + ".0";
        } else {
            out += digits.substr(0, intLen) + "." + digits.substr(intLen);
        }
    } else {
        out += "0." + std::string(std::size_t(-exp - 1), '0') + digits;
    }
    return QString::fromStdString(out);
}

QString jsonString(const QString &s)
{
    QString out;
    out.reserve(s.size() + 2);
    out += QLatin1Char('"');
    for (const QChar c : s) {
        const char16_t u = c.unicode();
        switch (u) {
        case u'"':
            out += QLatin1String("\\\"");
            break;
        case u'\\':
            out += QLatin1String("\\\\");
            break;
        case u'\n':
            out += QLatin1String("\\n");
            break;
        case u'\r':
            out += QLatin1String("\\r");
            break;
        case u'\t':
            out += QLatin1String("\\t");
            break;
        case u'\b':
            out += QLatin1String("\\b");
            break;
        case u'\f':
            out += QLatin1String("\\f");
            break;
        default:
            if (u < 0x20 || u > 0x7e) {
                // UTF-16 code units, surrogates included, as Python writes them.
                out += QStringLiteral("\\u%1").arg(uint(u), 4, 16, QLatin1Char('0'));
            } else {
                out += c;
            }
        }
    }
    out += QLatin1Char('"');
    return out;
}

std::int64_t roundHalfEven(double x)
{
    return std::int64_t(std::nearbyint(x));
}

} // namespace ghostrun::timer::py
