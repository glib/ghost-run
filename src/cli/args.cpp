#include "cli/args.h"

#include "timer/py.h"
#include "timer/value.h"

#include <QRegularExpression>
#include <algorithm>
#include <cstdlib>
#include <limits>

namespace ghostrun::cli {

namespace {

using enum ValueKind;

const QString Db = QStringLiteral("db");
const QString Help = QStringLiteral("help");

ArgSpec arg(const char *name, ValueKind kind = Text)
{
    ArgSpec a;
    a.name = QString::fromLatin1(name);
    a.kind = kind;
    return a;
}

ArgSpec requiredArg(const char *name, ValueKind kind = Text)
{
    ArgSpec a = arg(name, kind);
    a.required = true;
    return a;
}

/// `SelectedArgs` and `--mode`, shared by the overlay commands and render.
std::vector<ArgSpec> selectedArgs()
{
    ArgSpec mode = arg("mode", Choice);
    mode.choices = {QStringLiteral("best_lap"), QStringLiteral("optimal")};
    return {requiredArg("course"), requiredArg("markers"), requiredArg("filename"),
        requiredArg("fps", PyFloat), arg("clip-id"), arg("date"), arg("capture-time"), arg("source-path"),
        mode};
}

std::vector<CommandSpec> makeCommands()
{
    std::vector<ArgSpec> render = selectedArgs();
    for (ArgSpec a :
        {requiredArg("out", Path), arg("source", Path), arg("size", Size), arg("pre-roll", Float),
            arg("hold", Float), arg("still", Int), arg("jobs", Count), arg("threads", Count)}) {
        render.push_back(std::move(a));
    }
    ArgSpec referenceRun = arg("reference-run");
    referenceRun.requiredUnless = QStringLiteral("reference-markers");
    referenceRun.conflictsWith = QStringLiteral("reference-markers");
    ArgSpec referenceMarkers = arg("reference-markers");
    referenceMarkers.needs = QStringLiteral("course");
    return {
        {.name = QStringLiteral("courses"), .args = {}},
        {.name = QStringLiteral("validate-db"), .args = {}},
        {.name = QStringLiteral("normalize-db"), .args = {}},
        {.name = QStringLiteral("runs"), .args = {arg("course")}},
        {.name = QStringLiteral("stats"), .args = {requiredArg("course"), arg("json", Flag)}},
        {.name = QStringLiteral("overlay-payload"), .args = selectedArgs()},
        {.name = QStringLiteral("overlay-text"), .args = selectedArgs()},
        {.name = QStringLiteral("render"), .args = render},
        {.name = QStringLiteral("auto-markers"),
            .args = {referenceRun, referenceMarkers, arg("reference-clip", Path), arg("course"),
                requiredArg("clip", Path), arg("out", Path), arg("cache-dir", Path), arg("no-cache", Flag)}},
    };
}

const ArgSpec &dbArg()
{
    static const ArgSpec a = arg("db", Path);
    return a;
}

QString display(const ArgSpec &a)
{
    if (a.kind == Flag) {
        return QStringLiteral("--") + a.name;
    }
    return QStringLiteral("--%1 <%2>")
        .arg(a.name, a.name.toUpper().replace(QLatin1Char('-'), QLatin1Char('_')));
}

/// clap's error: the message, an optional usage line, and the `--help` hint.
ParseResult usageError(const QString &message, const QString &usage = {}, bool tryHelp = true)
{
    QString text = QStringLiteral("error: ") + message;
    if (!usage.isEmpty()) {
        text += QStringLiteral("\n\nUsage: ") + usage;
    }
    text += tryHelp ? QStringLiteral("\n\nFor more information, try '--help'.\n") : QStringLiteral("\n");
    return {.parsed = std::nullopt, .text = text, .exitCode = 2};
}

ParseResult printed(const QString &help)
{
    return {.parsed = std::nullopt, .text = help, .exitCode = 0};
}

/// clap's `did_you_mean`: candidates above 0.7, least similar first.
QStringList didYouMean(const QString &value, const QStringList &candidates)
{
    std::vector<std::pair<double, QString>> found;
    for (const QString &c : candidates) {
        const double confidence = jaro(value, c);
        if (confidence > 0.7) {
            const auto at = std::ranges::find_if(found, [&](const auto &f) { return f.first > confidence; });
            found.insert(at, {confidence, c});
        }
    }
    QStringList out;
    for (const auto &f : found) {
        out << f.second;
    }
    return out;
}

QString suggestedValue(const QString &value, const QStringList &choices)
{
    const QStringList found = didYouMean(value, choices);
    return found.isEmpty() ? QString() : found.last();
}

QString possibleValues(const ArgSpec &a)
{
    return a.choices.isEmpty()
        ? QString()
        : QStringLiteral("\n  [possible values: %1]").arg(a.choices.join(QStringLiteral(", ")));
}

ParseResult valueRequired(const ArgSpec &a)
{
    return usageError(QStringLiteral("a value is required for '%1' but none was supplied").arg(display(a))
        + possibleValues(a));
}

ParseResult invalidValue(const ArgSpec &a, const QString &value, const QString &why)
{
    return usageError(QStringLiteral("invalid value '%1' for '%2': %3").arg(value, display(a), why));
}

/// Rust's `str::parse::<i64>`, with its error text.
std::optional<QString> intError(const QString &s, std::int64_t *out)
{
    if (s.isEmpty()) {
        return QStringLiteral("cannot parse integer from empty string");
    }
    qsizetype i = 0;
    bool negative = false;
    if (s[0] == u'+' || s[0] == u'-') {
        negative = s[0] == u'-';
        i = 1;
        if (s.size() == 1) {
            return QStringLiteral("invalid digit found in string");
        }
    }
    std::int64_t result = 0;
    for (; i < s.size(); ++i) {
        const char16_t c = s[i].unicode();
        std::int64_t mul = 0;
        const bool overflow = __builtin_mul_overflow(result, std::int64_t {10}, &mul);
        if (c < u'0' || c > u'9') {
            return QStringLiteral("invalid digit found in string");
        }
        const std::int64_t digit = c - u'0';
        if (overflow
            || (negative ? __builtin_sub_overflow(mul, digit, &result)
                         : __builtin_add_overflow(mul, digit, &result))) {
            return negative ? QStringLiteral("number too small to fit in target type")
                            : QStringLiteral("number too large to fit in target type");
        }
    }
    if (out != nullptr) {
        *out = result;
    }
    return std::nullopt;
}

/// Rust's `str::parse::<f64>` grammar, with its error text.
std::optional<QString> floatError(const QString &s)
{
    if (s.isEmpty()) {
        return QStringLiteral("cannot parse float from empty string");
    }
    static const QRegularExpression valid(
        QStringLiteral(R"(\A[+-]?(?:inf|infinity|nan|(?:\d+\.?\d*|\.\d+)(?:[eE][+-]?\d+)?)\z)"),
        QRegularExpression::CaseInsensitiveOption);
    if (!valid.match(s).hasMatch()) {
        return QStringLiteral("invalid float literal");
    }
    return std::nullopt;
}

/// `parse_size` in the Rust `render` command.
std::optional<std::pair<int, int>> parseSize(const QString &s, QString *why)
{
    const qsizetype x = s.indexOf(QRegularExpression(QStringLiteral("[xX]")));
    if (x < 0) {
        *why = QStringLiteral("size must be WIDTHxHEIGHT");
        return std::nullopt;
    }
    auto side = [](const QString &v) -> std::optional<int> {
        const QString t = v.trimmed();
        if (t.isEmpty() || t[0] == u'-') {
            return std::nullopt;
        }
        std::int64_t n = 0;
        if (intError(t, &n) || n <= 0 || n > std::numeric_limits<std::uint32_t>::max() || n % 2 != 0) {
            return std::nullopt;
        }
        return static_cast<int>(std::min<std::int64_t>(n, std::numeric_limits<int>::max()));
    };
    const auto w = side(s.left(x));
    const auto h = side(s.mid(x + 1));
    if (!w || !h) {
        *why = QStringLiteral("size must be WIDTHxHEIGHT, both even");
        return std::nullopt;
    }
    return std::pair {*w, *h};
}

/// The value parser's complaint about `value`, if it has one.
std::optional<ParseResult> checkValue(const ArgSpec &a, const QString &value)
{
    switch (a.kind) {
    case Flag:
    case Text:
        return std::nullopt;
    case Path:
        if (value.isEmpty()) {
            return valueRequired(a);
        }
        return std::nullopt;
    case Choice: {
        if (a.choices.contains(value)) {
            return std::nullopt;
        }
        if (value.isEmpty()) {
            return valueRequired(a);
        }
        QString message
            = QStringLiteral("invalid value '%1' for '%2'").arg(value, display(a)) + possibleValues(a);
        if (const QString s = suggestedValue(value, a.choices); !s.isEmpty()) {
            message += QStringLiteral("\n\n  tip: a similar value exists: '%1'").arg(s);
        }
        return usageError(message);
    }
    case PyFloat:
        if (!timer::py::toFloat(timer::Value(value))) {
            return invalidValue(a, value, QStringLiteral("invalid float value: '%1'").arg(value));
        }
        return std::nullopt;
    case Float:
        if (const auto why = floatError(value)) {
            return invalidValue(a, value, *why);
        }
        return std::nullopt;
    case Int:
        if (const auto why = intError(value, nullptr)) {
            return invalidValue(a, value, *why);
        }
        return std::nullopt;
    case Count: {
        std::int64_t n = 0;
        if (const auto why = intError(value, &n)) {
            return invalidValue(a, value, *why);
        }
        if (n < 1 || n > std::numeric_limits<std::uint32_t>::max()) {
            return invalidValue(a, value, QStringLiteral("%1 is not in 1..=4294967295").arg(n));
        }
        return std::nullopt;
    }
    case Size: {
        QString why;
        if (!parseSize(value, &why)) {
            return invalidValue(a, value, why);
        }
        return std::nullopt;
    }
    }
    return std::nullopt;
}

/// One level of the command line: the top (`spec` null) or a subcommand.
struct Level {
    const CommandSpec *spec = nullptr;
    QStringList present; ///< arguments given, in the order first seen
    QHash<QString, QString> values;
    QStringList flags;

    [[nodiscard]] const ArgSpec *find(const QString &name) const
    {
        if (name == Db) {
            return &dbArg();
        }
        if (spec != nullptr) {
            for (const auto &a : spec->args) {
                if (a.name == name) {
                    return &a;
                }
            }
        }
        return nullptr;
    }

    /// Long names in clap's keymap order: own arguments, `--db`, `--help`.
    [[nodiscard]] QStringList longs() const
    {
        QStringList out;
        if (spec != nullptr) {
            for (const auto &a : spec->args) {
                out << a.name;
            }
        }
        return out << Db << Help;
    }

    [[nodiscard]] QStringList requiredGraph() const
    {
        QStringList out;
        if (spec != nullptr) {
            for (const auto &a : spec->args) {
                if (a.required) {
                    out << a.name;
                }
            }
        }
        return out;
    }

    [[nodiscard]] QString helpText() const { return spec == nullptr ? topHelp() : commandHelp(spec->name); }

    /// The usage line help shows (and most errors).
    [[nodiscard]] QString helpUsage() const
    {
        if (spec == nullptr) {
            return QStringLiteral("rtimer [OPTIONS] <COMMAND>");
        }
        QStringList parts {QStringLiteral("rtimer"), spec->name, QStringLiteral("[OPTIONS]")};
        for (const QString &r : requiredGraph()) {
            parts << display(*find(r));
        }
        return parts.join(QLatin1Char(' '));
    }

    /// clap's "smart usage": the required arguments (each after what it
    /// requires), then `used`, each once.
    [[nodiscard]] QString smartUsage(const QStringList &required, const QStringList &used) const
    {
        QStringList names;
        auto add = [&](const QString &n) {
            if (!names.contains(n)) {
                names << n;
            }
        };
        for (const QString &r : required) {
            if (const ArgSpec *a = find(r); a != nullptr && !a->needs.isEmpty()) {
                add(a->needs);
            }
            add(r);
        }
        for (const QString &u : used) {
            add(u);
        }
        QStringList parts {QStringLiteral("rtimer")};
        if (spec != nullptr) {
            parts << spec->name;
        }
        for (const QString &n : names) {
            parts << (n == Help ? QStringLiteral("--help") : display(*find(n)));
        }
        if (spec == nullptr) {
            parts << QStringLiteral("<COMMAND>");
        }
        return parts.join(QLatin1Char(' '));
    }

    /// Present arguments `name` conflicts with, either way round.
    [[nodiscard]] QStringList conflicts(const QString &name) const
    {
        QStringList out;
        const ArgSpec *a = find(name);
        for (const QString &p : present) {
            const ArgSpec *b = find(p);
            if (p != name
                && ((a != nullptr && a->conflictsWith == p) || (b != nullptr && b->conflictsWith == name))) {
                out << p;
            }
        }
        return out;
    }
};

class Parser {
public:
    explicit Parser(const QStringList &args)
        : m_args(args)
    {
    }

    ParseResult run()
    {
        Parsed parsed;
        Level top;
        if (auto r = parseLevel(top)) {
            return *r;
        }
        if (top.values.contains(Db)) {
            parsed.db = top.values.value(Db);
        }
        if (m_command == nullptr) {
            QStringList names;
            for (const auto &c : commands()) {
                names << c.name;
            }
            names << Help;
            return usageError(
                QStringLiteral("'rtimer' requires a subcommand but one was not provided\n  [subcommands: %1]")
                    .arg(names.join(QStringLiteral(", "))),
                top.helpUsage());
        }
        Level sub {.spec = m_command, .present = {}, .values = {}, .flags = {}};
        if (auto r = parseLevel(sub)) {
            return *r;
        }
        if (auto r = validate(sub)) {
            return *r;
        }
        parsed.command = m_command->name;
        if (sub.values.contains(Db)) {
            parsed.db = sub.values.value(Db);
        }
        sub.values.remove(Db);
        parsed.values = sub.values;
        parsed.flags = sub.flags;
        return {.parsed = parsed, .text = {}, .exitCode = 0};
    }

private:
    /// Reads tokens into `level` until the end or, at the top, a
    /// subcommand. Returns what to print instead of running, if anything.
    std::optional<ParseResult> parseLevel(Level &level)
    {
        bool trailing = false;
        const ArgSpec *pending = nullptr;
        while (m_pos < m_args.size()) {
            const QString tok = m_args[m_pos++];
            const bool flagLike = tok.startsWith(QLatin1Char('-')) && tok != u"-";
            if (pending != nullptr && !trailing && (!flagLike || pending->kind == PyFloat)) {
                if (auto r = react(level, *pending, tok)) {
                    return r;
                }
                pending = nullptr;
                continue;
            }
            if (!trailing && tok == u"--") {
                trailing = true;
                continue;
            }
            if (!trailing && tok.startsWith(QLatin1String("--"))) {
                QString name = tok.mid(2);
                std::optional<QString> attached;
                if (const auto eq = name.indexOf(QLatin1Char('=')); eq >= 0) {
                    attached = name.mid(eq + 1);
                    name = name.left(eq);
                }
                const ArgSpec *a = level.find(name);
                if (a == nullptr && name != Help) {
                    return unknownLong(level, name);
                }
                if (pending != nullptr) {
                    return valueRequired(*pending);
                }
                if (a == nullptr || a->kind == Flag) {
                    if (attached) {
                        return usageError(
                            QStringLiteral("unexpected value '%1' for '--%2' found; no more were expected")
                                .arg(*attached, name),
                            level.smartUsage(level.requiredGraph(), {name}));
                    }
                    if (a == nullptr) {
                        return printed(level.helpText());
                    }
                    if (level.present.contains(name)) {
                        return multipleTimes(level, *a);
                    }
                    level.present << name;
                    level.flags << name;
                    continue;
                }
                if (attached) {
                    if (auto r = react(level, *a, *attached)) {
                        return r;
                    }
                } else {
                    pending = a;
                }
                continue;
            }
            if (!trailing && flagLike) {
                const QString c = tok.mid(1, 1);
                if (c == u"h") {
                    if (pending != nullptr) {
                        return valueRequired(*pending);
                    }
                    return printed(level.helpText());
                }
                return usageError(
                    QStringLiteral("unexpected argument '-%1' found").arg(c), level.helpUsage());
            }
            // A positional argument.
            if (level.spec != nullptr) {
                return usageError(
                    QStringLiteral("unexpected argument '%1' found").arg(tok), level.helpUsage());
            }
            const CommandSpec *c = command(tok);
            if (trailing && (c != nullptr || tok == Help)) {
                return usageError(
                    QStringLiteral(
                        "unexpected argument '%1' found\n\n  tip: subcommand '%1' exists; to use it, "
                        "remove the '--' before it")
                        .arg(tok),
                    level.helpUsage());
            }
            if (c != nullptr) {
                m_command = c;
                return std::nullopt;
            }
            if (tok == Help) {
                return helpCommand();
            }
            QStringList names;
            for (const auto &cmd : commands()) {
                names << cmd.name;
            }
            names << Help;
            const QStringList similar = didYouMean(tok, names);
            QString message = QStringLiteral("unrecognized subcommand '%1'").arg(tok);
            if (similar.size() == 1) {
                message
                    += QStringLiteral("\n\n  tip: a similar subcommand exists: '%1'").arg(similar.first());
            } else if (similar.size() > 1) {
                message += QStringLiteral("\n\n  tip: some similar subcommands exist: '%1'")
                               .arg(similar.join(QStringLiteral("', '")));
            }
            return usageError(message, level.helpUsage());
        }
        if (pending != nullptr) {
            return valueRequired(*pending);
        }
        return std::nullopt;
    }

    /// An option's value: once only, and what its parser accepts.
    static std::optional<ParseResult> react(Level &level, const ArgSpec &a, const QString &value)
    {
        if (level.present.contains(a.name)) {
            return multipleTimes(level, a);
        }
        if (auto r = checkValue(a, value)) {
            return r;
        }
        level.present << a.name;
        level.values.insert(a.name, value);
        return std::nullopt;
    }

    static ParseResult multipleTimes(const Level &level, const ArgSpec &a)
    {
        return usageError(QStringLiteral("the argument '%1' cannot be used multiple times").arg(display(a)),
            level.helpUsage());
    }

    ParseResult unknownLong(const Level &level, const QString &name) const
    {
        QString message = QStringLiteral("unexpected argument '--%1' found").arg(name);
        QStringList used = level.present;
        const QStringList similar = didYouMean(name, level.longs());
        if (!similar.isEmpty()) {
            message += QStringLiteral("\n\n  tip: a similar argument exists: '--%1'").arg(similar.last());
            if (!used.contains(similar.last())) {
                used << similar.last();
            }
        } else if (level.spec == nullptr) {
            // A subcommand's argument, when that subcommand comes later.
            std::optional<qsizetype> best;
            QString tip;
            for (const auto &c : commands()) {
                Level sub {.spec = &c, .present = {}, .values = {}, .flags = {}};
                const QStringList found = didYouMean(name, sub.longs());
                const qsizetype at = m_args.indexOf(c.name, m_pos);
                if (found.isEmpty() || at < 0) {
                    continue;
                }
                if (!best || at - m_pos < *best) {
                    best = at - m_pos;
                    tip = QStringLiteral("'%1 --%2' exists").arg(c.name, found.last());
                }
            }
            if (best) {
                message += QStringLiteral("\n\n  tip: ") + tip;
            }
        }
        const QString usage
            = used.isEmpty() ? level.helpUsage() : level.smartUsage(level.requiredGraph(), used);
        return usageError(message, usage);
    }

    /// `rtimer help [COMMAND]...`
    ParseResult helpCommand()
    {
        const CommandSpec *current = nullptr;
        bool helpItself = false;
        for (; m_pos < m_args.size(); ++m_pos) {
            const QString &tok = m_args[m_pos];
            const QString message = QStringLiteral("unrecognized subcommand '%1'").arg(tok);
            if (helpItself) {
                return usageError(message, QStringLiteral("rtimer help [COMMAND]..."), false);
            }
            if (current != nullptr) {
                Level level {.spec = current, .present = {}, .values = {}, .flags = {}};
                return usageError(message, level.helpUsage());
            }
            if (tok == Help) {
                helpItself = true;
            } else if (const CommandSpec *c = command(tok); c != nullptr) {
                current = c;
            } else {
                return usageError(message, Level().helpUsage());
            }
        }
        if (helpItself) {
            return printed(helpHelp());
        }
        return printed(current != nullptr ? commandHelp(current->name) : topHelp());
    }

    /// Conflicts, then required arguments, as clap's validator checks them.
    static std::optional<ParseResult> validate(const Level &level)
    {
        for (const QString &name : level.present) {
            const QStringList with = level.conflicts(name);
            if (with.isEmpty()) {
                continue;
            }
            QStringList used;
            for (const QString &p : level.present) {
                if (!with.contains(p)) {
                    used << p;
                }
            }
            QStringList incls;
            for (const QString &u : used) {
                const QString &r = level.find(u)->needs;
                if (!r.isEmpty() && !used.contains(r) && !with.contains(r)) {
                    incls << r;
                }
            }
            incls << used;
            return usageError(QStringLiteral("the argument '%1' cannot be used with '%2'")
                                  .arg(display(*level.find(name)), display(*level.find(with.first()))),
                level.smartUsage(level.requiredGraph(), incls));
        }
        QStringList required = level.requiredGraph();
        for (const QString &p : level.present) {
            const QString &r = level.find(p)->needs;
            if (!r.isEmpty() && !required.contains(r)) {
                required << r;
            }
        }
        QStringList missing;
        for (const QString &r : required) {
            if (!level.present.contains(r) && level.conflicts(r).isEmpty()) {
                missing << r;
            }
        }
        for (const auto &a : level.spec->args) {
            if (!a.requiredUnless.isEmpty() && !level.present.contains(a.name)
                && !level.present.contains(a.requiredUnless) && !missing.contains(a.name)) {
                missing << a.name;
            }
        }
        if (missing.isEmpty()) {
            return std::nullopt;
        }
        QString message = QStringLiteral("the following required arguments were not provided:");
        for (const QString &m : missing) {
            message += QStringLiteral("\n  ") + display(*level.find(m));
        }
        return usageError(message, level.smartUsage(required, level.present + missing));
    }

    static const CommandSpec *command(const QString &name)
    {
        for (const auto &c : commands()) {
            if (c.name == name) {
                return &c;
            }
        }
        return nullptr;
    }

    const QStringList &m_args;
    qsizetype m_pos = 0;
    const CommandSpec *m_command = nullptr;
};

} // namespace

const std::vector<CommandSpec> &commands()
{
    static const std::vector<CommandSpec> all = makeCommands();
    return all;
}

std::optional<QString> Parsed::optional(const QString &name) const
{
    return values.contains(name) ? std::optional<QString>(values.value(name)) : std::nullopt;
}

ParseResult parseArgs(const QStringList &args)
{
    return Parser(args).run();
}

double floatValue(const QString &value)
{
    const QByteArray bytes = value.toLatin1();
    return std::strtod(bytes.constData(), nullptr);
}

std::int64_t intValue(const QString &value)
{
    std::int64_t n = 0;
    intError(value, &n);
    return n;
}

std::pair<int, int> sizeValue(const QString &value)
{
    QString why;
    return parseSize(value, &why).value_or(std::pair {0, 0});
}

double jaro(const QString &a, const QString &b)
{
    const QList<uint> x = a.toUcs4();
    const QList<uint> y = b.toUcs4();
    const auto aLen = static_cast<std::size_t>(x.size());
    const auto bLen = static_cast<std::size_t>(y.size());
    if (aLen == 0 && bLen == 0) {
        return 1.0;
    }
    if (aLen == 0 || bLen == 0) {
        return 0.0;
    }
    std::size_t range = std::max(aLen, bLen) / 2;
    range = range > 0 ? range - 1 : 0;
    std::vector<bool> aFlags(aLen, false);
    std::vector<bool> bFlags(bLen, false);
    std::size_t matches = 0;
    for (std::size_t i = 0; i < aLen; ++i) {
        const std::size_t lo = i > range ? i - range : 0;
        const std::size_t hi = std::min(bLen, i + range + 1);
        for (std::size_t j = lo; j < hi; ++j) {
            if (x[static_cast<qsizetype>(i)] == y[static_cast<qsizetype>(j)] && !bFlags[j]) {
                aFlags[i] = true;
                bFlags[j] = true;
                ++matches;
                break;
            }
        }
    }
    if (matches == 0) {
        return 0.0;
    }
    std::size_t transpositions = 0;
    std::size_t j = 0;
    for (std::size_t i = 0; i < aLen; ++i) {
        if (!aFlags[i]) {
            continue;
        }
        while (!bFlags[j]) {
            ++j;
        }
        if (x[static_cast<qsizetype>(i)] != y[static_cast<qsizetype>(j)]) {
            ++transpositions;
        }
        ++j;
    }
    transpositions /= 2;
    const auto m = static_cast<double>(matches);
    return ((m / static_cast<double>(aLen)) + (m / static_cast<double>(bLen))
               + (static_cast<double>(matches - transpositions) / m))
        / 3.0;
}

} // namespace ghostrun::cli
