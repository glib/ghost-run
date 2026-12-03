#pragma once

// rtimer's command line, read the way the Rust tool's clap 4 definition
// reads it: the same help, the same errors (word for word, usage lines and
// tips included) and the same exit codes (0 for help, 2 for a usage error).
// Only what rtimer's arguments use is modelled: long options, `-h`, one
// global (`--db`), required / required-unless / conflicts / requires, and the
// value parsers below.

#include <QHash>
#include <QString>
#include <QStringList>
#include <cstdint>
#include <optional>
#include <vector>

namespace ghostrun::cli {

/// How an argument's value is read (each with clap's own error text).
enum class ValueKind : std::uint8_t {
    Flag, ///< no value (`--json`)
    Text, ///< any string, empty included
    Path, ///< any non-empty string (`PathBuf`)
    Choice, ///< one of `choices` (`ValueEnum`)
    PyFloat, ///< Python `float()` (`--fps`, which also takes `-5`)
    Float, ///< Rust `f64`
    Int, ///< Rust `i64`
    Count, ///< Rust `u32`, at least 1
    Size, ///< `WIDTHxHEIGHT`, both even
};

struct ArgSpec {
    QString name; ///< the long name, without `--`
    ValueKind kind = ValueKind::Text;
    bool required = false;
    QString requiredUnless;
    QString conflictsWith;
    QString needs; ///< clap's `requires`
    QStringList choices;
};

struct CommandSpec {
    QString name;
    std::vector<ArgSpec> args; ///< in definition order, without `--db`
};

/// rtimer's subcommands, in clap's order (`help` is not one of them).
const std::vector<CommandSpec> &commands();

/// What a command line asks for: a command to run, or text to print.
struct Parsed {
    QString command;
    QString db = QStringLiteral("timer_db.yaml");
    QHash<QString, QString> values;
    QStringList flags;

    [[nodiscard]] bool has(const QString &name) const { return values.contains(name); }
    [[nodiscard]] QString value(const QString &name) const { return values.value(name); }
    [[nodiscard]] std::optional<QString> optional(const QString &name) const;
    [[nodiscard]] bool flag(const QString &name) const { return flags.contains(name); }
};

struct ParseResult {
    std::optional<Parsed> parsed;
    QString text; ///< help (stdout) or an error (stderr) when there's nothing to run
    int exitCode = 0;
};

ParseResult parseArgs(const QStringList &args);

/// Help texts (from the Rust tool's `--help`).
QString topHelp();
QString commandHelp(const QString &command);
QString helpHelp();

/// Values the parser has already checked.
double floatValue(const QString &value); ///< `ValueKind::Float`
std::int64_t intValue(const QString &value); ///< `ValueKind::Int` and `Count`
std::pair<int, int> sizeValue(const QString &value); ///< `ValueKind::Size`

/// `strsim::jaro`, which clap's "a similar ... exists" tips use.
double jaro(const QString &a, const QString &b);

} // namespace ghostrun::cli
