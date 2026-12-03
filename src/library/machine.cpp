#include "library/machine.h"

#include <QList>
#include <array>
#include <unistd.h>

namespace ghostrun::library::machine {

QString name()
{
    const QString env = qEnvironmentVariable("GHOST_RUN_MACHINE");
    return clean(env.trimmed().isEmpty() ? hostName() : env);
}

QString hostName()
{
    std::array<char, 256> buf {};
    if (::gethostname(buf.data(), buf.size()) != 0) {
        return {};
    }
    const auto end = std::ranges::find(buf, '\0');
    return QString::fromUtf8(buf.data(), end - buf.begin());
}

QString clean(const QString &raw)
{
    QString out;
    // By character, as Rust's `chars`: one `-` for anything outside ASCII.
    for (const char32_t c : raw.trimmed().toUcs4()) {
        const bool keep = (c >= U'a' && c <= U'z') || (c >= U'A' && c <= U'Z') || (c >= U'0' && c <= U'9')
            || c == U'-' || c == U'_';
        out += keep ? QChar(static_cast<char16_t>(c)).toLower() : QLatin1Char('-');
    }
    return out.isEmpty() ? QStringLiteral("machine") : out;
}

} // namespace ghostrun::library::machine
