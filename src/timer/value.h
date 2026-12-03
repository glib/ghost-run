#pragma once

// YAML values as the run database holds them, read and written exactly as the
// Rust code did with serde_norway: plain scalars resolve by YAML 1.2's core
// schema (`true`, `null`, `0x1F`, `1e5`), quoted ones are always strings, and
// mappings keep their order. `emitYaml` writes PyYAML's
// `safe_dump(sort_keys=False)` layout (decision 0010: files stay the same).

#include "base/error.h"

#include <QString>
#include <cstdint>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

namespace ghostrun::timer {

class Value;
using Sequence = std::vector<Value>;

/// An ordered mapping. Inserting an existing key replaces its value in place.
class Mapping {
public:
    using Item = std::pair<Value, Value>;

    [[nodiscard]] const Value *get(QStringView key) const;
    [[nodiscard]] const Value *find(const Value &key) const;
    void insert(Value key, Value value);
    void insert(const QString &key, Value value);
    [[nodiscard]] bool isEmpty() const;
    [[nodiscard]] std::size_t size() const;
    [[nodiscard]] const std::vector<Item> &items() const { return m_items; }
    bool operator==(const Mapping &other) const;

private:
    std::vector<Item> m_items;
};

class Value {
public:
    enum class Type { Null, Bool, Int, UInt, Float, String, Seq, Map };

    Value() = default;
    Value(std::nullptr_t) { }
    Value(bool b)
        : m_v(b)
    {
    }
    Value(int i)
        : m_v(std::int64_t(i))
    {
    }
    Value(std::int64_t i)
        : m_v(i)
    {
    }
    Value(long long i)
        : m_v(std::int64_t(i))
    {
    }
    Value(unsigned int u)
        : m_v(std::int64_t(u))
    {
    }
    Value(unsigned long long u)
        : Value(std::uint64_t(u))
    {
    }
    Value(std::uint64_t u)
        : m_v(u)
    {
        if (u <= std::uint64_t(INT64_MAX)) {
            m_v = std::int64_t(u);
        }
    }
    Value(double f)
        : m_v(f)
    {
    }
    Value(QString s)
        : m_v(std::move(s))
    {
    }
    Value(const char *s)
        : m_v(QString::fromUtf8(s))
    {
    }
    Value(Sequence s)
        : m_v(std::move(s))
    {
    }
    Value(Mapping m)
        : m_v(std::move(m))
    {
    }

    [[nodiscard]] Type type() const { return Type(m_v.index()); }
    [[nodiscard]] bool isNull() const { return type() == Type::Null; }
    [[nodiscard]] bool isNumber() const
    {
        return type() == Type::Int || type() == Type::UInt || type() == Type::Float;
    }
    [[nodiscard]] bool isString() const { return type() == Type::String; }
    [[nodiscard]] const bool *asBool() const { return std::get_if<bool>(&m_v); }
    [[nodiscard]] const std::int64_t *asInt() const { return std::get_if<std::int64_t>(&m_v); }
    [[nodiscard]] const std::uint64_t *asUInt() const { return std::get_if<std::uint64_t>(&m_v); }
    [[nodiscard]] const double *asFloat() const { return std::get_if<double>(&m_v); }
    [[nodiscard]] const QString *asString() const { return std::get_if<QString>(&m_v); }
    [[nodiscard]] const Sequence *asSequence() const { return std::get_if<Sequence>(&m_v); }
    [[nodiscard]] const Mapping *asMapping() const { return std::get_if<Mapping>(&m_v); }
    /// Any number as a double (serde's `as_f64`).
    [[nodiscard]] std::optional<double> numberAsDouble() const;

    bool operator==(const Value &other) const { return m_v == other.m_v; }

private:
    std::variant<std::monostate, bool, std::int64_t, std::uint64_t, double, QString, Sequence, Mapping> m_v;
};

// Defined here, where Value is complete (clang instantiates std::pair eagerly).
inline bool Mapping::isEmpty() const
{
    return m_items.empty();
}
inline std::size_t Mapping::size() const
{
    return m_items.size();
}

/// Parses one YAML document. Empty text is null.
Result<Value> parseYaml(const QString &text);

/// What a plain (unquoted, untagged) scalar reads as.
Value resolvePlainScalar(const QString &text);

/// The value as PyYAML's `safe_dump(sort_keys=False)` writes it.
QString emitYaml(const Value &value);

/// How the emitter writes one string (plain, single- or double-quoted).
QString yamlString(const QString &s);

/// How the emitter writes a number.
QString yamlNumber(const Value &number);

} // namespace ghostrun::timer
