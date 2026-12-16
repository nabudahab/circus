// =============================================================================
// SvgShapeLoader.cpp - Built-in EDA block silhouettes & custom .svg parser
// =============================================================================

#ifndef QT_NO_KEYWORDS
#define QT_NO_KEYWORDS
#endif

#include "ui/SvgShapeLoader.hpp"

#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QPolygonF>
#include <QTransform>
#include <QXmlStreamReader>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>

namespace circus::ui {

namespace {

// -----------------------------------------------------------------------------
// Minimal SVG path (`d="..."`) parser
// -----------------------------------------------------------------------------
// Supports the standard SVG commands used by vector editors (Inkscape, Figma,
// Illustrator, draw.io): M/m, L/l, H/h, V/v, C/c, Q/q, and Z/z.

struct PathCursor {
    const QString& text;
    qsizetype      pos = 0;

    void skipSeparators() {
        while (pos < text.size()) {
            const QChar c = text[pos];
            if (c.isSpace() || c == QLatin1Char(',')) {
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
        const QChar c = text[pos];
        return c.isDigit() || c == QLatin1Char('+') || c == QLatin1Char('-') ||
               c == QLatin1Char('.');
    }

    bool readNumber(double& out) {
        skipSeparators();
        if (pos >= text.size()) return false;
        const std::string tail = text.mid(pos).toStdString();
        char* endPtr = nullptr;
        const double val = std::strtod(tail.c_str(), &endPtr);
        if (endPtr == tail.c_str()) return false;
        pos += static_cast<qsizetype>(endPtr - tail.c_str());
        out = val;
        return true;
    }
};

// Appends an SVG `d` attribute string onto `path`.
void appendSvgPathData(const QString& d, QPainterPath& path)
{
    PathCursor cur{d, 0};
    QChar cmd;
    QPointF current(0.0, 0.0);
    QPointF subpathStart(0.0, 0.0);

    while (cur.hasMore()) {
        if (!cur.nextIsNumber()) {
            cmd = d[cur.pos++];
        }
        const bool rel = cmd.isLower();
        const QChar upper = cmd.toUpper();

        if (upper == QLatin1Char('Z')) {
            path.closeSubpath();
            current = subpathStart;
            continue;
        }
        if (upper == QLatin1Char('M')) {
            double x = 0, y = 0;
            if (!cur.readNumber(x) || !cur.readNumber(y)) break;
            current = rel ? (current + QPointF(x, y)) : QPointF(x, y);
            subpathStart = current;
            path.moveTo(current);
            // Subsequent coordinate pairs after M/m are treated as implicit L/l.
            cmd = rel ? QLatin1Char('l') : QLatin1Char('L');
        } else if (upper == QLatin1Char('L')) {
            double x = 0, y = 0;
            if (!cur.readNumber(x) || !cur.readNumber(y)) break;
            current = rel ? (current + QPointF(x, y)) : QPointF(x, y);
            path.lineTo(current);
        } else if (upper == QLatin1Char('H')) {
            double x = 0;
            if (!cur.readNumber(x)) break;
            current.setX(rel ? (current.x() + x) : x);
            path.lineTo(current);
        } else if (upper == QLatin1Char('V')) {
            double y = 0;
            if (!cur.readNumber(y)) break;
            current.setY(rel ? (current.y() + y) : y);
            path.lineTo(current);
        } else if (upper == QLatin1Char('C')) {
            double x1 = 0, y1 = 0, x2 = 0, y2 = 0, x = 0, y = 0;
            if (!cur.readNumber(x1) || !cur.readNumber(y1) || !cur.readNumber(x2) ||
                !cur.readNumber(y2) || !cur.readNumber(x) || !cur.readNumber(y)) {
                break;
            }
            const QPointF c1 = rel ? (current + QPointF(x1, y1)) : QPointF(x1, y1);
            const QPointF c2 = rel ? (current + QPointF(x2, y2)) : QPointF(x2, y2);
            const QPointF p  = rel ? (current + QPointF(x, y))   : QPointF(x, y);
            path.cubicTo(c1, c2, p);
            current = p;
        } else if (upper == QLatin1Char('Q')) {
            double x1 = 0, y1 = 0, x = 0, y = 0;
            if (!cur.readNumber(x1) || !cur.readNumber(y1) || !cur.readNumber(x) ||
                !cur.readNumber(y)) {
                break;
            }
            const QPointF c1 = rel ? (current + QPointF(x1, y1)) : QPointF(x1, y1);
            const QPointF p  = rel ? (current + QPointF(x, y))   : QPointF(x, y);
            path.quadTo(c1, p);
            current = p;
        } else {
            // Skip unknown command arguments gracefully without hanging.
            double dummy = 0;
            if (!cur.readNumber(dummy)) break;
        }
    }
}

// Parses SVG `points="x1,y1 x2,y2 ..."` into a QPolygonF.
QPolygonF parseSvgPoints(const QString& text)
{
    QPolygonF poly;
    PathCursor cur{text, 0};
    double x = 0, y = 0;
    while (cur.readNumber(x) && cur.readNumber(y)) {
        poly << QPointF(x, y);
    }
    return poly;
}

// Cache loaded SVGs by path + file modified timestamp so paint() stays fast.
struct CachedSvg {
    qint64       mtimeMs = -1;
    QPainterPath path;
};
QHash<QString, CachedSvg>& svgCache()
{
    static QHash<QString, CachedSvg> cache;
    return cache;
}

} // namespace

QPainterPath loadSvgVectorPath(const QString& filePath, QString* errorOut)
{
    if (filePath.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("No SVG file selected.");
        return {};
    }

    const QFileInfo info(filePath);
    if (!info.exists() || !info.isFile()) {
        if (errorOut) *errorOut = QStringLiteral("SVG file not found: %1").arg(filePath);
        return {};
    }

    const qint64 mtime = info.lastModified().toMSecsSinceEpoch();
    auto& cache = svgCache();
    const auto it = cache.constFind(filePath);
    if (it != cache.constEnd() && it->mtimeMs == mtime) {
        return it->path;
    }

    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        if (errorOut) *errorOut = QStringLiteral("Could not open SVG: %1").arg(filePath);
        return {};
    }

    // Parse vector geometry elements from the SVG XML stream.
    QPainterPath raw;
    QXmlStreamReader xml(&file);
    while (!xml.atEnd()) {
        xml.readNext();
        if (!xml.isStartElement()) continue;
        const QString tag = xml.name().toString().toLower();
        const auto attrs = xml.attributes();

        if (tag == QLatin1String("path")) {
            appendSvgPathData(attrs.value(QStringLiteral("d")).toString(), raw);
        } else if (tag == QLatin1String("polygon")) {
            const QPolygonF poly = parseSvgPoints(attrs.value(QStringLiteral("points")).toString());
            if (!poly.isEmpty()) raw.addPolygon(poly), raw.closeSubpath();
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
        if (errorOut) {
            *errorOut = xml.hasError()
                            ? QStringLiteral("Invalid SVG XML: %1").arg(xml.errorString())
                            : QStringLiteral("SVG contains no supported shapes (<path>/<polygon>/<rect>).");
        }
        return {};
    }

    // Normalize into [0, 1] x [0, 1] so fitting into any block size is trivial.
    const QRectF bounds = raw.boundingRect();
    const double w = std::max(bounds.width(), 1e-6);
    const double h = std::max(bounds.height(), 1e-6);
    QTransform norm;
    norm.scale(1.0 / w, 1.0 / h);
    norm.translate(-bounds.left(), -bounds.top());
    QPainterPath normalized = norm.map(raw);

    cache.insert(filePath, {mtime, normalized});
    return normalized;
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
