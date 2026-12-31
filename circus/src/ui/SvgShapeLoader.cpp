// =============================================================================
// SvgShapeLoader.cpp - Built-in EDA block silhouettes & custom .svg parser
// =============================================================================

#ifndef QT_NO_KEYWORDS
#define QT_NO_KEYWORDS
#endif

#include "ui/SvgShapeLoader.hpp"

#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QHash>
#include <QPointer>
#include <QPolygonF>
#include <QTransform>
#include <QXmlStreamReader>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <string>
#include <string_view>

#ifdef __APPLE__
#include <xlocale.h>
#endif

namespace circus::ui {

namespace {

// -----------------------------------------------------------------------------
// Minimal SVG path (`d="..."`) parser
// -----------------------------------------------------------------------------
// Supports the standard SVG commands used by vector editors (Inkscape, Figma,
// Illustrator, draw.io): M/m, L/l, H/h, V/v, C/c, Q/q, and Z/z.

// Reads a decimal number at the start of [first, last), as std::from_chars does.
#ifdef __APPLE__
// Apple's C++ library has no std::from_chars for double. This finds the end of
// the number first, because strtod would also accept "inf", "nan" and hex.
std::from_chars_result readDouble(const char* first, const char* last, double& value)
{
    const auto skipDigits = [last](const char* p) {
        while (p != last && std::isdigit(static_cast<unsigned char>(*p))) ++p;
        return p;
    };
    const char* const digits = (first != last && *first == '-') ? first + 1 : first;
    const char* end = skipDigits(digits);
    std::ptrdiff_t digitCount = end - digits;
    if (end != last && *end == '.') {
        const char* const fractionEnd = skipDigits(end + 1);
        digitCount += fractionEnd - (end + 1);
        end = fractionEnd;
    }
    if (digitCount == 0) return {first, std::errc::invalid_argument};
    if (end != last && (*end == 'e' || *end == 'E')) {
        const char* exponent = end + 1;
        if (exponent != last && (*exponent == '+' || *exponent == '-')) ++exponent;
        const char* const exponentEnd = skipDigits(exponent);
        if (exponentEnd != exponent) end = exponentEnd;
    }
    // A null locale is the "C" locale, where the decimal separator is a dot.
    errno = 0;
    const double parsed = ::strtod_l(std::string(first, end).c_str(), nullptr, nullptr);
    if (errno == ERANGE) return {end, std::errc::result_out_of_range};
    value = parsed;
    return {end, std::errc()};
}
#else
std::from_chars_result readDouble(const char* first, const char* last, double& value)
{
    return std::from_chars(first, last, value);
}
#endif

// Zero-copy, locale-independent SVG number & command cursor over UTF-8 bytes.
struct PathCursor {
    std::string_view text;
    std::size_t      pos = 0;

    void skipSeparators() {
        while (pos < text.size()) {
            const unsigned char c = static_cast<unsigned char>(text[pos]);
            if (std::isspace(c) || c == ',') {
                ++pos;
            } else {
                break;
            }
        }
    }

    bool hasMore() {
        skipSeparators();
        return pos < text.size();
    }

    bool nextIsNumber() {
        skipSeparators();
        if (pos >= text.size()) return false;
        const unsigned char c = static_cast<unsigned char>(text[pos]);
        return std::isdigit(c) || c == '+' || c == '-' || c == '.';
    }

    bool readNumber(double& out) {
        skipSeparators();
        if (pos >= text.size()) return false;
        // std::from_chars does not accept a leading '+'; skip it only when
        // followed by a digit or '.' so "+-5" is rejected cleanly.
        std::size_t start = pos;
        if (text[start] == '+') {
            ++start;
            if (start >= text.size()) return false;
            const unsigned char next = static_cast<unsigned char>(text[start]);
            if (!std::isdigit(next) && next != '.') return false;
        }
        const char* first = text.data() + start;
        const char* last = text.data() + text.size();
        double val = 0.0;
        const auto res = readDouble(first, last, val);
        if (res.ptr == first) return false;
        if (res.ec == std::errc::result_out_of_range) {
            // std::from_chars leaves `val` unmodified on both overflow and
            // underflow. Only treat negative-exponent underflow (e.g. 1e-400)
            // as 0.0; reject overflow (e.g. 1e400).
            const std::string_view slice(first, static_cast<std::size_t>(res.ptr - first));
            if (slice.find("e-") != std::string_view::npos ||
                slice.find("E-") != std::string_view::npos) {
                val = 0.0;
            } else {
                return false;
            }
        } else if (res.ec != std::errc() || !std::isfinite(val)) {
            return false;
        }
        pos = static_cast<std::size_t>(res.ptr - text.data());
        out = val;
        return true;
    }
};

// Appends an SVG `d` attribute string onto `path`.
bool appendSvgPathData(const QString& d, QPainterPath& path, QString& error)
{
    const QByteArray utf8 = d.toUtf8();
    PathCursor cur{std::string_view(utf8.constData(), static_cast<std::size_t>(utf8.size())), 0};
    char cmd = 0;
    QPointF current(0.0, 0.0);
    QPointF subpathStart(0.0, 0.0);

    bool haveMove = false;
    while (cur.hasMore()) {
        if (!cur.nextIsNumber()) {
            cmd = cur.text[cur.pos++];
        }
        const bool rel = std::islower(static_cast<unsigned char>(cmd)) != 0;
        const char upper = static_cast<char>(std::toupper(static_cast<unsigned char>(cmd)));

        if (!haveMove && upper != 'M') {
            return false;
        }
        if (upper == 'Z') {
            path.closeSubpath();
            current = subpathStart;
            cmd = 0; // Close-path has no implicit repetitions or arguments.
            continue;
        }
        if (upper == 'M') {
            double x = 0, y = 0;
            if (!cur.readNumber(x) || !cur.readNumber(y)) return false;
            current = rel ? (current + QPointF(x, y)) : QPointF(x, y);
            subpathStart = current;
            haveMove = true;
            path.moveTo(current);
            // Subsequent coordinate pairs after M/m are treated as implicit L/l.
            cmd = rel ? 'l' : 'L';
        } else if (upper == 'L') {
            double x = 0, y = 0;
            if (!cur.readNumber(x) || !cur.readNumber(y)) return false;
            current = rel ? (current + QPointF(x, y)) : QPointF(x, y);
            path.lineTo(current);
        } else if (upper == 'H') {
            double x = 0;
            if (!cur.readNumber(x)) return false;
            current.setX(rel ? (current.x() + x) : x);
            path.lineTo(current);
        } else if (upper == 'V') {
            double y = 0;
            if (!cur.readNumber(y)) return false;
            current.setY(rel ? (current.y() + y) : y);
            path.lineTo(current);
        } else if (upper == 'C') {
            double x1 = 0, y1 = 0, x2 = 0, y2 = 0, x = 0, y = 0;
            if (!cur.readNumber(x1) || !cur.readNumber(y1) || !cur.readNumber(x2) ||
                !cur.readNumber(y2) || !cur.readNumber(x) || !cur.readNumber(y)) {
                return false;
            }
            const QPointF c1 = rel ? (current + QPointF(x1, y1)) : QPointF(x1, y1);
            const QPointF c2 = rel ? (current + QPointF(x2, y2)) : QPointF(x2, y2);
            const QPointF p  = rel ? (current + QPointF(x, y))   : QPointF(x, y);
            path.cubicTo(c1, c2, p);
            current = p;
        } else if (upper == 'Q') {
            double x1 = 0, y1 = 0, x = 0, y = 0;
            if (!cur.readNumber(x1) || !cur.readNumber(y1) || !cur.readNumber(x) ||
                !cur.readNumber(y)) {
                return false;
            }
            const QPointF c1 = rel ? (current + QPointF(x1, y1)) : QPointF(x1, y1);
            const QPointF p  = rel ? (current + QPointF(x, y))   : QPointF(x, y);
            path.quadTo(c1, p);
            current = p;
        } else {
            if (cmd != 0) {
                error = QStringLiteral("Unsupported SVG path command: %1")
                            .arg(QLatin1Char(cmd));
            }
            return false;
        }
    }
    return true;
}

// Parses SVG `points="x1,y1 x2,y2 ..."` into a QPolygonF.
QPolygonF parseSvgPoints(const QString& text)
{
    const QByteArray utf8 = text.toUtf8();
    QPolygonF poly;
    PathCursor cur{std::string_view(utf8.constData(), static_cast<std::size_t>(utf8.size())), 0};
    double x = 0, y = 0;
    while (cur.readNumber(x) && cur.readNumber(y)) {
        poly << QPointF(x, y);
    }
    return poly;
}

// Cache loaded SVGs by path so paint() never performs filesystem stat() syscalls.
// A QFileSystemWatcher evicts an entry automatically if the user edits the SVG
// file on disk.
struct SvgCacheEntry {
    QPainterPath path;
    QString error;
};

QHash<QString, SvgCacheEntry>& svgCache()
{
    static QHash<QString, SvgCacheEntry> cache;
    return cache;
}

QFileSystemWatcher* svgWatcher()
{
    static QPointer<QFileSystemWatcher> watcher;
    if (watcher == nullptr && QCoreApplication::instance() != nullptr) {
        watcher = new QFileSystemWatcher(QCoreApplication::instance());
        QObject::connect(watcher, &QFileSystemWatcher::fileChanged, [](const QString& path) {
            svgCache().remove(path);
        });
    }
    return watcher;
}

} // namespace

QPainterPath loadSvgVectorPath(const QString& filePath, QString* errorOut)
{
    if (errorOut) errorOut->clear();
    if (filePath.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("No SVG file selected.");
        return {};
    }

    const QFileInfo info(filePath);
    const QString absolutePath = info.absoluteFilePath();
    auto& cache = svgCache();
    const auto it = cache.constFind(absolutePath);
    if (it != cache.constEnd()) {
        if (errorOut) *errorOut = it->error;
        return it->path;
    }

    if (!info.exists() || !info.isFile()) {
        if (errorOut) *errorOut = QStringLiteral("SVG file not found: %1").arg(filePath);
        return {};
    }

    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        if (errorOut) *errorOut = QStringLiteral("Could not open SVG: %1").arg(filePath);
        return {};
    }

    // Cache parse failures too. Painting the fallback shape must not reopen
    // a malformed SVG on each hit test while we wait for it to change.
    auto finish = [&](QPainterPath path, const QString& error) {
        if (errorOut) *errorOut = error;
        if (QFileSystemWatcher* watcher = svgWatcher();
            watcher && (watcher->files().contains(absolutePath) || watcher->addPath(absolutePath))) {
            cache.insert(absolutePath, {path, error});
        }
        return path;
    };

    // Parse vector geometry elements from the SVG XML stream.
    QPainterPath raw;
    QXmlStreamReader xml(&file);
    if (xml.readNextStartElement() && xml.name() != QLatin1String("svg")) {
        return finish({}, QStringLiteral("The file has no SVG root element."));
    }
    while (!xml.atEnd()) {
        xml.readNext();
        if (!xml.isStartElement()) continue;
        const QString tag = xml.name().toString().toLower();
        const auto attrs = xml.attributes();

        if (tag == QLatin1String("path")) {
            QString pathError = QStringLiteral("Invalid SVG path data.");
            if (!appendSvgPathData(attrs.value(QStringLiteral("d")).toString(), raw, pathError)) {
                return finish({}, pathError);
            }
        } else if (tag == QLatin1String("polygon")) {
            const QPolygonF poly = parseSvgPoints(attrs.value(QStringLiteral("points")).toString());
            if (!poly.isEmpty()) {
                raw.addPolygon(poly);
                raw.closeSubpath();
            }
        } else if (tag == QLatin1String("polyline")) {
            const QPolygonF poly = parseSvgPoints(attrs.value(QStringLiteral("points")).toString());
            if (!poly.isEmpty()) raw.addPolygon(poly);
        } else if (tag == QLatin1String("rect")) {
            const double x = attrs.value(QStringLiteral("x")).toDouble();
            const double y = attrs.value(QStringLiteral("y")).toDouble();
            const double w = attrs.value(QStringLiteral("width")).toDouble();
            const double h = attrs.value(QStringLiteral("height")).toDouble();
            const double rx = attrs.value(QStringLiteral("rx")).toDouble();
            if (w > 0 && h > 0) {
                if (rx > 0) raw.addRoundedRect(QRectF(x, y, w, h), rx, rx);
                else raw.addRect(QRectF(x, y, w, h));
            }
        } else if (tag == QLatin1String("circle")) {
            const double cx = attrs.value(QStringLiteral("cx")).toDouble();
            const double cy = attrs.value(QStringLiteral("cy")).toDouble();
            const double r = attrs.value(QStringLiteral("r")).toDouble();
            if (r > 0) raw.addEllipse(QPointF(cx, cy), r, r);
        } else if (tag == QLatin1String("ellipse")) {
            const double cx = attrs.value(QStringLiteral("cx")).toDouble();
            const double cy = attrs.value(QStringLiteral("cy")).toDouble();
            const double rx = attrs.value(QStringLiteral("rx")).toDouble();
            const double ry = attrs.value(QStringLiteral("ry")).toDouble();
            if (rx > 0 && ry > 0) raw.addEllipse(QPointF(cx, cy), rx, ry);
        }
    }

    if (xml.hasError() || raw.isEmpty()) {
        return finish({}, xml.hasError()
                              ? QStringLiteral("Invalid SVG XML: %1").arg(xml.errorString())
                              : QStringLiteral("SVG contains no supported vector shapes."));
    }

    // Normalize into [0, 1] x [0, 1] so fitting into any block size is trivial.
    const QRectF bounds = raw.boundingRect();
    const double w = std::max(bounds.width(), 1e-6);
    const double h = std::max(bounds.height(), 1e-6);
    QTransform norm;
    norm.scale(1.0 / w, 1.0 / h);
    norm.translate(-bounds.left(), -bounds.top());
    return finish(norm.map(raw), {});
}

QPainterPath buildBlockShapePath(circus::BlockShape shape,
                                 const QRectF& rect,
                                 const QString& customSvgPath,
                                 double cornerRadius)
{
    const double l = rect.left();
    const double r = rect.right();
    const double t = rect.top();
    const double b = rect.bottom();
    const double w = rect.width();
    const double h = rect.height();

    switch (shape) {
        case circus::BlockShape::Alu: {
            // Classic hardware ALU silhouette: V-notch on the left edge and
            // gently tapered top/bottom edges toward the right output side.
            const double notchX = l + std::min(22.0, w * 0.14);
            const double notchHalfH = std::min(16.0, h * 0.16);
            const double taperY = std::min(18.0, h * 0.15);
            const double cy = (t + b) * 0.5;
            QPolygonF poly;
            poly << QPointF(l, t)
                 << QPointF(r, t + taperY)
                 << QPointF(r, b - taperY)
                 << QPointF(l, b)
                 << QPointF(l, cy + notchHalfH)
                 << QPointF(notchX, cy)
                 << QPointF(l, cy - notchHalfH);
            QPainterPath path;
            path.addPolygon(poly);
            path.closeSubpath();
            return path;
        }
        case circus::BlockShape::Mux: {
            // Classic multiplexer trapezoid: full-height input side on the left,
            // tapered output side on the right.
            const double taperY = std::min(22.0, h * 0.18);
            QPolygonF poly;
            poly << QPointF(l, t)
                 << QPointF(r, t + taperY)
                 << QPointF(r, b - taperY)
                 << QPointF(l, b);
            QPainterPath path;
            path.addPolygon(poly);
            path.closeSubpath();
            return path;
        }
        case circus::BlockShape::Control: {
            // Chamfered octagon — visually distinct for control/decode units.
            const double cut = std::min({16.0, w * 0.12, h * 0.18});
            QPolygonF poly;
            poly << QPointF(l + cut, t)
                 << QPointF(r - cut, t)
                 << QPointF(r, t + cut)
                 << QPointF(r, b - cut)
                 << QPointF(r - cut, b)
                 << QPointF(l + cut, b)
                 << QPointF(l, b - cut)
                 << QPointF(l, t + cut);
            QPainterPath path;
            path.addPolygon(poly);
            path.closeSubpath();
            return path;
        }
        case circus::BlockShape::CustomSvg: {
            const QPainterPath unit = loadSvgVectorPath(customSvgPath);
            if (!unit.isEmpty()) {
                QTransform fit;
                fit.translate(l, t);
                fit.scale(w, h);
                return fit.map(unit);
            }
            break; // Fall through to default rounded rectangle if SVG missing.
        }
        case circus::BlockShape::RegFile:
        case circus::BlockShape::FlipFlop:
        case circus::BlockShape::Rectangle:
            break;
    }

    QPainterPath path;
    path.addRoundedRect(rect, cornerRadius, cornerRadius);
    return path;
}

double shapeEdgeX(circus::BlockShape shape, const QRectF& rect, double y, bool rightEdge)
{
    if (rightEdge) {
        return rect.right();
    }
    if (shape == circus::BlockShape::Alu) {
        // Follow the left V-notch so port dots sit cleanly on the ALU boundary.
        const double notchX = rect.left() + std::min(22.0, rect.width() * 0.14);
        const double notchHalfH = std::min(16.0, rect.height() * 0.16);
        const double cy = rect.center().y();
        const double dist = std::abs(y - cy);
        if (dist < notchHalfH && notchHalfH > 1e-6) {
            const double frac = 1.0 - (dist / notchHalfH);
            return rect.left() + frac * (notchX - rect.left());
        }
    }
    return rect.left();
}

} // namespace circus::ui
