#pragma once

// A brand kit (was crates/library/src/brand.rs, decision 0004): a
// `brand.toml` with the channel's colours, fonts and logos, kept outside
// this repo. Cards and captions use it when Settings names one. Only what
// Ghost Run uses is read.

#include "base/error.h"

#include <QString>
#include <optional>

namespace ghostrun::library::brand {

/// RGB, 0–1.
struct Rgb {
    double r = 0;
    double g = 0;
    double b = 0;
    bool operator==(const Rgb &) const = default;
};

struct Brand {
    QString name;
    Rgb text;
    Rgb background;
    Rgb accent;
    /// Secondary text; the text colour if the kit has none.
    Rgb neutral;
    /// Font files (TrueType or OpenType), if given and there.
    std::optional<QString> headline;
    std::optional<QString> label;
    /// The full logo (SVG), for title cards.
    std::optional<QString> logo;
    /// The small logo (SVG), for end cards.
    std::optional<QString> logoSmall;

    /// Reads a `brand.toml`; its paths are relative to it, and files that
    /// aren't there are left out rather than failing.
    static Result<Brand> load(const QString &path);
    /// The file's text, with paths relative to `dir`.
    static Result<Brand> parse(const QByteArray &text, const QString &dir);
    bool operator==(const Brand &) const = default;
};

/// `#rrggbb` as RGB, 0–1.
Result<Rgb> colour(const QString &hex);

} // namespace ghostrun::library::brand
