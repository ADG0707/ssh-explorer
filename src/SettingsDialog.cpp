#include "SettingsDialog.h"

#include "Settings.h"
#include "Theme.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPainter>
#include <QPushButton>
#include <QSlider>
#include <QStackedWidget>
#include <QToolButton>
#include <QVBoxLayout>

namespace {

// Round colour swatch
class Swatch : public QToolButton {
public:
    Swatch(const QColor &c, QWidget *parent) : QToolButton(parent), m_color(c)
    {
        setCheckable(true);
        setFixedSize(30, 30);
        setCursor(Qt::PointingHandCursor);
        setToolTip(c.name());
    }
    QColor color() const { return m_color; }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QRectF r = QRectF(rect()).adjusted(3, 3, -3, -3);
        if (isChecked()) {
            p.setPen(QPen(palette().color(QPalette::Text), 2));
            p.setBrush(Qt::NoBrush);
            p.drawEllipse(QRectF(rect()).adjusted(1, 1, -1, -1));
        }
        p.setPen(Qt::NoPen);
        p.setBrush(m_color);
        p.drawEllipse(r.adjusted(2, 2, -2, -2));
    }

private:
    QColor m_color;
};

QWidget *card(QWidget *parent, QLayout *content)
{
    auto *w = new QWidget(parent);
    w->setObjectName(QStringLiteral("settingsCard"));
    w->setAttribute(Qt::WA_StyledBackground);
    w->setLayout(content);
    content->setContentsMargins(16, 14, 16, 14);
    return w;
}

QLabel *hint(const QString &text, QWidget *parent)
{
    auto *l = new QLabel(text, parent);
    l->setObjectName(QStringLiteral("settingsHint"));
    l->setWordWrap(true);
    return l;
}

} // namespace

SettingsDialog::SettingsDialog(bool windowIsTranslucent, QWidget *parent) : QDialog(parent), m_translucent(windowIsTranslucent)
{
    setWindowTitle(tr("Settings"));
    resize(760, 560);

    m_nav = new QListWidget(this);
    m_nav->setObjectName(QStringLiteral("settingsNav"));
    m_nav->setFixedWidth(180);
    m_nav->setIconSize(QSize(18, 18));
    m_nav->addItem(new QListWidgetItem(Theme::icon(QStringLiteral("palette")), tr("Appearance")));
    m_nav->addItem(new QListWidgetItem(Theme::icon(QStringLiteral("sliders")), tr("Behaviour")));
    m_nav->addItem(new QListWidgetItem(Theme::icon(QStringLiteral("sidebar")), tr("Sidebar & Drives")));

    m_pages = new QStackedWidget(this);
    m_pages->addWidget(appearancePage());
    m_pages->addWidget(behaviourPage());
    m_pages->addWidget(sidebarPage());
    connect(m_nav, &QListWidget::currentRowChanged, m_pages, &QStackedWidget::setCurrentIndex);
    m_nav->setCurrentRow(0);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::accept);

    auto *right = new QVBoxLayout;
    right->addWidget(m_pages, 1);
    right->addWidget(buttons);

    auto *lay = new QHBoxLayout(this);
    lay->setContentsMargins(14, 14, 18, 14);
    lay->setSpacing(18);
    lay->addWidget(m_nav);
    lay->addLayout(right, 1);
}

void SettingsDialog::changed()
{
    AppSettings::get().save();
    SettingsBus::instance()->notify();
}

QWidget *SettingsDialog::page(const QString &title, const QString &subtitle, QVBoxLayout *&body)
{
    auto *w = new QWidget(this);
    body = new QVBoxLayout(w);
    body->setContentsMargins(0, 0, 0, 0);
    body->setSpacing(12);
    auto *t = new QLabel(title, w);
    t->setObjectName(QStringLiteral("settingsTitle"));
    body->addWidget(t);
    if (!subtitle.isEmpty())
        body->addWidget(hint(subtitle, w));
    body->addSpacing(4);
    return w;
}

QWidget *SettingsDialog::appearancePage()
{
    AppSettings &s = AppSettings::get();
    QVBoxLayout *body;
    QWidget *w = page(tr("Appearance"), tr("Themes, colours and transparency. Changes apply immediately."), body);

    // ---- theme + accent
    auto *themeForm = new QFormLayout;
    themeForm->setHorizontalSpacing(18);
    themeForm->setVerticalSpacing(12);
    auto *theme = new QComboBox(w);
    theme->addItems(Theme::presetNames());
    theme->setCurrentText(s.theme);
    themeForm->addRow(tr("Theme"), theme);

    auto *swatchRow = new QHBoxLayout;
    swatchRow->setSpacing(4);
    auto *group = new QButtonGroup(w);
    group->setExclusive(true);
    auto *themeDefault = new QToolButton(w);
    themeDefault->setText(tr("Theme"));
    themeDefault->setToolTip(tr("Use the theme's own accent colour"));
    themeDefault->setCheckable(true);
    group->addButton(themeDefault);
    swatchRow->addWidget(themeDefault);
    QList<Swatch *> swatches;
    for (const QString &hex : Theme::accentSwatches()) {
        auto *sw = new Swatch(QColor(hex), w);
        group->addButton(sw);
        swatchRow->addWidget(sw);
        swatches << sw;
    }
    auto *custom = new QToolButton(w);
    custom->setText(tr("Custom…"));
    swatchRow->addWidget(custom);
    swatchRow->addStretch(1);
    themeForm->addRow(tr("Accent"), swatchRow);

    auto syncSwatches = [=] {
        const QString acc = AppSettings::get().accent.toLower();
        bool any = false;
        for (Swatch *sw : swatches) {
            const bool on = sw->color().name() == acc;
            sw->setChecked(on);
            any |= on;
        }
        if (acc.isEmpty())
            themeDefault->setChecked(true);
        else if (!any) {
            group->setExclusive(false);
            for (auto *b : group->buttons())
                b->setChecked(false);
            group->setExclusive(true);
        }
    };
    syncSwatches();

    connect(theme, &QComboBox::currentTextChanged, this, [this](const QString &t) {
        AppSettings::get().theme = t;
        changed();
    });
    connect(themeDefault, &QToolButton::clicked, this, [this] {
        AppSettings::get().accent.clear();
        changed();
    });
    for (Swatch *sw : swatches)
        connect(sw, &QToolButton::clicked, this, [this, sw] {
            AppSettings::get().accent = sw->color().name();
            changed();
        });
    connect(custom, &QToolButton::clicked, this, [this, syncSwatches] {
        const QColor c = QColorDialog::getColor(Theme::accent(), this, tr("Accent Colour"));
        if (c.isValid()) {
            AppSettings::get().accent = c.name();
            changed();
        }
        syncSwatches();
    });
    body->addWidget(card(w, themeForm));

    // ---- transparency
    auto *tl = new QVBoxLayout;
    auto *tRow = new QHBoxLayout;
    auto *tLabel = new QLabel(tr("Window opacity"), w);
    auto *tValue = new QLabel(QStringLiteral("%1%").arg(s.opacity), w);
    tValue->setMinimumWidth(44);
    tValue->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    auto *opacity = new QSlider(Qt::Horizontal, w);
    opacity->setRange(40, 100);
    opacity->setValue(s.opacity);
    tRow->addWidget(tLabel);
    tRow->addWidget(opacity, 1);
    tRow->addWidget(tValue);
    tl->addLayout(tRow);
    tl->addWidget(hint(tr("Below 100% the window background becomes see-through. On Hyprland, enable "
                          "decoration:blur to get a frosted-glass look."),
                       w));
    m_restartHint = new QLabel(tr("Restart SSH Explorer to turn transparency on."), w);
    m_restartHint->setStyleSheet(QStringLiteral("color: #d29922;"));
    m_restartHint->setVisible(!m_translucent && s.opacity < 100);
    tl->addWidget(m_restartHint);
    connect(opacity, &QSlider::valueChanged, this, [this, tValue](int v) {
        tValue->setText(QStringLiteral("%1%").arg(v));
        AppSettings::get().opacity = v;
        m_restartHint->setVisible(!m_translucent && v < 100);
        changed();
    });
    body->addWidget(card(w, tl));

    // ---- icons
    auto *il = new QVBoxLayout;
    auto *iRow = new QHBoxLayout;
    auto *iValue = new QLabel(QStringLiteral("%1 px").arg(s.iconSize), w);
    iValue->setMinimumWidth(50);
    iValue->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    auto *iconSize = new QSlider(Qt::Horizontal, w);
    iconSize->setRange(32, 160);
    iconSize->setSingleStep(8);
    iconSize->setPageStep(16);
    iconSize->setValue(s.iconSize);
    iRow->addWidget(new QLabel(tr("Grid icon size"), w));
    iRow->addWidget(iconSize, 1);
    iRow->addWidget(iValue);
    il->addLayout(iRow);
    il->addWidget(hint(tr("Tip: hold Ctrl and scroll in the grid to zoom."), w));
    auto *thumbs = new QCheckBox(tr("Show image thumbnails (local folders)"), w);
    thumbs->setChecked(s.thumbnails);
    il->addWidget(thumbs);
    connect(iconSize, &QSlider::valueChanged, this, [this, iValue](int v) {
        v = (v + 4) / 8 * 8;
        iValue->setText(QStringLiteral("%1 px").arg(v));
        AppSettings::get().iconSize = v;
        changed();
    });
    connect(thumbs, &QCheckBox::toggled, this, [this](bool on) {
        AppSettings::get().thumbnails = on;
        changed();
    });
    body->addWidget(card(w, il));

    body->addStretch(1);
    return w;
}

QWidget *SettingsDialog::behaviourPage()
{
    AppSettings &s = AppSettings::get();
    QVBoxLayout *body;
    QWidget *w = page(tr("Behaviour"), {}, body);

    auto *form = new QFormLayout;
    form->setHorizontalSpacing(18);
    form->setVerticalSpacing(12);

    auto *view = new QComboBox(w);
    view->addItems({tr("Grid"), tr("List")});
    view->setCurrentIndex(s.viewMode);
    form->addRow(tr("Default view"), view);

    auto *start = new QComboBox(w);
    start->addItems({tr("Home folder"), tr("Last location")});
    start->setCurrentIndex(s.restoreLast ? 1 : 0);
    form->addRow(tr("Start in"), start);

    auto *term = new QLineEdit(s.terminal, w);
    term->setPlaceholderText(tr("Auto-detect (kitty, alacritty, foot, ghostty…)"));
    form->addRow(tr("Terminal"), term);

    connect(view, &QComboBox::currentIndexChanged, this, [this](int i) {
        AppSettings::get().viewMode = i;
        changed();
    });
    connect(start, &QComboBox::currentIndexChanged, this, [this](int i) {
        AppSettings::get().restoreLast = i == 1;
        changed();
    });
    connect(term, &QLineEdit::editingFinished, this, [this, term] {
        AppSettings::get().terminal = term->text().trimmed();
        changed();
    });
    body->addWidget(card(w, form));

    auto *checks = new QVBoxLayout;
    checks->setSpacing(10);
    auto add = [&](const QString &text, bool value, bool AppSettings::*field) {
        auto *c = new QCheckBox(text, w);
        c->setChecked(value);
        connect(c, &QCheckBox::toggled, this, [this, field](bool on) {
            AppSettings::get().*field = on;
            changed();
        });
        checks->addWidget(c);
    };
    add(tr("Show hidden files"), s.showHidden, &AppSettings::showHidden);
    add(tr("Open items with a single click"), s.singleClick, &AppSettings::singleClick);
    add(tr("Ask before moving local files to the trash"), s.confirmTrash, &AppSettings::confirmTrash);
    checks->addWidget(hint(tr("Remote deletes are permanent, so they always ask."), w));
    body->addWidget(card(w, checks));

    auto *fast = new QVBoxLayout;
    fast->setSpacing(10);
    auto *fastBox = new QCheckBox(tr("Fast transfers on Linux and macOS servers"), w);
    fastBox->setChecked(s.fastTransfers);
    connect(fastBox, &QCheckBox::toggled, this, [this](bool on) {
        AppSettings::get().fastTransfers = on;
        changed();
    });
    fast->addWidget(fastBox);
    fast->addWidget(hint(tr("Streams files through the SSH connection (cat/tar) instead of SFTP requests. "
                            "Uploads are up to 100× faster and folders with many small files several hundred times faster. "
                            "It switches itself off for Windows servers, SFTP-only accounts and shells that print "
                            "a login message. Turn it off if a server behaves oddly."),
                         w));
    body->addWidget(card(w, fast));

    body->addStretch(1);
    return w;
}

QWidget *SettingsDialog::sidebarPage()
{
    AppSettings &s = AppSettings::get();
    QVBoxLayout *body;
    QWidget *w = page(tr("Sidebar & Drives"), {}, body);

    auto *l = new QVBoxLayout;
    l->setSpacing(10);
    auto *known = new QCheckBox(tr("Show hosts from ~/.ssh/known_hosts"), w);
    known->setChecked(s.showKnownHosts);
    auto *unmounted = new QCheckBox(tr("Show unmounted partitions (dual boot)"), w);
    unmounted->setChecked(s.showUnmounted);
    auto *recent = new QCheckBox(tr("Show Recent (modified today/yesterday, recently installed)"), w);
    recent->setChecked(s.showRecent);
    connect(recent, &QCheckBox::toggled, this, [this](bool on) {
        AppSettings::get().showRecent = on;
        changed();
    });
    l->addWidget(recent);
    l->addWidget(known);
    l->addWidget(unmounted);
    l->addWidget(hint(tr("Lists drives that aren't mounted, such as your Windows partition. Click one to mount it, "
                         "or use the eject button to unmount. This uses udisks2, so your polkit agent may ask for "
                         "your password."),
                      w));
    connect(known, &QCheckBox::toggled, this, [this](bool on) {
        AppSettings::get().showKnownHosts = on;
        changed();
    });
    connect(unmounted, &QCheckBox::toggled, this, [this](bool on) {
        AppSettings::get().showUnmounted = on;
        changed();
    });
    body->addWidget(card(w, l));

    auto *nf = new QFormLayout;
    nf->setHorizontalSpacing(18);
    auto *ntfs = new QComboBox(w);
    ntfs->addItems({tr("Built-in reader (read-only, no kernel driver needed)"), tr("Mount with the kernel driver (udisks2)")});
    ntfs->setCurrentIndex(s.ntfsMode);
    connect(ntfs, &QComboBox::currentIndexChanged, this, [this](int i) {
        AppSettings::get().ntfsMode = i;
        changed();
    });
    nf->addRow(tr("Open Windows drives with"), ntfs);
    auto *nl = new QVBoxLayout;
    nl->addLayout(nf);
    nl->addWidget(hint(tr("The built-in reader parses NTFS itself, so it works even when the ntfs3 kernel module or "
                          "ntfs-3g is missing or broken. It reads the partition through udisks2, so your polkit agent asks "
                          "for your password once. You can copy files out but not write to the drive."),
                       w));
    body->addWidget(card(w, nl));

    auto *wl = new QVBoxLayout;
    auto *wt = new QLabel(tr("<b>Windows drive won't mount, or is read-only?</b>"), w);
    wl->addWidget(wt);
    wl->addWidget(hint(tr("Windows Fast Startup and hibernation leave NTFS partitions locked. In Windows, open "
                          "Control Panel → Power Options → \"Choose what the power buttons do\", untick "
                          "\"Turn on fast startup\", then shut down (don't restart). Until then SSH Explorer can "
                          "mount it read-only."),
                       w));
    body->addWidget(card(w, wl));

    body->addStretch(1);
    return w;
}
