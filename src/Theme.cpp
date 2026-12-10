#include "Theme.h"

#include "Settings.h"

#include <QApplication>
#include <QHash>
#include <QIconEngine>
#include <QPainter>
#include <QPalette>
#include <QPixmap>
#include <QStyle>
#include <QStyleFactory>
#include <QSvgRenderer>

namespace {

struct Preset {
    const char *name;
    bool dark;
    const char *bg, *side, *surface, *raised, *border, *text, *dim, *accent;
};

const Preset kPresets[] = {
    {"Dark", true, "#121214", "#18181b", "#232328", "#26262c", "#2b2b31", "#e8e8ec", "#8e8e98", "#4c8dff"},
    {"Light", false, "#ffffff", "#f3f3f5", "#e9e9ee", "#ffffff", "#dadadf", "#1c1c1f", "#6c6c76", "#2f6fe4"},
    {"Midnight", true, "#000000", "#08080a", "#16161a", "#141418", "#1e1e23", "#ececf0", "#83838d", "#7c6cff"},
    {"Nord", true, "#2e3440", "#292e39", "#3b4252", "#353b48", "#434c5e", "#eceff4", "#9aa3b5", "#88c0d0"},
    {"Catppuccin Mocha", true, "#1e1e2e", "#181825", "#313244", "#24243a", "#363649", "#cdd6f4", "#9399b2", "#cba6f7"},
    {"Gruvbox", true, "#282828", "#1d2021", "#3c3836", "#32302f", "#3c3836", "#ebdbb2", "#a89984", "#fabd2f"},
    {"Rosé Pine", true, "#191724", "#1f1d2e", "#26233a", "#1f1d2e", "#2a273f", "#e0def4", "#908caa", "#ebbcba"},
};

const Preset &preset(const QString &name)
{
    for (const Preset &p : kPresets)
        if (name == QString::fromUtf8(p.name))
            return p;
    return kPresets[0];
}

struct Colors {
    bool dark;
    QColor bg, side, surface, raised, border, text, dim, accent;
    qreal alpha; // window background opacity
};

Colors g_colors;

QString css(const QColor &c, qreal alpha = 1.0)
{
    return QStringLiteral("rgba(%1,%2,%3,%4)").arg(c.red()).arg(c.green()).arg(c.blue()).arg(QString::number(c.alphaF() * alpha, 'f', 3));
}

QColor withAlpha(QColor c, qreal a)
{
    c.setAlphaF(a);
    return c;
}

// 24x24 stroke icons
const QHash<QString, QString> &svgBodies()
{
    static const QHash<QString, QString> m{
        {"back", R"(<path d="M15 18l-6-6 6-6"/>)"},
        {"forward", R"(<path d="M9 18l6-6-6-6"/>)"},
        {"up", R"(<path d="M18 15l-6-6-6 6"/>)"},
        {"chevron", R"(<path d="M10 17l5-5-5-5"/>)"},
        {"home", R"(<path d="M3 10.5L12 3l9 7.5"/><path d="M5 9.5V20h5v-6h4v6h5V9.5"/>)"},
        {"desktop", R"(<rect x="3" y="4" width="18" height="12" rx="2"/><path d="M8 20h8M12 16v4"/>)"},
        {"documents", R"(<path d="M14 3H7a2 2 0 0 0-2 2v14a2 2 0 0 0 2 2h10a2 2 0 0 0 2-2V8z"/><path d="M14 3v5h5M9 13h6M9 17h6"/>)"},
        {"download", R"(<path d="M12 4v11M7 10l5 5 5-5M5 20h14"/>)"},
        {"upload", R"(<path d="M12 20V9M7 14l5-5 5 5M5 4h14"/>)"},
        {"music", R"(<path d="M9 18V5l11-2v13"/><circle cx="6" cy="18" r="3"/><circle cx="17" cy="16" r="3"/>)"},
        {"image", R"(<rect x="3" y="3" width="18" height="18" rx="2"/><circle cx="9" cy="9" r="2"/><path d="M21 15l-5-5L5 21"/>)"},
        {"video", R"(<rect x="2" y="5" width="14" height="14" rx="2"/><path d="M16 10l6-3v10l-6-3"/>)"},
        {"trash", R"(<path d="M4 7h16M10 11v6M14 11v6M6 7l1 13h10l1-13M9 7V4h6v3"/>)"},
        {"server", R"(<rect x="3" y="4" width="18" height="7" rx="2"/><rect x="3" y="13" width="18" height="7" rx="2"/><path d="M7 7.5h.01M7 16.5h.01"/>)"},
        {"globe", R"(<circle cx="12" cy="12" r="9"/><path d="M3 12h18M12 3a14 14 0 0 1 0 18M12 3a14 14 0 0 0 0 18"/>)"},
        {"plus", R"(<path d="M12 5v14M5 12h14"/>)"},
        {"drive", R"(<rect x="2" y="13" width="20" height="7" rx="2"/><path d="M5 13l2.5-8h9L19 13M17 16.5h.01"/>)"},
        {"usb", R"(<rect x="7" y="9" width="10" height="13" rx="2"/><path d="M9 9V3h6v6M11 5.5h.01M13 5.5h.01"/>)"},
        {"windows", R"(<path d="M3 5.6l7.5-1.1v7H3zM12.5 4.2L21 3v8.5h-8.5zM3 12.5h7.5v7L3 18.4zM12.5 12.5H21V21l-8.5-1.2z"/>)"},
        {"root", R"(<rect x="3" y="3" width="18" height="18" rx="3"/><path d="M8 16l8-8"/>)"},
        {"eject", R"(<path d="M12 5l7 8H5z"/><path d="M5 18h14"/>)"},
        {"search", R"(<circle cx="11" cy="11" r="7"/><path d="M20 20l-4-4"/>)"},
        {"menu", R"(<path d="M4 6h16M4 12h16M4 18h16"/>)"},
        {"grid", R"(<rect x="4" y="4" width="7" height="7" rx="1.5"/><rect x="13" y="4" width="7" height="7" rx="1.5"/><rect x="4" y="13" width="7" height="7" rx="1.5"/><rect x="13" y="13" width="7" height="7" rx="1.5"/>)"},
        {"list", R"(<path d="M9 6h12M9 12h12M9 18h12M4 6h.01M4 12h.01M4 18h.01"/>)"},
        {"refresh", R"(<path d="M20 11a8 8 0 1 0-2.3 5.7"/><path d="M20 4v7h-7"/>)"},
        {"terminal", R"(<rect x="3" y="4" width="18" height="16" rx="2"/><path d="M7 9l3 3-3 3M12 15h5"/>)"},
        {"folder", R"(<path d="M3 7a2 2 0 0 1 2-2h4l2 2h8a2 2 0 0 1 2 2v8a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2z"/>)"},
        {"folder-plus", R"(<path d="M3 7a2 2 0 0 1 2-2h4l2 2h8a2 2 0 0 1 2 2v8a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2z"/><path d="M12 10v6M9 13h6"/>)"},
        {"eye", R"(<path d="M2 12s3.5-7 10-7 10 7 10 7-3.5 7-10 7S2 12 2 12z"/><circle cx="12" cy="12" r="3"/>)"},
        {"link", R"(<path d="M10 14a4 4 0 0 0 5.7 0l3-3a4 4 0 0 0-5.7-5.7l-1 1"/><path d="M14 10a4 4 0 0 0-5.7 0l-3 3a4 4 0 0 0 5.7 5.7l1-1"/>)"},
        {"tab", R"(<rect x="3" y="4" width="18" height="16" rx="2"/><path d="M3 9h18M12 12v5M9.5 14.5h5"/>)"},
        {"copy", R"(<rect x="9" y="9" width="12" height="12" rx="2"/><path d="M5 15V5a2 2 0 0 1 2-2h8"/>)"},
        {"cut", R"(<circle cx="6" cy="6" r="3"/><circle cx="6" cy="18" r="3"/><path d="M20 4L8.1 15.9M14.5 14.5L20 20M8.1 8.1L12 12"/>)"},
        {"paste", R"(<rect x="5" y="4" width="14" height="17" rx="2"/><path d="M9 4V2.5h6V4M9 11h6M9 15h4"/>)"},
        {"rename", R"(<path d="M4 20h4L19 9l-4-4L4 16z"/><path d="M13.5 6.5l4 4"/>)"},
        {"open", R"(<path d="M14 4h6v6M20 4l-9 9M18 14v5a1 1 0 0 1-1 1H5a1 1 0 0 1-1-1V7a1 1 0 0 1 1-1h5"/>)"},
        {"sort", R"(<path d="M7 4v16M3 16l4 4 4-4M17 20V4M13 8l4-4 4 4"/>)"},
        {"clock", R"(<circle cx="12" cy="12" r="9"/><path d="M12 7v5l3 2"/>)"},
        {"history", R"(<path d="M3 12a9 9 0 1 0 2.6-6.4L3 8"/><path d="M3 3v5h5M12 7v5l3 2"/>)"},
        {"package", R"(<path d="M21 8l-9-5-9 5v8l9 5 9-5z"/><path d="M3 8l9 5 9-5M12 13v8M7.5 5.5l9 5"/>)"},
        {"pin", R"(<path d="M9 4h6l-1 6 3 3H7l3-3z"/><path d="M12 16v5"/>)"},
        {"unpin", R"(<path d="M9 4h6l-1 6 3 3H7l3-3z"/><path d="M12 16v5M4 4l16 16"/>)"},
        {"location", R"(<path d="M3 7a2 2 0 0 1 2-2h4l2 2h8a2 2 0 0 1 2 2v8a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2z"/><path d="M10 13h6M13 10l3 3-3 3"/>)"},
        {"close", R"(<path d="M6 6l12 12M18 6L6 18"/>)"},
        {"moon", R"(<path d="M20 14.5A8 8 0 1 1 9.5 4a6.5 6.5 0 0 0 10.5 10.5z"/>)"},
        {"path", R"(<path d="M4 7h16M4 12h10M4 17h6"/>)"},
        {"palette", R"(<path d="M12 3a9 9 0 1 0 0 18c1.1 0 1.7-.8 1.7-1.7 0-.5-.2-.9-.5-1.2-.3-.3-.5-.7-.5-1.2 0-.9.8-1.7 1.7-1.7H16a5 5 0 0 0 5-5c0-4-4-7.2-9-7.2z"/><circle cx="7.5" cy="11.5" r="1"/><circle cx="10.5" cy="7.5" r="1"/><circle cx="15.5" cy="8.5" r="1"/>)"},
        {"sliders", R"(<path d="M4 6h10M18 6h2M4 12h4M12 12h8M4 18h12M20 18h0"/><circle cx="16" cy="6" r="2"/><circle cx="10" cy="12" r="2"/><circle cx="18" cy="18" r="2"/>)"},
        {"sidebar", R"(<rect x="3" y="4" width="18" height="16" rx="2"/><path d="M9 4v16"/>)"},
        {"settings", R"(<circle cx="12" cy="12" r="3"/><path d="M19.4 15a1.7 1.7 0 0 0 .3 1.8l.1.1a2 2 0 1 1-2.8 2.8l-.1-.1a1.7 1.7 0 0 0-1.8-.3 1.7 1.7 0 0 0-1 1.5V21a2 2 0 1 1-4 0v-.1a1.7 1.7 0 0 0-1.1-1.5 1.7 1.7 0 0 0-1.8.3l-.1.1a2 2 0 1 1-2.8-2.8l.1-.1a1.7 1.7 0 0 0 .3-1.8 1.7 1.7 0 0 0-1.5-1H3a2 2 0 1 1 0-4h.1a1.7 1.7 0 0 0 1.5-1.1 1.7 1.7 0 0 0-.3-1.8l-.1-.1a2 2 0 1 1 2.8-2.8l.1.1a1.7 1.7 0 0 0 1.8.3H9a1.7 1.7 0 0 0 1-1.5V3a2 2 0 1 1 4 0v.1a1.7 1.7 0 0 0 1 1.5 1.7 1.7 0 0 0 1.8-.3l.1-.1a2 2 0 1 1 2.8 2.8l-.1.1a1.7 1.7 0 0 0-.3 1.8V9a1.7 1.7 0 0 0 1.5 1H21a2 2 0 1 1 0 4h-.1a1.7 1.7 0 0 0-1.5 1z"/>)"},
    };
    return m;
}

class SvgIconEngine : public QIconEngine {
public:
    SvgIconEngine(QString body, QColor fixed, bool filled)
        : m_body(std::move(body)), m_fixed(std::move(fixed)), m_filled(filled) {}

    void paint(QPainter *p, const QRect &rect, QIcon::Mode mode, QIcon::State) override
    {
        QColor c = m_fixed;
        if (!c.isValid()) {
            const QPalette pal = qApp->palette();
            c = mode == QIcon::Selected ? pal.color(QPalette::HighlightedText) : pal.color(QPalette::WindowText);
            if (mode == QIcon::Disabled)
                c.setAlphaF(0.35);
        }
        const QString svg = QStringLiteral(
            R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" fill="%1" stroke="%2" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round">%3</svg>)")
                                .arg(m_filled ? c.name() : QStringLiteral("none"), m_filled ? QStringLiteral("none") : c.name(), m_body);
        QSvgRenderer r(svg.toUtf8());
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        p->setOpacity(p->opacity() * c.alphaF());
        r.render(p, QRectF(rect));
        p->restore();
    }

    QPixmap pixmap(const QSize &size, QIcon::Mode mode, QIcon::State state) override
    {
        return scaledPixmap(size, mode, state, 1.0);
    }

    QPixmap scaledPixmap(const QSize &size, QIcon::Mode mode, QIcon::State state, qreal scale) override
    {
        const QSize px = size * scale;
        QPixmap pm(px);
        pm.fill(Qt::transparent);
        {
            QPainter p(&pm);
            paint(&p, QRect(QPoint(0, 0), px), mode, state);
        }
        pm.setDevicePixelRatio(scale);
        return pm;
    }

    QIconEngine *clone() const override { return new SvgIconEngine(*this); }
    QString key() const override { return QStringLiteral("SshExplorerSvg"); }

private:
    QString m_body;
    QColor m_fixed;
    bool m_filled;
};

QString styleSheet(const Colors &c)
{
    const qreal a = c.alpha;
    const bool translucent = a < 0.999;
    const QColor hover = withAlpha(c.text, c.dark ? 0.06 : 0.05);
    const QColor accentSoft = withAlpha(c.accent, c.dark ? 0.30 : 0.18);
    const QColor scroll = withAlpha(c.text, c.dark ? 0.18 : 0.22);
    const QColor onAccent = c.accent.lightnessF() > 0.62 ? QColor("#111111") : QColor("#ffffff");

    QString s = QStringLiteral(R"(
QMainWindow#mainWindow { background: @mainBg; }
QDialog { background: @side; }
QToolTip { background: @raised; color: @text; border: 1px solid @border; border-radius: 6px; padding: 4px 8px; }

#sidebar { background: @sideT; border: none; outline: 0; }
#paneHeader { background: @sideT; border-bottom: 1px solid @borderT; }
#breadcrumb { background: @surfaceT; border-radius: 8px; }
#breadcrumb QToolButton { border: none; padding: 3px 7px; border-radius: 6px; background: transparent; color: @dim; }
#breadcrumb QToolButton:hover { background: @hover; color: @text; }
#breadcrumb QToolButton[current="true"] { color: @text; font-weight: 600; }
#breadcrumb QLabel { color: @dim; background: transparent; }
#breadcrumb QLineEdit { border: none; background: transparent; padding: 0 6px; }

QToolButton { border: none; border-radius: 7px; padding: 5px; background: transparent; }
QToolButton:hover { background: @hover; }
QToolButton:pressed, QToolButton:checked { background: @surfaceT; }
QToolButton::menu-indicator { image: none; width: 0; }

QLineEdit, QSpinBox, QComboBox { background: @surface; border: 1px solid transparent; border-radius: 8px; padding: 5px 9px; selection-background-color: @accent; selection-color: @onAccent; }
QLineEdit:focus, QSpinBox:focus, QComboBox:focus { border: 1px solid @accent; }
#paneHeader QLineEdit { background: @surfaceT; }
QComboBox::drop-down { border: none; width: 22px; }
QComboBox QAbstractItemView { background: @raised; border: 1px solid @border; border-radius: 8px; padding: 4px; selection-background-color: @accentSoft; outline: 0; }

QListView#grid, QTreeView#details { background: @bgT; border: none; outline: 0; }
QListView#grid { padding: 10px 8px; }
QTreeView#details::item { padding: 5px 4px; border: none; }
QTreeView#details::item:hover { background: @hover; }
QTreeView#details::item:selected { background: @accentSoft; color: @text; }
QHeaderView { background: transparent; border: none; }
QHeaderView::section { background: @bgT; color: @dim; border: none; border-bottom: 1px solid @borderT; padding: 6px 8px; font-weight: 600; }
QHeaderView::section:hover { color: @text; }

QScrollBar:vertical { background: transparent; width: 11px; margin: 2px; }
QScrollBar:horizontal { background: transparent; height: 11px; margin: 2px; }
QScrollBar::handle { background: @scroll; border-radius: 3px; min-height: 30px; min-width: 30px; }
QScrollBar::handle:hover { background: @dim; }
QScrollBar::add-line, QScrollBar::sub-line { width: 0; height: 0; }
QScrollBar::add-page, QScrollBar::sub-page { background: none; }

QMenu { background: @raised; border: 1px solid @border; border-radius: 10px; padding: 6px; }
QMenu::item { padding: 6px 28px 6px 10px; border-radius: 6px; }
QMenu::item:selected { background: @accentSoft; }
QMenu::item:disabled { color: @dim; }
QMenu::separator { height: 1px; background: @border; margin: 5px 6px; }
QMenu::icon { padding-left: 8px; }

QTabWidget::pane { border: none; }
QTabBar { background: @sideT; }
QTabBar::tab { background: transparent; color: @dim; padding: 6px 10px 6px 14px; margin: 5px 2px 5px 2px; border-radius: 7px; min-width: 140px; max-width: 240px; }
QTabBar::tab:selected { background: @surfaceT; color: @text; }
QTabBar::tab:hover:!selected { background: @hover; }

QSplitter::handle { background: @borderT; }

#pill { background: @raised; border: 1px solid @border; border-radius: 13px; padding: 5px 13px; color: @dim; }
#emptyText { color: @dim; font-size: 15px; background: transparent; }

QPushButton { background: @surface; border: 1px solid @border; border-radius: 8px; padding: 6px 16px; min-width: 64px; }
QPushButton:hover { border-color: @dim; }
QPushButton:default { background: @accent; color: @onAccent; border: none; }

QProgressBar { background: @surface; border: none; border-radius: 4px; max-height: 8px; text-align: center; color: transparent; }
QProgressBar::chunk { background: @accent; border-radius: 4px; }

QSlider::groove:horizontal { height: 4px; background: @surface; border-radius: 2px; }
QSlider::sub-page:horizontal { background: @accent; border-radius: 2px; }
QSlider::handle:horizontal { background: @text; width: 16px; height: 16px; margin: -6px 0; border-radius: 8px; }

QCheckBox { spacing: 10px; }
QCheckBox::indicator { width: 18px; height: 18px; border-radius: 5px; border: 1px solid @border; background: @surface; }
QCheckBox::indicator:checked { background: @accent; border-color: @accent; }

#settingsNav { background: transparent; border: none; outline: 0; }
#settingsNav::item { padding: 8px 10px; border-radius: 7px; margin: 1px 0; }
#settingsNav::item:hover { background: @hover; }
#settingsNav::item:selected { background: @accentSoft; color: @text; }
#settingsTitle { font-size: 17px; font-weight: 600; }
#settingsHint { color: @dim; }
#settingsCard { background: @surfaceCard; border-radius: 10px; }
)");
    s.replace("@mainBg", translucent ? css(c.side, a) : css(c.side))
        .replace("@sideT", css(c.side, translucent ? qMin(1.0, a + 0.06) : 1.0))
        .replace("@bgT", css(c.bg, a))
        .replace("@surfaceT", translucent ? css(withAlpha(c.surface, 0.75)) : css(c.surface))
        .replace("@surfaceCard", css(withAlpha(c.surface, 0.55)))
        .replace("@borderT", css(c.border, translucent ? 0.7 : 1.0))
        .replace("@accentSoft", css(accentSoft))
        .replace("@onAccent", onAccent.name())
        .replace("@bg", c.bg.name())
        .replace("@side", c.side.name())
        .replace("@surface", c.surface.name())
        .replace("@raised", c.raised.name())
        .replace("@border", c.border.name())
        .replace("@text", c.text.name())
        .replace("@dim", c.dim.name())
        .replace("@hover", css(hover))
        .replace("@accent", c.accent.name())
        .replace("@scroll", css(scroll));
    return s;
}

} // namespace

namespace Theme {

QStringList presetNames()
{
    QStringList out;
    for (const Preset &p : kPresets)
        out << QString::fromUtf8(p.name);
    return out;
}

QColor presetAccent(const QString &name) { return QColor(preset(name).accent); }

QStringList accentSwatches()
{
    return {"#4c8dff", "#7c6cff", "#cba6f7", "#ff6b9d", "#f85149", "#ff9f43", "#fabd2f", "#3fb950", "#2dd4bf", "#88c0d0"};
}

void apply()
{
    const AppSettings &s = AppSettings::get();
    const Preset &p = preset(s.theme);
    Colors &c = g_colors;
    c.dark = p.dark;
    c.bg = QColor(p.bg);
    c.side = QColor(p.side);
    c.surface = QColor(p.surface);
    c.raised = QColor(p.raised);
    c.border = QColor(p.border);
    c.text = QColor(p.text);
    c.dim = QColor(p.dim);
    c.accent = QColor(s.accent.isEmpty() ? QString::fromLatin1(p.accent) : s.accent);
    if (!c.accent.isValid())
        c.accent = QColor(p.accent);
    c.alpha = qBound(0.4, s.opacity / 100.0, 1.0);

    if (!qApp->style() || qApp->style()->name().compare(QLatin1String("fusion"), Qt::CaseInsensitive) != 0)
        qApp->setStyle(QStyleFactory::create(QStringLiteral("Fusion")));

    QPalette pal;
    pal.setColor(QPalette::Window, c.side);
    pal.setColor(QPalette::WindowText, c.text);
    pal.setColor(QPalette::Base, c.bg);
    pal.setColor(QPalette::AlternateBase, c.surface);
    pal.setColor(QPalette::Text, c.text);
    pal.setColor(QPalette::Button, c.surface);
    pal.setColor(QPalette::ButtonText, c.text);
    pal.setColor(QPalette::BrightText, Qt::white);
    pal.setColor(QPalette::Highlight, c.accent);
    pal.setColor(QPalette::HighlightedText, c.accent.lightnessF() > 0.62 ? QColor("#111111") : QColor("#ffffff"));
    pal.setColor(QPalette::ToolTipBase, c.raised);
    pal.setColor(QPalette::ToolTipText, c.text);
    pal.setColor(QPalette::PlaceholderText, c.dim);
    pal.setColor(QPalette::Link, c.accent);
    pal.setColor(QPalette::Mid, c.border);
    pal.setColor(QPalette::Dark, c.border);
    pal.setColor(QPalette::Light, c.raised);
    for (auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText})
        pal.setColor(QPalette::Disabled, role, c.dim);
    qApp->setPalette(pal);
    qApp->setStyleSheet(styleSheet(c));
}

bool isDark() { return g_colors.dark; }
QColor accent() { return g_colors.accent; }
QColor dimText() { return g_colors.dim; }
QColor windowColor() { return g_colors.side; }

QIcon icon(const QString &name)
{
    const QString body = svgBodies().value(name);
    if (body.isEmpty())
        return {};
    return QIcon(new SvgIconEngine(body, {}, false));
}

QIcon folderIcon()
{
    return QIcon(new SvgIconEngine(
        QStringLiteral(R"(<path d="M2 6.5A2.5 2.5 0 0 1 4.5 4h4.2l2.3 2.3h8.5A2.5 2.5 0 0 1 22 8.8v9.7a2.5 2.5 0 0 1-2.5 2.5h-15A2.5 2.5 0 0 1 2 18.5z"/>)"),
        accent(), true));
}

QIcon fileIcon()
{
    return QIcon(new SvgIconEngine(
        QStringLiteral(R"(<path d="M6 2h8l5 5v13a2 2 0 0 1-2 2H6a2 2 0 0 1-2-2V4a2 2 0 0 1 2-2z"/>)"), QColor("#9aa0ab"), true));
}

} // namespace Theme
