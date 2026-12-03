#pragma once

// JSON written the way serde_json writes it, so files the Rust app also reads
// and compares (the ingest journal, its reports) come out byte for byte the
// same: struct fields in declaration order, `serde_json::Value` maps with
// sorted keys, ryu's shortest floats (`1.0`, `1e21`), serde_json's escapes,
// and `to_string_pretty`'s two-space layout. Reading goes through
// QJsonDocument.

#include <QAnyStringView>
#include <QJsonValue>
#include <QString>
#include <cstdint>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

namespace ghostrun {

class Json {
public:
    using Array = std::vector<Json>;
    using Object = std::vector<std::pair<QString, Json>>; ///< in the order written

    Json() = default; ///< null
    Json(std::nullptr_t) { }
    Json(bool v)
        : m_value(v)
    {
    }
    Json(int v)
        : m_value(std::int64_t {v})
    {
    }
    Json(std::int64_t v)
        : m_value(v)
    {
    }
    Json(std::uint64_t v)
        : m_value(v)
    {
    }
    Json(unsigned v)
        : m_value(std::uint64_t {v})
    {
    }
    Json(long long v)
        : m_value(static_cast<std::int64_t>(v))
    {
    }
    Json(unsigned long long v)
        : m_value(static_cast<std::uint64_t>(v))
    {
    }
    Json(double v)
        : m_value(v)
    {
    }
    Json(QString v)
        : m_value(std::move(v))
    {
    }
    Json(const char *v)
        : m_value(QString::fromUtf8(v))
    {
    }
    Json(Array v)
        : m_value(std::move(v))
    {
    }
    Json(Object v)
        : m_value(std::move(v))
    {
    }

    /// A `serde_json::Value`: maps sorted by key, integers kept as integers.
    static Json fromQt(const QJsonValue &value);
    /// Parses `text` as one JSON value, as `fromQt` reads it.
    static std::optional<Json> parse(const QByteArray &text, QString *error = nullptr);

    [[nodiscard]] bool isNull() const { return std::holds_alternative<std::nullptr_t>(m_value); }
    /// `Value::as_str`.
    [[nodiscard]] std::optional<QString> string() const;
    /// `Value::as_u64`: a non-negative integer.
    [[nodiscard]] std::optional<std::uint64_t> u64() const;
    /// `Value::as_i64`.
    [[nodiscard]] std::optional<std::int64_t> i64() const;
    [[nodiscard]] std::optional<double> number() const;
    [[nodiscard]] std::optional<bool> boolean() const;
    [[nodiscard]] const Array *array() const { return std::get_if<Array>(&m_value); }
    [[nodiscard]] const Object *object() const { return std::get_if<Object>(&m_value); }
    /// `value["key"]`: the field, or null when there is none (or this isn't an object).
    [[nodiscard]] const Json &operator[](QAnyStringView key) const;
    [[nodiscard]] const Json &operator[](const char *key) const { return (*this)[QLatin1StringView(key)]; }
    /// `Value::get` on an object: the field, if there is one.
    [[nodiscard]] const Json *get(QAnyStringView key) const;
    /// The same value with every object's keys sorted, as `serde_json::json!` stores them.
    [[nodiscard]] Json sorted() const;

    /// `serde_json::Value`'s equality: integers compare by value, floats only with floats.
    friend bool operator==(const Json &a, const Json &b);

    /// `serde_json::to_string`.
    [[nodiscard]] QByteArray compact() const;
    /// `serde_json::to_string_pretty`.
    [[nodiscard]] QByteArray pretty() const;

private:
    void write(QByteArray &out, int indent) const;

    std::variant<std::nullptr_t, bool, std::int64_t, std::uint64_t, double, QString, Array, Object> m_value;
};

/// An optional value, or null.
template<class T> Json orNull(const std::optional<T> &v)
{
    return v ? Json(*v) : Json();
}

/// ryu's shortest round-trip text for a finite double, as Rust prints an
/// `f64` into JSON or TOML: `1.0`, `0.1`, `1e21`, `1.5e-7`.
QByteArray shortestDouble(double value);

/// Rust's `Display` for an `f64`: the shortest digits, never an exponent
/// (`30`, `0.2`, `1000000000000000000000`).
QString displayDouble(double value);

/// Rust's `{:.N}` for an `f64`: `digits` decimals, exact ties to even
/// (`0.25` → `0.2`), as printf in the C locale rounds.
QString fixedDouble(double value, int digits);

} // namespace ghostrun
