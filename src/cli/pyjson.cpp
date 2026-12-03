#include "cli/pyjson.h"

#include "timer/py.h"

#include <algorithm>

namespace ghostrun::cli {

namespace {

void write(const timer::Value &value, int indent, QString &out)
{
    using timer::Value;
    auto pad = [](int n) { return QString(qsizetype(n) * 2, QLatin1Char(' ')); };
    switch (value.type()) {
    case Value::Type::Null:
        out += QLatin1String("null");
        return;
    case Value::Type::Bool:
        out += *value.asBool() ? QLatin1String("true") : QLatin1String("false");
        return;
    case Value::Type::Int:
        out += QString::number(*value.asInt());
        return;
    case Value::Type::UInt:
        out += timer::py::floatRepr(double(*value.asUInt()));
        return;
    case Value::Type::Float:
        out += timer::py::floatRepr(*value.asFloat());
        return;
    case Value::Type::String:
        out += timer::py::jsonString(*value.asString());
        return;
    case Value::Type::Seq: {
        const auto &items = *value.asSequence();
        if (items.empty()) {
            out += QLatin1String("[]");
            return;
        }
        out += QLatin1Char('[');
        bool first = true;
        for (const auto &item : items) {
            out += first ? QLatin1String("\n") : QLatin1String(",\n");
            first = false;
            out += pad(indent + 1);
            write(item, indent + 1, out);
        }
        out += QLatin1Char('\n') + pad(indent) + QLatin1Char(']');
        return;
    }
    case Value::Type::Map: {
        const auto &items = value.asMapping()->items();
        if (items.empty()) {
            out += QLatin1String("{}");
            return;
        }
        std::vector<std::pair<QString, const Value *>> sorted;
        sorted.reserve(items.size());
        for (const auto &[k, v] : items) {
            sorted.emplace_back(k.asString() != nullptr ? *k.asString() : QString(), &v);
        }
        // serde_json's map sorts keys by their UTF-8 bytes.
        std::stable_sort(sorted.begin(), sorted.end(),
            [](const auto &a, const auto &b) { return a.first.toUtf8() < b.first.toUtf8(); });
        out += QLatin1Char('{');
        bool first = true;
        for (const auto &[k, v] : sorted) {
            out += first ? QLatin1String("\n") : QLatin1String(",\n");
            first = false;
            out += pad(indent + 1) + timer::py::jsonString(k) + QLatin1String(": ");
            write(*v, indent + 1, out);
        }
        out += QLatin1Char('\n') + pad(indent) + QLatin1Char('}');
        return;
    }
    }
}

} // namespace

QString pythonJson(const timer::Value &value)
{
    QString out;
    write(value, 0, out);
    return out;
}

} // namespace ghostrun::cli
