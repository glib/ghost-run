#pragma once

// Rust's `Path` operations on paths kept as text, so paths read and compare
// as they did in the Rust code: by components, `a//b` and `a/./b` as `a/b`.

#include <QString>
#include <QStringList>
#include <optional>

namespace ghostrun::ingest::paths {

enum class Part : std::uint8_t { Root, Current, Parent, Normal };
struct Component {
    Part part = Part::Normal;
    QString name;
    bool operator==(const Component &) const = default;
};

/// `Path::components`: a leading `/` is Root, a leading `.` is Current,
/// other `.` and empty parts are dropped.
std::vector<Component> components(const QString &path);
/// `Path::starts_with`: `base`'s components begin `path`'s.
bool startsWith(const QString &path, const QString &base);
/// `Path::strip_prefix`, when `path` starts with `base`.
std::optional<QString> stripPrefix(const QString &path, const QString &base);
/// `Path::join`.
QString join(const QString &base, const QString &relative);
/// `Path::file_name`: the last normal component.
std::optional<QString> fileName(const QString &path);
/// `Path::parent`: "" for a bare name, nothing for "/" or "".
std::optional<QString> parent(const QString &path);
/// `Path::file_stem` and `Path::extension`: "a.b.c" is "a.b" and "c", ".x" is ".x" and none.
std::optional<QString> stem(const QString &path);
std::optional<QString> extension(const QString &path);
/// `Path::with_file_name`.
QString withFileName(const QString &path, const QString &name);
/// `Path`'s ordering: component by component.
int compare(const QString &a, const QString &b);
/// `Path`'s equality: the same components.
bool same(const QString &a, const QString &b);
/// A path as Rust's `{:?}` prints it: quoted, with escapes.
QString debug(const QString &path);

} // namespace ghostrun::ingest::paths
