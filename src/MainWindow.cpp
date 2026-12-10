#include "MainWindow.h"

#include "ConnectDialog.h"
#include "Drives.h"
#include "LocalBackend.h"
#include "NtfsBackend.h"
#include "Recent.h"
#include "Settings.h"
#include "SettingsDialog.h"
#include "Theme.h"
#include "Util.h"

#include <QAction>
#include <QApplication>
#include <QCloseEvent>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QInputDialog>
#include <QListWidget>
#include <QMimeData>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QScrollBar>
#include <QSettings>
#include <QSplitter>
#include <QStandardPaths>
#include <QStyledItemDelegate>
#include <QTabBar>
#include <QTabWidget>
#include <QToolButton>
#include <QUrl>

namespace {

enum ItemKind { KindHeader = 0, KindLocal, KindHost, KindConnect, KindDevice, KindPin };
constexpr int RoleKind = Qt::UserRole + 1;
constexpr int RoleData = Qt::UserRole + 2;      // path / host index / mount point
constexpr int RoleUsage = Qt::UserRole + 3;     // 0..1 for mounted devices
constexpr int RoleConnected = Qt::UserRole + 4; // bool for hosts
constexpr int RoleHostId = Qt::UserRole + 5;
constexpr int RoleFirst = Qt::UserRole + 6;     // first header (less top padding)
constexpr int RoleDevice = Qt::UserRole + 7;    // /dev/... for devices
constexpr int RoleMounted = Qt::UserRole + 8;
constexpr int RoleCanEject = Qt::UserRole + 9;
constexpr int RoleFsType = Qt::UserRole + 10;
constexpr int kEjectWidth = 30;

class SidebarDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    static QRect ejectRect(const QRect &itemRect)
    {
        const QRect r = itemRect.adjusted(8, 1, -8, -1);
        return QRect(r.right() - kEjectWidth + 2, r.top(), kEjectWidth - 2, r.height());
    }

    QSize sizeHint(const QStyleOptionViewItem &opt, const QModelIndex &idx) const override
    {
        const int kind = idx.data(RoleKind).toInt();
        if (kind == KindHeader)
            return QSize(opt.rect.width(), idx.data(RoleFirst).toBool() ? 28 : 38);
        if (kind == KindDevice && idx.data(RoleMounted).toBool())
            return QSize(opt.rect.width(), 40);
        return QSize(opt.rect.width(), 32);
    }

    void paint(QPainter *p, const QStyleOptionViewItem &opt, const QModelIndex &idx) const override
    {
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        const QPalette &pal = opt.palette;
        const int kind = idx.data(RoleKind).toInt();
        const QString text = idx.data(Qt::DisplayRole).toString();

        if (kind == KindHeader) {
            QFont f = opt.font;
            f.setPointSizeF(f.pointSizeF() * 0.88);
            f.setWeight(QFont::DemiBold);
            p->setFont(f);
            p->setPen(Theme::dimText());
            p->drawText(opt.rect.adjusted(16, 0, -10, -5), Qt::AlignLeft | Qt::AlignBottom, text);
            p->restore();
            return;
        }

        const QRect r = opt.rect.adjusted(8, 1, -8, -1);
        const bool sel = opt.state & QStyle::State_Selected;
        const bool hov = opt.state & QStyle::State_MouseOver;
        if (sel || hov) {
            QColor bg = sel ? pal.color(QPalette::Highlight) : pal.color(QPalette::Text);
            bg.setAlphaF(sel ? 0.26 : 0.06);
            p->setPen(Qt::NoPen);
            p->setBrush(bg);
            p->drawRoundedRect(r, 7, 7);
        }

        const bool unmounted = kind == KindDevice && !idx.data(RoleMounted).toBool();
        const QIcon icon = idx.data(Qt::DecorationRole).value<QIcon>();
        const QRect iconRect(r.left() + 9, r.center().y() - 9, 18, 18);
        icon.paint(p, iconRect, Qt::AlignCenter, unmounted ? QIcon::Disabled : QIcon::Normal);

        int right = r.right() - 8;
        if (kind == KindHost && idx.data(RoleConnected).toBool()) {
            p->setPen(Qt::NoPen);
            p->setBrush(QColor("#3fb950"));
            p->drawEllipse(QRect(right - 7, r.center().y() - 3, 7, 7));
            right -= 14;
        }
        if (kind == KindDevice && idx.data(RoleCanEject).toBool()) {
            const QRect er = ejectRect(opt.rect);
            if (hov) {
                QColor eb = pal.color(QPalette::Text);
                eb.setAlphaF(0.08);
                p->setPen(Qt::NoPen);
                p->setBrush(eb);
                p->drawRoundedRect(er.adjusted(2, 4, -2, -4), 6, 6);
            }
            Theme::icon(QStringLiteral("eject")).paint(p, QRect(er.center().x() - 7, er.center().y() - 7, 14, 14));
            right = er.left() - 4;
        }

        const QRect textRect(iconRect.right() + 11, r.top(), right - iconRect.right() - 11, r.height());
        p->setFont(opt.font);
        p->setPen(unmounted || kind == KindConnect ? Theme::dimText() : pal.color(QPalette::Text));
        const QFontMetrics fm(opt.font);

        if (kind == KindDevice && !unmounted) {
            const QRect upper(textRect.left(), r.top() + 4, textRect.width(), fm.height());
            p->drawText(upper, Qt::AlignLeft | Qt::AlignVCenter, fm.elidedText(text, Qt::ElideRight, upper.width()));
            const double usage = qBound(0.0, idx.data(RoleUsage).toDouble(), 1.0);
            const QRectF bar(textRect.left(), upper.bottom() + 6, textRect.width(), 4);
            QColor track = pal.color(QPalette::Text);
            track.setAlphaF(0.12);
            p->setPen(Qt::NoPen);
            p->setBrush(track);
            p->drawRoundedRect(bar, 2, 2);
            const QColor fill = usage > 0.9 ? QColor("#f85149") : usage > 0.75 ? QColor("#d29922") : Theme::accent();
            p->setBrush(fill);
            p->drawRoundedRect(QRectF(bar.left(), bar.top(), bar.width() * usage, bar.height()), 2, 2);
        } else {
            p->drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter, fm.elidedText(text, Qt::ElideRight, textRect.width()));
        }
        p->restore();
    }
};

QString fmtSize(qint64 b) { return QLocale().formattedDataSize(b, 1, QLocale::DataSizeTraditionalFormat); }

} // namespace

MainWindow::MainWindow()
{
    setObjectName(QStringLiteral("mainWindow"));
    setWindowTitle(QStringLiteral("SSH Explorer"));
    const AppSettings &st = AppSettings::get();

    // Translucency must be decided before the window is first shown
    if (st.opacity < 100) {
        setAttribute(Qt::WA_TranslucentBackground);
        m_translucent = true;
    }

    buildUi();
    reloadSidebar();

    QSettings s;
    if (!restoreGeometry(s.value(QStringLiteral("geometry")).toByteArray()))
        resize(1180, 720);
    if (!m_split->restoreState(s.value(QStringLiteral("splitter")).toByteArray()))
        m_split->setSizes({240, 940});

    QString start = QDir::homePath();
    if (st.restoreLast && !st.lastPath.isEmpty() && QFileInfo(st.lastPath).isDir())
        start = st.lastPath;
    openLocal(start, true);

    connect(SettingsBus::instance(), &SettingsBus::changed, this, &MainWindow::applySettings);

    // libssh has no automatic keepalive; poke idle sessions so NAT/firewalls don't drop them
    connect(&m_keepAlive, &QTimer::timeout, this, [this] {
        for (int i = 0; i < m_tabs->count(); ++i)
            if (auto *p = qobject_cast<ExplorerPane *>(m_tabs->widget(i)); p && !p->backend()->isLocal())
                p->backend()->keepAlive();
        updateSidebarState();
    });
    m_keepAlive.start(45 * 1000);

    // Notice drives being plugged in, mounted or unmounted elsewhere
    connect(&m_drivePoll, &QTimer::timeout, this, &MainWindow::pollDrives);
    m_drivePoll.start(4000);
}

void MainWindow::buildUi()
{
    // Global actions: shortcuts work everywhere, and they appear in every pane's ≡ menu
    auto *newTab = new QAction(Theme::icon(QStringLiteral("tab")), tr("New Tab"), this);
    newTab->setShortcut(QKeySequence::AddTab);
    connect(newTab, &QAction::triggered, this, [this] {
        auto *p = currentPane();
        if (p && p->backend()->isLocal())
            addPane(LocalBackend::instance(), p->currentPath(), false);
        else
            openLocal(QDir::homePath(), true);
    });

    auto *connectAct = new QAction(Theme::icon(QStringLiteral("link")), tr("Connect to Server…"), this);
    connectAct->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_K));
    connect(connectAct, &QAction::triggered, this, &MainWindow::showConnectDialog);

    m_hiddenAct = new QAction(Theme::icon(QStringLiteral("eye")), tr("Show Hidden Files"), this);
    m_hiddenAct->setCheckable(true);
    m_hiddenAct->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_H));
    m_hiddenAct->setChecked(AppSettings::get().showHidden);
    connect(m_hiddenAct, &QAction::toggled, this, [](bool on) {
        AppSettings::get().showHidden = on;
        AppSettings::get().save();
        SettingsBus::instance()->notify();
    });

    auto *settingsAct = new QAction(Theme::icon(QStringLiteral("settings")), tr("Settings…"), this);
    settingsAct->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Comma));
    connect(settingsAct, &QAction::triggered, this, &MainWindow::showSettings);

    auto *reloadAct = new QAction(Theme::icon(QStringLiteral("refresh")), tr("Reload Sidebar"), this);
    connect(reloadAct, &QAction::triggered, this, &MainWindow::reloadSidebar);

    auto *closeTab = new QAction(this);
    closeTab->setShortcut(QKeySequence::Close);
    connect(closeTab, &QAction::triggered, this, [this] { this->closeTab(m_tabs->currentIndex()); });

    auto *quitAct = new QAction(this);
    quitAct->setShortcut(QKeySequence::Quit);
    connect(quitAct, &QAction::triggered, this, &QWidget::close);

    for (QAction *a : {newTab, connectAct, m_hiddenAct, settingsAct, reloadAct, closeTab, quitAct})
        addAction(a);
    m_globalActions = {newTab, connectAct, m_hiddenAct, reloadAct, settingsAct};

    m_sidebar = new QListWidget(this);
    m_sidebar->setObjectName(QStringLiteral("sidebar"));
    m_sidebar->setItemDelegate(new SidebarDelegate(m_sidebar));
    m_sidebar->setMouseTracking(true);
    m_sidebar->setFrameShape(QFrame::NoFrame);
    m_sidebar->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_sidebar->setContextMenuPolicy(Qt::CustomContextMenu);
    m_sidebar->setMinimumWidth(190);
    m_sidebar->viewport()->installEventFilter(this);
    m_sidebar->setAcceptDrops(true);
    m_sidebar->viewport()->setAcceptDrops(true);
    connect(m_sidebar, &QListWidget::itemClicked, this, &MainWindow::onSidebarClicked);
    connect(m_sidebar, &QListWidget::itemActivated, this, [this](QListWidgetItem *it) {
        if (QGuiApplication::mouseButtons() == Qt::NoButton) // keyboard Enter only; clicks go through itemClicked
            onSidebarClicked(it);
    });
    connect(m_sidebar, &QWidget::customContextMenuRequested, this, &MainWindow::sidebarContextMenu);

    m_tabs = new QTabWidget(this);
    m_tabs->setMovable(true);
    m_tabs->setDocumentMode(true);
    m_tabs->setTabBarAutoHide(true);
    m_tabs->tabBar()->setExpanding(false);
    m_tabs->tabBar()->setElideMode(Qt::ElideMiddle);
    m_tabs->tabBar()->setChangeCurrentOnDrag(true);
    m_tabs->tabBar()->setAcceptDrops(true);
    connect(m_tabs, &QTabWidget::currentChanged, this, [this] {
        updateTitle();
        updateSidebarState();
    });

    m_split = new QSplitter(this);
    m_split->setHandleWidth(1);
    m_split->setChildrenCollapsible(false);
    m_split->addWidget(m_sidebar);
    m_split->addWidget(m_tabs);
    m_split->setStretchFactor(1, 1);
    setCentralWidget(m_split);
}

// ------------------------------------------------------------ settings

void MainWindow::applySettings()
{
    const AppSettings &s = AppSettings::get();
    Theme::apply();
    SftpBackend::setStreamingEnabled(s.fastTransfers);
    {
        const QSignalBlocker b(m_hiddenAct);
        m_hiddenAct->setChecked(s.showHidden);
    }
    for (int i = 0; i < m_tabs->count(); ++i)
        if (auto *p = qobject_cast<ExplorerPane *>(m_tabs->widget(i)))
            p->applySettings();
    reloadSidebar();
    update();
}

void MainWindow::showSettings()
{
    SettingsDialog dlg(m_translucent, this);
    dlg.exec();
}

// ------------------------------------------------------------ sidebar

void MainWindow::reloadSidebar()
{
    const AppSettings &st = AppSettings::get();
    const int scroll = m_sidebar->verticalScrollBar()->value();
    m_hosts = SshConfig::loadHosts();
    m_sidebar->clear();
    bool first = true;

    auto header = [&](const QString &text) {
        auto *it = new QListWidgetItem(text, m_sidebar);
        it->setData(RoleKind, KindHeader);
        it->setData(RoleFirst, first);
        it->setFlags(Qt::NoItemFlags);
        first = false;
    };
    auto add = [&](const QString &icon, const QString &text, int kind, const QVariant &data) {
        auto *it = new QListWidgetItem(Theme::icon(icon), text, m_sidebar);
        it->setData(RoleKind, kind);
        it->setData(RoleData, data);
        return it;
    };

    // ---- Places
    header(tr("Places"));
    add(QStringLiteral("home"), tr("Home"), KindLocal, QDir::homePath());
    const QList<std::pair<QStandardPaths::StandardLocation, QString>> places{
        {QStandardPaths::DesktopLocation, QStringLiteral("desktop")},
        {QStandardPaths::DocumentsLocation, QStringLiteral("documents")},
        {QStandardPaths::DownloadLocation, QStringLiteral("download")},
        {QStandardPaths::MusicLocation, QStringLiteral("music")},
        {QStandardPaths::PicturesLocation, QStringLiteral("image")},
        {QStandardPaths::MoviesLocation, QStringLiteral("video")},
    };
    for (const auto &[loc, icon] : places) {
        const QString p = QStandardPaths::writableLocation(loc);
        if (!p.isEmpty() && p != QDir::homePath() && QFileInfo(p).isDir())
            add(icon, QFileInfo(p).fileName(), KindLocal, p);
    }
#ifndef Q_OS_WIN
    const QString trash = QDir::homePath() + QStringLiteral("/.local/share/Trash/files");
    if (QFileInfo(trash).isDir())
        add(QStringLiteral("trash"), tr("Trash"), KindLocal, trash);
#endif

    // ---- Pinned
    if (!st.pins.isEmpty()) {
        header(tr("Pinned"));
        for (int i = 0; i < st.pins.size(); ++i) {
            const Pin &p = st.pins[i];
            QString icon = p.isDir ? QStringLiteral("folder") : QStringLiteral("documents");
            QString where = p.path;
            if (p.kind == QLatin1String("ssh")) {
                icon = QStringLiteral("server");
                where = QStringLiteral("%1:%2").arg(p.user.isEmpty() ? p.target : p.user + '@' + p.target, p.path);
            } else if (p.kind == QLatin1String("ntfs")) {
                icon = QStringLiteral("windows");
                where = QStringLiteral("%1 (%2)").arg(p.path, p.target);
            }
            auto *it = add(icon, p.label, KindPin, i);
            it->setToolTip(where);
            it->setData(RoleHostId, pinBackendId(p));
        }
    }

    // ---- Recent
    if (st.showRecent) {
        header(tr("Recent"));
        for (const QString &v : {Recent::Today, Recent::Yesterday, Recent::Installed})
            add(Recent::icon(v), Recent::label(v), KindLocal, v);
    }

    // ---- Remote
    QList<int> configHosts, knownHosts;
    for (int i = 0; i < m_hosts.size(); ++i)
        (m_hosts[i].source == QLatin1String("Known Hosts") ? knownHosts : configHosts) << i;

    auto addHost = [&](int i, const QString &icon) {
        auto *it = add(icon, m_hosts[i].alias, KindHost, i);
        it->setToolTip(m_hosts[i].tooltip());
        it->setData(RoleHostId, SftpBackend(m_hosts[i].target, m_hosts[i].user, m_hosts[i].port, {}).id());
    };
    header(tr("Remote"));
    for (int i : configHosts)
        addHost(i, QStringLiteral("server"));
    add(QStringLiteral("plus"), tr("Connect to Server…"), KindConnect, {});

    if (st.showKnownHosts && !knownHosts.isEmpty()) {
        header(tr("Known Hosts"));
        for (int i : knownHosts)
            addHost(i, QStringLiteral("globe"));
    }

    // ---- Devices (incl. unmounted dual-boot partitions)
    const QList<Drive> drives = Drives::list(st.showUnmounted);
    m_driveSignature = Drives::signature(drives);
    if (!drives.isEmpty()) {
        header(tr("Devices"));
        for (const Drive &d : drives) {
            const QString icon = d.isRoot ? QStringLiteral("root") : d.isWindows ? QStringLiteral("windows")
                                 : d.removable                  ? QStringLiteral("usb")
                                                                : QStringLiteral("drive");
            auto *it = add(icon, d.name, KindDevice, d.mountPoint);
            it->setData(RoleDevice, d.device);
            it->setData(RoleFsType, d.fsType);
            it->setData(RoleMounted, d.mounted());
#ifdef Q_OS_LINUX
            it->setData(RoleCanEject, d.mounted() && !d.device.isEmpty() && (d.userMounted || d.removable) && !d.isRoot);
#endif
            if (d.mounted()) {
                it->setData(RoleUsage, d.fsSize > 0 ? 1.0 - double(d.avail) / double(d.fsSize) : 0.0);
                it->setToolTip(tr("%1\n%2 free of %3\n%4 · %5").arg(d.mountPoint, fmtSize(d.avail), fmtSize(d.fsSize), d.device, d.fsType));
            } else {
                it->setToolTip((d.isWindows && st.ntfsMode == 0 ? tr("Not mounted, click to open with the built-in reader\n")
                                                                 : tr("Not mounted, click to mount\n")) +
                               QStringLiteral("%1 · %2 · %3").arg(d.device, d.fsType, fmtSize(d.size)));
            }
        }
    }

    updateSidebarState();
    m_sidebar->verticalScrollBar()->setValue(scroll);
}

void MainWindow::pollDrives()
{
    if (m_mounting || !isVisible())
        return;
    const QString sig = Drives::signature(Drives::list(AppSettings::get().showUnmounted));
    if (sig != m_driveSignature)
        reloadSidebar();
}

void MainWindow::updateSidebarState()
{
    QSet<QString> connected;
    QString currentId;
    QString currentPath;
    for (int i = 0; i < m_tabs->count(); ++i) {
        auto *p = qobject_cast<ExplorerPane *>(m_tabs->widget(i));
        if (p && !p->backend()->isLocal() && p->backend()->isAlive() && !p->currentPath().isEmpty())
            connected.insert(p->backend()->id());
    }
    if (auto *p = currentPane()) {
        currentId = p->backend()->id();
        currentPath = p->currentPath();
    }

    QListWidgetItem *best = nullptr;
    int bestLen = -1;
    bool hostMatch = false;
    for (int i = 0; i < m_sidebar->count(); ++i) {
        QListWidgetItem *it = m_sidebar->item(i);
        const int kind = it->data(RoleKind).toInt();
        if (kind == KindPin) {
            const Pin &pin = AppSettings::get().pins.value(it->data(RoleData).toInt());
            if (it->data(RoleHostId).toString() == currentId && pin.path == currentPath) {
                best = it;
                hostMatch = true;
                bestLen = 1 << 20;
            }
        } else if (kind == KindHost) {
            const QString id = it->data(RoleHostId).toString();
            it->setData(RoleConnected, connected.contains(id));
            if (id == currentId && !hostMatch) {
                best = it;
                hostMatch = true;
            }
        } else if ((kind == KindLocal || kind == KindDevice) && currentId == QLatin1String("local") && !hostMatch) {
            // highlight the most specific place containing the current folder
            const QString p = it->data(RoleData).toString();
            if (p.isEmpty())
                continue;
            const bool match = currentPath == p || (p == QLatin1String("/") ? currentPath.startsWith('/')
                                                                           : currentPath.startsWith(p + '/'));
            if (match && p.size() > bestLen) {
                best = it;
                bestLen = p.size();
            }
        }
    }
    const QSignalBlocker block(m_sidebar);
    m_sidebar->clearSelection();
    if (best)
        best->setSelected(true);
    m_sidebar->viewport()->update();
}

bool MainWindow::eventFilter(QObject *obj, QEvent *ev)
{
    // Drop folders/files on the sidebar to pin them
    if (m_sidebar && obj == m_sidebar->viewport() &&
        (ev->type() == QEvent::DragEnter || ev->type() == QEvent::DragMove || ev->type() == QEvent::Drop)) {
        auto *de = static_cast<QDropEvent *>(ev);
        const QMimeData *md = de->mimeData();
        const bool own = ExplorerPane::isOwnDrag(md);
        bool local = false;
        if (!own && md && md->hasUrls())
            for (const QUrl &u : md->urls())
                local |= u.isLocalFile();
        if (!own && !local) {
            de->ignore();
            return true;
        }
        de->setDropAction(Qt::LinkAction);
        de->accept();
        if (ev->type() == QEvent::Drop) {
            if (own) {
                const DragPayload &d = ExplorerPane::currentDrag();
                for (const ClipItem &it : d.items)
                    addPin(d.backend, it.path, it.isDir);
            } else {
                for (const QUrl &u : md->urls())
                    if (u.isLocalFile())
                        addPin(LocalBackend::instance(), QDir::cleanPath(u.toLocalFile()), QFileInfo(u.toLocalFile()).isDir());
            }
        }
        return true;
    }

    // Eject button inside device rows
    if (m_sidebar && obj == m_sidebar->viewport() &&
        (ev->type() == QEvent::MouseButtonPress || ev->type() == QEvent::MouseButtonRelease ||
         ev->type() == QEvent::MouseButtonDblClick)) {
        auto *me = static_cast<QMouseEvent *>(ev);
        const QPoint pos = me->position().toPoint();
        QListWidgetItem *it = m_sidebar->itemAt(pos);
        if (it && it->data(RoleCanEject).toBool() &&
            SidebarDelegate::ejectRect(m_sidebar->visualItemRect(it)).contains(pos)) {
            if (ev->type() == QEvent::MouseButtonRelease && me->button() == Qt::LeftButton)
                unmountDrive(it->data(RoleDevice).toString(), it->data(RoleData).toString());
            return true;
        }
    }
    return QMainWindow::eventFilter(obj, ev);
}

void MainWindow::onSidebarClicked(QListWidgetItem *item)
{
    if (!item)
        return;
    switch (item->data(RoleKind).toInt()) {
    case KindLocal:
        openLocal(item->data(RoleData).toString(), false);
        break;
    case KindDevice:
        if (item->data(RoleMounted).toBool())
            openLocal(item->data(RoleData).toString(), false);
        else if (item->data(RoleFsType).toString().startsWith(QLatin1String("ntfs")) && AppSettings::get().ntfsMode == 0)
            openNtfs(item->data(RoleDevice).toString(), item->text());
        else
            mountDrive(item->data(RoleDevice).toString(), false, item->data(RoleFsType).toString(), item->text());
        break;
    case KindPin:
        openPin(item->data(RoleData).toInt());
        break;
    case KindHost: {
        const int i = item->data(RoleData).toInt();
        if (i >= 0 && i < m_hosts.size())
            connectHost(m_hosts[i]);
        break;
    }
    case KindConnect:
        updateSidebarState();
        showConnectDialog();
        break;
    default:
        break;
    }
}

void MainWindow::sidebarContextMenu(const QPoint &pos)
{
    QListWidgetItem *item = m_sidebar->itemAt(pos);
    QMenu menu(this);
    const int kind = item ? item->data(RoleKind).toInt() : -1;
    if (kind == KindHost) {
        const int i = item->data(RoleData).toInt();
        const QString id = item->data(RoleHostId).toString();
        menu.addAction(Theme::icon(QStringLiteral("link")), tr("Connect"), this, [this, i] { connectHost(m_hosts.value(i)); });
        menu.addAction(Theme::icon(QStringLiteral("tab")), tr("Open in New Tab"), this, [this, i] { connectHost(m_hosts.value(i), true); });
        if (item->data(RoleConnected).toBool())
            menu.addAction(Theme::icon(QStringLiteral("close")), tr("Disconnect"), this, [this, id] { disconnectHost(id); });
        menu.addSeparator();
    } else if (kind == KindPin) {
        const int i = item->data(RoleData).toInt();
        menu.addAction(Theme::icon(QStringLiteral("open")), tr("Open"), this, [this, i] { openPin(i); });
        menu.addAction(Theme::icon(QStringLiteral("tab")), tr("Open in New Tab"), this, [this, i] { openPin(i, true); });
        menu.addAction(Theme::icon(QStringLiteral("rename")), tr("Rename…"), this, [this, i] {
            auto &pins = AppSettings::get().pins;
            if (i < 0 || i >= pins.size())
                return;
            bool ok = false;
            const QString name = QInputDialog::getText(this, tr("Rename Pin"), tr("Name:"), QLineEdit::Normal, pins[i].label, &ok).trimmed();
            if (ok && !name.isEmpty()) {
                pins[i].label = name;
                AppSettings::get().save();
                reloadSidebar();
            }
        });
        auto move = [this](int from, int to) {
            auto &pins = AppSettings::get().pins;
            if (from < 0 || to < 0 || from >= pins.size() || to >= pins.size())
                return;
            pins.move(from, to);
            AppSettings::get().save();
            reloadSidebar();
        };
        if (i > 0)
            menu.addAction(Theme::icon(QStringLiteral("up")), tr("Move Up"), this, [move, i] { move(i, i - 1); });
        if (i < AppSettings::get().pins.size() - 1)
            menu.addAction(QIcon(), tr("Move Down"), this, [move, i] { move(i, i + 1); });
        menu.addAction(Theme::icon(QStringLiteral("unpin")), tr("Unpin"), this, [this, i] {
            auto &pins = AppSettings::get().pins;
            if (i >= 0 && i < pins.size()) {
                pins.removeAt(i);
                AppSettings::get().save();
                reloadSidebar();
            }
        });
        menu.addSeparator();
    } else if (kind == KindDevice && !item->data(RoleMounted).toBool()) {
        const QString dev = item->data(RoleDevice).toString();
        const QString fs = item->data(RoleFsType).toString();
        const QString label = item->text();
        if (fs.startsWith(QLatin1String("ntfs")))
            menu.addAction(Theme::icon(QStringLiteral("windows")), tr("Open with Built-in Reader (read-only)"), this,
                           [this, dev, label] { openNtfs(dev, label); });
        menu.addAction(Theme::icon(QStringLiteral("drive")), tr("Mount"), this, [this, dev, fs, label] { mountDrive(dev, false, fs, label); });
        menu.addAction(Theme::icon(QStringLiteral("eye")), tr("Mount Read-Only"), this, [this, dev, fs, label] { mountDrive(dev, true, fs, label); });
        menu.addSeparator();
    } else if (kind == KindLocal || kind == KindDevice) {
        const QString p = item->data(RoleData).toString();
        menu.addAction(Theme::icon(QStringLiteral("tab")), tr("Open in New Tab"), this, [this, p] { openLocal(p, true); });
        menu.addAction(Theme::icon(QStringLiteral("terminal")), tr("Open Terminal Here"), this, [this, p] {
            openLocal(p, false);
            if (auto *pane = currentPane())
                QTimer::singleShot(300, pane, &ExplorerPane::openTerminal);
        });
        if (kind == KindDevice && item->data(RoleCanEject).toBool()) {
            const QString dev = item->data(RoleDevice).toString();
            menu.addAction(Theme::icon(QStringLiteral("eject")), tr("Unmount"), this, [this, dev, p] { unmountDrive(dev, p); });
        }
        menu.addSeparator();
    }
    menu.addAction(Theme::icon(QStringLiteral("plus")), tr("Connect to Server…"), this, &MainWindow::showConnectDialog);
    menu.addAction(Theme::icon(QStringLiteral("refresh")), tr("Reload"), this, &MainWindow::reloadSidebar);
    menu.addAction(Theme::icon(QStringLiteral("rename")), tr("Edit ~/.ssh/config"), this, [] {
        if (!QFileInfo::exists(SshConfig::configPath())) {
            QDir().mkpath(SshConfig::sshDir());
            QFile f(SshConfig::configPath());
            if (f.open(QIODevice::WriteOnly))
                f.close();
        }
        QDesktopServices::openUrl(QUrl::fromLocalFile(SshConfig::configPath()));
    });
    menu.addAction(Theme::icon(QStringLiteral("settings")), tr("Settings…"), this, &MainWindow::showSettings);
    menu.exec(m_sidebar->viewport()->mapToGlobal(pos));
}

// ------------------------------------------------------------ drives

void MainWindow::mountDrive(const QString &device, bool readOnly, const QString &fsType, const QString &label)
{
    if (device.isEmpty() || m_mounting)
        return;
    m_mounting = true;
    QApplication::setOverrideCursor(Qt::BusyCursor);
    const bool ntfs = fsType.startsWith(QLatin1String("ntfs"));
    Drives::mount(device, readOnly, this, [this, device, readOnly, ntfs, fsType, label](bool ok, const QString &result) {
        QApplication::restoreOverrideCursor();
        m_mounting = false;
        if (ok) {
            reloadSidebar();
            if (!result.isEmpty())
                openLocal(result, false);
            return;
        }
        if (ntfs && !Drives::isDirtyNtfsError(result)) {
            QMessageBox box(QMessageBox::Warning, tr("Could not mount"),
                            tr("The kernel couldn't mount this NTFS drive. SSH Explorer can still open it with its "
                               "own built-in NTFS reader (read-only), which doesn't need any kernel driver."),
                            QMessageBox::NoButton, this);
            box.setDetailedText(result);
            auto *builtin = box.addButton(tr("Use Built-in Reader"), QMessageBox::AcceptRole);
            box.addButton(QMessageBox::Cancel);
            box.exec();
            if (box.clickedButton() == builtin)
                openNtfs(device, label);
            return;
        }
        if (!readOnly && Drives::isDirtyNtfsError(result)) {
            QMessageBox box(QMessageBox::Warning, tr("Windows drive is locked"),
                            tr("Windows didn't shut down completely, so this drive can't be opened for writing.\n\n"
                               "This happens when Fast Startup or hibernation is on. To fix it permanently, boot "
                               "Windows, open Control Panel → Power Options → \"Choose what the power buttons do\", "
                               "untick \"Turn on fast startup\", and shut down.\n\nOpen it read-only for now?"),
                            QMessageBox::NoButton, this);
            box.setDetailedText(result);
            auto *builtin = box.addButton(tr("Use Built-in Reader"), QMessageBox::AcceptRole);
            auto *ro = box.addButton(tr("Mount Read-Only"), QMessageBox::ActionRole);
            box.addButton(QMessageBox::Cancel);
            box.exec();
            if (box.clickedButton() == builtin)
                openNtfs(device, label);
            else if (box.clickedButton() == ro)
                mountDrive(device, true, fsType, label);
            return;
        }
        QMessageBox::warning(this, tr("Could not mount"), result);
    }, fsType);
}

void MainWindow::unmountDrive(const QString &device, const QString &mountPoint)
{
    if (device.isEmpty() || m_mounting)
        return;
    // Step every tab out of the drive first, or it will be "busy"
    for (int i = 0; i < m_tabs->count(); ++i) {
        auto *p = qobject_cast<ExplorerPane *>(m_tabs->widget(i));
        if (p && p->backend()->isLocal() && !mountPoint.isEmpty() &&
            (p->currentPath() == mountPoint || p->currentPath().startsWith(mountPoint + '/')))
            p->navigate(QDir::homePath());
    }
    m_mounting = true;
    QApplication::setOverrideCursor(Qt::BusyCursor);
    QTimer::singleShot(300, this, [this, device] {
        Drives::unmount(device, this, [this](bool ok, const QString &msg) {
            QApplication::restoreOverrideCursor();
            m_mounting = false;
            if (!ok)
                QMessageBox::warning(this, tr("Could not unmount"),
                                     msg.contains(QLatin1String("busy"), Qt::CaseInsensitive)
                                         ? tr("The drive is in use. Close any programs or terminals using it and try again.\n\n%1").arg(msg)
                                         : msg);
            reloadSidebar();
        });
    });
}

// ------------------------------------------------------------ tabs

ExplorerPane *MainWindow::currentPane() const
{
    return qobject_cast<ExplorerPane *>(m_tabs->currentWidget());
}

ExplorerPane *MainWindow::addPane(std::shared_ptr<Backend> backend, const QString &path, bool needsConnect)
{
    const auto mode = AppSettings::get().viewMode == 1 ? ExplorerPane::ListView : ExplorerPane::GridView;
    auto *pane = new ExplorerPane(std::move(backend), &m_clip, AppSettings::get().showHidden, mode, m_tabs);
    pane->setGlobalActions(m_globalActions);
    const int idx = m_tabs->addTab(pane, pane->title());

    auto *close = new QToolButton(m_tabs->tabBar());
    close->setIcon(Theme::icon(QStringLiteral("close")));
    close->setIconSize(QSize(12, 12));
    close->setFixedSize(20, 20);
    close->setToolTip(tr("Close Tab (Ctrl+W)"));
    connect(close, &QToolButton::clicked, this, [this, pane] { closeTab(m_tabs->indexOf(pane)); });
    m_tabs->tabBar()->setTabButton(idx, QTabBar::RightSide, close);
    m_tabs->setCurrentIndex(idx);

    connect(pane, &ExplorerPane::titleChanged, this, [this, pane] {
        const int i = m_tabs->indexOf(pane);
        if (i >= 0) {
            m_tabs->setTabText(i, pane->title());
            m_tabs->setTabToolTip(i, pane->currentPath());
        }
        updateTitle();
        updateSidebarState();
    });
    connect(pane, &ExplorerPane::connectionChanged, this, &MainWindow::updateSidebarState);
    connect(pane, &ExplorerPane::pinRequested, this, &MainWindow::addPin);
    connect(pane, &ExplorerPane::viewModeChanged, this, [](ExplorerPane::ViewMode m) {
        AppSettings::get().viewMode = m == ExplorerPane::ListView ? 1 : 0;
        AppSettings::get().save();
    });
    connect(pane, &ExplorerPane::openInNewTab, this, [this](std::shared_ptr<Backend> b, const QString &p) {
        addPane(std::move(b), p, false);
    });
    connect(pane, &ExplorerPane::contentChanged, this, [this, pane](std::shared_ptr<Backend> b, const QString &dir) {
        for (int i = 0; i < m_tabs->count(); ++i) {
            auto *p = qobject_cast<ExplorerPane *>(m_tabs->widget(i));
            if (p && p != pane && p->backend() == b && p->currentPath() == dir)
                p->refresh();
        }
    });

    if (needsConnect)
        pane->connectAndOpen(path);
    else
        pane->navigate(path.isEmpty() ? pane->backend()->homePath() : path, false);
    return pane;
}

void MainWindow::openLocal(const QString &path, bool newTab)
{
    auto *p = currentPane();
    if (!newTab && p && p->backend()->isLocal() && !p->isBusy()) {
        p->navigate(path);
        return;
    }
    addPane(LocalBackend::instance(), path, false);
}

Prompter MainWindow::makePrompter()
{
    QPointer<QWidget> parent(this);
    Prompter p;
    p.confirm = [parent](const QString &title, const QString &text) {
        return onUiThread([&] {
            return QMessageBox::question(parent, title, text, QMessageBox::Yes | QMessageBox::No, QMessageBox::No) ==
                   QMessageBox::Yes;
        });
    };
    p.ask = [parent](const QString &title, const QString &label, bool secret) {
        return onUiThread([&]() -> std::optional<QString> {
            bool ok = false;
            const QString v = QInputDialog::getText(parent, title, label, secret ? QLineEdit::Password : QLineEdit::Normal,
                                                    QString(), &ok);
            if (!ok)
                return std::nullopt;
            return v;
        });
    };
    return p;
}

void MainWindow::connectHost(const SshHost &host, bool forceNewTab, const QString &path)
{
    auto backend = std::make_shared<SftpBackend>(host.target, host.user, host.port, makePrompter());

    if (!forceNewTab) {
        // Reuse an existing tab for the same host
        for (int i = 0; i < m_tabs->count(); ++i) {
            auto *p = qobject_cast<ExplorerPane *>(m_tabs->widget(i));
            if (p && p->backend()->id() == backend->id()) {
                m_tabs->setCurrentIndex(i);
                if (!p->isBusy() && !p->backend()->isAlive())
                    p->connectAndOpen(path.isEmpty() ? p->currentPath() : path);
                else if (!path.isEmpty() && !p->isBusy())
                    p->navigate(path);
                return;
            }
        }
    } else {
        // Share the existing connection when one is open
        for (int i = 0; i < m_tabs->count(); ++i) {
            auto *p = qobject_cast<ExplorerPane *>(m_tabs->widget(i));
            if (p && p->backend()->id() == backend->id() && p->backend()->isAlive()) {
                addPane(p->backend(), path.isEmpty() ? p->backend()->homePath() : path, false);
                return;
            }
        }
    }
    addPane(backend, path, true);
}

void MainWindow::openNtfs(const QString &device, const QString &label, const QString &path)
{
    const QString id = QStringLiteral("ntfs:") + device;
    for (int i = 0; i < m_tabs->count(); ++i) {
        auto *p = qobject_cast<ExplorerPane *>(m_tabs->widget(i));
        if (p && p->backend()->id() == id) {
            m_tabs->setCurrentIndex(i);
            if (!p->isBusy() && !p->backend()->isAlive())
                p->connectAndOpen(path.isEmpty() ? QStringLiteral("/") : path);
            else if (!path.isEmpty() && !p->isBusy())
                p->navigate(path);
            return;
        }
    }
    addPane(std::make_shared<NtfsBackend>(device, label), path.isEmpty() ? QStringLiteral("/") : path, true);
}

QString MainWindow::pinBackendId(const Pin &pin) const
{
    if (pin.kind == QLatin1String("ssh"))
        return SftpBackend(pin.target, pin.user, pin.port, {}).id();
    if (pin.kind == QLatin1String("ntfs"))
        return QStringLiteral("ntfs:") + pin.target;
    return QStringLiteral("local");
}

void MainWindow::addPin(const std::shared_ptr<Backend> &backend, const QString &path, bool isDir)
{
    if (!backend || path.isEmpty() || Recent::isVirtual(path))
        return;
    Pin pin;
    pin.path = path;
    pin.isDir = isDir;
    pin.label = backend->fileName(path);
    if (backend->isLocal()) {
        pin.kind = QStringLiteral("local");
        if (path == QDir::homePath())
            pin.label = tr("Home");
    } else if (auto *s = dynamic_cast<SftpBackend *>(backend.get())) {
        pin.kind = QStringLiteral("ssh");
        pin.target = s->hostTarget();
        pin.user = s->userOverride();
        pin.port = s->portOverride();
        if (!isDir) { // remote files: pin the folder they're in
            pin.path = backend->parent(path);
            pin.isDir = true;
            pin.label = backend->fileName(pin.path);
        }
        if (pin.label.isEmpty() || pin.label == QLatin1String("/"))
            pin.label = s->hostTarget();
        else
            pin.label = QStringLiteral("%1 (%2)").arg(pin.label, s->hostTarget());
    } else if (auto *n = dynamic_cast<NtfsBackend *>(backend.get())) {
        pin.kind = QStringLiteral("ntfs");
        pin.target = n->id().mid(5);
        if (!isDir) {
            pin.path = backend->parent(path);
            pin.isDir = true;
            pin.label = backend->fileName(pin.path);
        }
        if (pin.label.isEmpty() || pin.label == QLatin1String("/"))
            pin.label = n->displayName();
    } else {
        return;
    }
    auto &pins = AppSettings::get().pins;
    for (const Pin &p : pins)
        if (p.kind == pin.kind && p.path == pin.path && p.target == pin.target && p.user == pin.user && p.port == pin.port)
            return; // already pinned
    pins << pin;
    AppSettings::get().save();
    reloadSidebar();
}

void MainWindow::openPin(int index, bool newTab)
{
    const auto &pins = AppSettings::get().pins;
    if (index < 0 || index >= pins.size())
        return;
    const Pin pin = pins[index];
    if (pin.kind == QLatin1String("local")) {
        const QFileInfo fi(pin.path);
        if (!fi.exists()) {
            if (QMessageBox::question(this, tr("Pinned item missing"),
                                      tr("%1 no longer exists. Remove it from the sidebar?").arg(pin.path)) == QMessageBox::Yes) {
                AppSettings::get().pins.removeAt(index);
                AppSettings::get().save();
                reloadSidebar();
            }
            return;
        }
        if (fi.isDir())
            openLocal(pin.path, newTab);
        else
            QDesktopServices::openUrl(QUrl::fromLocalFile(pin.path));
    } else if (pin.kind == QLatin1String("ssh")) {
        SshHost h;
        h.alias = pin.target;
        h.target = pin.target;
        h.user = pin.user;
        h.port = pin.port;
        connectHost(h, newTab, pin.path);
    } else if (pin.kind == QLatin1String("ntfs")) {
        openNtfs(pin.target, {}, pin.path);
    }
}

void MainWindow::disconnectHost(const QString &id)
{
    for (int i = m_tabs->count() - 1; i >= 0; --i) {
        auto *p = qobject_cast<ExplorerPane *>(m_tabs->widget(i));
        if (p && p->backend()->id() == id && !p->isBusy()) {
            m_tabs->removeTab(i);
            p->deleteLater(); // last pane holding the backend closes the session
        }
    }
    if (m_tabs->count() == 0)
        openLocal(QDir::homePath(), true);
    QTimer::singleShot(0, this, &MainWindow::updateSidebarState);
}

void MainWindow::showConnectDialog()
{
    ConnectDialog dlg(this);
    if (dlg.exec() != QDialog::Accepted)
        return;
    SshHost h = dlg.host();
    if (dlg.saveToConfig()) {
        const QString err = SshConfig::appendHost(dlg.alias(), h.target, h.user, h.port);
        if (!err.isEmpty()) {
            QMessageBox::warning(this, tr("Save Host"), tr("Could not write ~/.ssh/config: %1").arg(err));
        } else {
            reloadSidebar();
            for (const SshHost &saved : m_hosts) {
                if (saved.source == QLatin1String("SSH Config") && saved.alias == dlg.alias()) {
                    h = saved;
                    break;
                }
            }
        }
    }
    connectHost(h);
}

void MainWindow::closeTab(int index)
{
    auto *p = qobject_cast<ExplorerPane *>(m_tabs->widget(index));
    if (!p)
        return;
    if (p->isBusy()) {
        QMessageBox::information(this, tr("Busy"), tr("Wait for the current operation in this tab to finish."));
        return;
    }
    m_tabs->removeTab(index);
    p->deleteLater();
    if (m_tabs->count() == 0)
        openLocal(QDir::homePath(), true);
    QTimer::singleShot(0, this, &MainWindow::updateSidebarState);
}

void MainWindow::updateTitle()
{
    auto *p = currentPane();
    setWindowTitle(p ? QStringLiteral("%1 — SSH Explorer").arg(p->title()) : QStringLiteral("SSH Explorer"));
}

void MainWindow::closeEvent(QCloseEvent *ev)
{
    for (int i = 0; i < m_tabs->count(); ++i) {
        auto *p = qobject_cast<ExplorerPane *>(m_tabs->widget(i));
        if (p && p->isBusy()) {
            if (QMessageBox::question(this, tr("Quit"), tr("A transfer is still running. Quit anyway?")) != QMessageBox::Yes) {
                ev->ignore();
                return;
            }
            break;
        }
    }
    if (auto *p = currentPane(); p && p->backend()->isLocal() && !p->currentPath().isEmpty()) {
        AppSettings::get().lastPath = p->currentPath();
        AppSettings::get().save();
    }
    m_drivePoll.stop();
    m_keepAlive.stop();
    QSettings s;
    s.setValue(QStringLiteral("geometry"), saveGeometry());
    s.setValue(QStringLiteral("splitter"), m_split->saveState());
    ev->accept();
}
