#include "ExplorerPane.h"

#include "Breadcrumb.h"
#include "LocalBackend.h"
#include "Recent.h"
#include "Settings.h"
#include "SftpBackend.h"
#include "Theme.h"
#include "Util.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QClipboard>
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDir>
#include <QDrag>
#include <QFuture>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QFontDatabase>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QImageReader>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QMimeDatabase>
#include <QPainter>
#include <QProcess>
#include <QProgressDialog>
#include <QPushButton>
#include <QRegularExpression>
#include <QStackedWidget>
#include <QStandardItemModel>
#include <QStandardPaths>
#include <QStyle>
#include <QTemporaryDir>
#include <QTextLayout>
#include <QTimer>
#include <QToolButton>
#include <QTreeView>
#include <QUrl>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QtConcurrent/QtConcurrentRun>

#include <atomic>
#include <mutex>

namespace {

const char *const kMime = "application/x-ssh-explorer";
const char *const kGnomeMime = "x-special/gnome-copied-files";
const char *const kKdeCutMime = "application/x-kde-cutselection";
constexpr int ColLocation = 5;

DragPayload g_drag;

QByteArray pidTag() { return QByteArray::number(QCoreApplication::applicationPid()); }

// Views that hand drag starts to the pane (so we control mime data and actions)
class DragListView : public QListView {
public:
    using QListView::QListView;
    std::function<void()> onStartDrag;

protected:
    void startDrag(Qt::DropActions) override
    {
        if (onStartDrag)
            onStartDrag();
    }
};

class DragTreeView : public QTreeView {
public:
    using QTreeView::QTreeView;
    std::function<void()> onStartDrag;

protected:
    void startDrag(Qt::DropActions) override
    {
        if (onStartDrag)
            onStartDrag();
    }
};

// Dragging remote files to other apps (browsers, editors, file managers): they only
// understand local paths, so the files are fetched into a temp folder. The download starts
// when the drag leaves our window, and a drop waits for it to finish if needed.
struct RemoteDragState {
    std::function<QString()> work; // returns an error message, empty on success
    QFuture<QString> future;
    bool started = false;
    void start()
    {
        if (!started) {
            started = true;
            future = QtConcurrent::run(work);
        }
    }
};

class RemoteDragMime : public QMimeData {
public:
    explicit RemoteDragMime(std::shared_ptr<RemoteDragState> st) : m_state(std::move(st)) {}

protected:
    QVariant retrieveData(const QString &mime, QMetaType type) const override
    {
        if (mime != QString::fromLatin1(kMime) && !m_waited) {
            // another application is asking for the files: make sure they exist
            m_waited = true;
            m_state->start();
            if (!m_state->future.isFinished()) {
                QGuiApplication::setOverrideCursor(Qt::BusyCursor);
                m_state->future.waitForFinished();
                QGuiApplication::restoreOverrideCursor();
            }
            m_failed = !m_state->future.result().isEmpty();
        }
        if (m_failed && mime != QString::fromLatin1(kMime))
            return {};
        return QMimeData::retrieveData(mime, type);
    }

private:
    std::shared_ptr<RemoteDragState> m_state;
    mutable bool m_waited = false;
    mutable bool m_failed = false;
};

// Temp folders from earlier drags: keep a day (the receiving app may still be uploading)
void cleanOldDragFolders(const QString &root)
{
    const QDateTime cutoff = QDateTime::currentDateTime().addDays(-1);
    for (const QFileInfo &fi : QDir(root).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot))
        if (fi.lastModified() < cutoff)
            QDir(fi.absoluteFilePath()).removeRecursively();
}

struct TransferState {
    std::mutex mx;
    QString file;
    int files = 0;
    std::atomic<qint64> done{0};
    std::atomic<qint64> total{0};
    std::atomic<bool> cancel{false};
};

void transferOne(const std::shared_ptr<Backend> &src, const std::shared_ptr<Backend> &dst, const QString &from,
                 const QString &to, const ProgressFn &fn)
{
    if (src->isLocal()) {
        dst->copyFromLocal(from, to, fn);
    } else if (dst->isLocal()) {
        src->copyToLocal(from, to, fn);
    } else {
        // remote -> remote (or a duplicate on the same server): go through a temp dir
        QTemporaryDir tmp;
        if (!tmp.isValid())
            throw BackendError(QStringLiteral("Could not create a temporary folder"));
        const QString mid = tmp.path() + '/' + src->fileName(from);
        src->copyToLocal(from, mid, fn);
        dst->copyFromLocal(mid, to, fn);
    }
}

QString uniqueName(const QString &name, const QSet<QString> &taken)
{
    if (!taken.contains(name))
        return name;
    QString base = name, ext;
    const int dot = name.lastIndexOf('.');
    if (dot > 0) {
        base = name.left(dot);
        ext = name.mid(dot);
    }
    for (int i = 1;; ++i) {
        const QString candidate = i == 1 ? QStringLiteral("%1 (copy)%2").arg(base, ext)
                                         : QStringLiteral("%1 (copy %2)%3").arg(base).arg(i).arg(ext);
        if (!taken.contains(candidate))
            return candidate;
    }
}

QString fmtSize(qint64 bytes) { return QLocale().formattedDataSize(bytes, 1, QLocale::DataSizeTraditionalFormat); }

bool launchTerminal(const QStringList &cmd, const QString &workDir)
{
#ifdef Q_OS_WIN
    if (cmd.isEmpty()) {
        if (QProcess::startDetached(QStringLiteral("wt.exe"), {QStringLiteral("-d"), QDir::toNativeSeparators(workDir)}))
            return true;
        return QProcess::startDetached(QStringLiteral("cmd.exe"), {}, workDir);
    }
    if (QProcess::startDetached(QStringLiteral("wt.exe"), cmd, workDir))
        return true;
    QStringList args{QStringLiteral("/K")};
    args << cmd;
    return QProcess::startDetached(QStringLiteral("cmd.exe"), args, workDir);
#else
    QStringList terms;
    if (!AppSettings::get().terminal.isEmpty())
        terms << AppSettings::get().terminal;
    const QString env = qEnvironmentVariable("TERMINAL");
    if (!env.isEmpty())
        terms << env;
    terms << QStringLiteral("kitty") << QStringLiteral("alacritty") << QStringLiteral("foot")
          << QStringLiteral("ghostty") << QStringLiteral("wezterm") << QStringLiteral("konsole")
          << QStringLiteral("gnome-terminal") << QStringLiteral("xfce4-terminal") << QStringLiteral("xterm");
    for (const QString &t : terms) {
        const QString exe = QStandardPaths::findExecutable(t);
        if (exe.isEmpty())
            continue;
        const QString base = QFileInfo(exe).fileName();
        QStringList args;
        if (!cmd.isEmpty()) {
            if (base == QLatin1String("gnome-terminal"))
                args << QStringLiteral("--");
            else if (base == QLatin1String("wezterm"))
                args << QStringLiteral("start") << QStringLiteral("--");
            else if (base == QLatin1String("xfce4-terminal"))
                args << QStringLiteral("-x");
            else if (base != QLatin1String("kitty") && base != QLatin1String("foot"))
                args << QStringLiteral("-e");
            args << cmd;
        } else if (base == QLatin1String("wezterm")) {
            args << QStringLiteral("start") << QStringLiteral("--cwd") << workDir;
        }
        if (QProcess::startDetached(exe, args, workDir))
            return true;
    }
    return false;
#endif
}

} // namespace

// ============================================================ FileSortProxy

FileSortProxy::FileSortProxy(QObject *parent) : QSortFilterProxyModel(parent)
{
    m_coll.setNumericMode(true);
    m_coll.setCaseSensitivity(Qt::CaseInsensitive);
    setSortRole(RoleSort);
}

void FileSortProxy::setShowHidden(bool show)
{
    m_showHidden = show;
    invalidateFilter();
}

void FileSortProxy::setFilterText(const QString &text)
{
    m_text = text;
    invalidateFilter();
}

bool FileSortProxy::filterAcceptsRow(int row, const QModelIndex &parent) const
{
    const QModelIndex idx = sourceModel()->index(row, 0, parent);
    if (!m_showHidden && idx.data(RoleHidden).toBool())
        return false;
    if (!m_text.isEmpty() && !idx.data(RoleName).toString().contains(m_text, Qt::CaseInsensitive))
        return false;
    return true;
}

bool FileSortProxy::lessThan(const QModelIndex &l, const QModelIndex &r) const
{
    const QModelIndex l0 = sourceModel()->index(l.row(), 0);
    const QModelIndex r0 = sourceModel()->index(r.row(), 0);
    const bool ld = l0.data(RoleIsDir).toBool();
    const bool rd = r0.data(RoleIsDir).toBool();
    if (ld != rd) // folders always on top
        return sortOrder() == Qt::AscendingOrder ? ld : rd;

    const QVariant a = l.data(RoleSort), b = r.data(RoleSort);
    if (a.typeId() == QMetaType::QString) {
        const int c = m_coll.compare(a.toString(), b.toString());
        if (c != 0)
            return c < 0;
    } else {
        const qint64 x = a.toLongLong(), y = b.toLongLong();
        if (x != y)
            return x < y;
    }
    return m_coll.compare(l0.data(RoleName).toString(), r0.data(RoleName).toString()) < 0;
}

// ============================================================ GridDelegate

GridDelegate::GridDelegate(int iconSize, QObject *parent)
    : QStyledItemDelegate(parent), m_cell(cellFor(iconSize)), m_icon(iconSize) {}

QSize GridDelegate::cellFor(int iconSize) { return QSize(qMax(100, iconSize + 52), iconSize + 62); }

void GridDelegate::setIconSize(int px)
{
    m_icon = px;
    m_cell = cellFor(px);
}

QSize GridDelegate::sizeHint(const QStyleOptionViewItem &, const QModelIndex &) const { return m_cell; }

void GridDelegate::paint(QPainter *p, const QStyleOptionViewItem &opt, const QModelIndex &idx) const
{
    p->save();
    p->setRenderHint(QPainter::Antialiasing);
    const QRect r = opt.rect.adjusted(4, 3, -4, -3);
    const bool sel = opt.state & QStyle::State_Selected;
    const bool hov = opt.state & QStyle::State_MouseOver;
    const QPalette &pal = opt.palette;

    if (sel || hov) {
        QColor bg = sel ? pal.color(QPalette::Highlight) : pal.color(QPalette::Text);
        bg.setAlphaF(sel ? 0.28 : 0.06);
        p->setPen(Qt::NoPen);
        p->setBrush(bg);
        p->drawRoundedRect(r, 9, 9);
    }

    if (idx.data(RoleHidden).toBool())
        p->setOpacity(0.55);

    const QRect iconRect(r.center().x() - m_icon / 2, r.top() + 8, m_icon, m_icon);
    const QIcon icon = idx.data(Qt::DecorationRole).value<QIcon>();
    icon.paint(p, iconRect, Qt::AlignCenter);

    if (idx.data(RoleIsLink).toBool()) {
        const QRect badge(iconRect.right() - 16, iconRect.bottom() - 16, 18, 18);
        p->setPen(Qt::NoPen);
        p->setBrush(pal.color(QPalette::Window));
        p->drawEllipse(badge);
        Theme::icon(QStringLiteral("link")).paint(p, badge.adjusted(3, 3, -3, -3));
    }

    // Name: up to three wrapped lines, the last one elided
    const QString text = idx.data(RoleName).toString();
    const QFontMetrics fm(opt.font);
    const QRect tr(r.left() + 5, iconRect.bottom() + 7, r.width() - 10, r.bottom() - iconRect.bottom() - 9);
    const int maxLines = qMax(1, tr.height() / fm.lineSpacing());

    QTextLayout layout(text, opt.font);
    QTextOption to;
    to.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    layout.setTextOption(to);
    QList<QPair<int, int>> lines;
    layout.beginLayout();
    while (true) {
        QTextLine line = layout.createLine();
        if (!line.isValid())
            break;
        line.setLineWidth(tr.width());
        lines << qMakePair(line.textStart(), line.textLength());
    }
    layout.endLayout();

    p->setFont(opt.font);
    p->setPen(pal.color(QPalette::Text));
    int y = tr.top();
    for (int i = 0; i < lines.size() && i < maxLines; ++i) {
        QString s = text.mid(lines[i].first, lines[i].second);
        if (i == maxLines - 1 && i < lines.size() - 1)
            s = fm.elidedText(text.mid(lines[i].first), Qt::ElideRight, tr.width());
        p->drawText(QRect(tr.left(), y, tr.width(), fm.height()), Qt::AlignHCenter | Qt::AlignTop, s.trimmed());
        y += fm.lineSpacing();
    }
    p->restore();
}

// ============================================================ ExplorerPane

const DragPayload &ExplorerPane::currentDrag() { return g_drag; }

bool ExplorerPane::isOwnDrag(const QMimeData *md)
{
    return md && md->hasFormat(QString::fromLatin1(kMime)) && md->data(QString::fromLatin1(kMime)).startsWith(pidTag()) &&
           g_drag.backend && !g_drag.items.isEmpty();
}

QAction *ExplorerPane::makeAction(const QString &text, const QString &icon, const QKeySequence &key,
                                  void (ExplorerPane::*slot)())
{
    auto *a = new QAction(icon.isEmpty() ? QIcon() : Theme::icon(icon), text, this);
    if (!key.isEmpty()) {
        a->setShortcut(key);
        // whole pane; text fields still get their own editing keys first
        a->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    }
    addAction(a);
    connect(a, &QAction::triggered, this, slot);
    return a;
}

ExplorerPane::ExplorerPane(std::shared_ptr<Backend> backend, Clipboard *clipboard, bool showHidden, ViewMode mode,
                           QWidget *parent)
    : QWidget(parent), m_backend(std::move(backend)), m_clip(clipboard)
{
    // ---------------------------------------------------------------- header bar
    auto mkBtn = [this](const QString &icon, const QString &tip) {
        auto *b = new QToolButton(this);
        b->setIcon(Theme::icon(icon));
        b->setIconSize(QSize(18, 18));
        b->setToolTip(tip);
        b->setFixedSize(32, 32);
        return b;
    };
    m_backBtn = mkBtn(QStringLiteral("back"), tr("Back (Alt+Left)"));
    m_fwdBtn = mkBtn(QStringLiteral("forward"), tr("Forward (Alt+Right)"));
    m_searchBtn = mkBtn(QStringLiteral("search"), tr("Filter (Ctrl+F)"));
    m_searchBtn->setCheckable(true);
    m_viewBtn = mkBtn(QStringLiteral("list"), tr("List view"));
    m_menuBtn = mkBtn(QStringLiteral("menu"), tr("Menu"));
    connect(m_backBtn, &QToolButton::clicked, this, &ExplorerPane::goBack);
    connect(m_fwdBtn, &QToolButton::clicked, this, &ExplorerPane::goForward);
    connect(m_searchBtn, &QToolButton::clicked, this, &ExplorerPane::toggleSearch);
    connect(m_viewBtn, &QToolButton::clicked, this, [this] { setViewMode(m_mode == GridView ? ListView : GridView); });
    connect(m_menuBtn, &QToolButton::clicked, this, &ExplorerPane::showAppMenu);

    m_crumbs = new Breadcrumb(this);
    connect(m_crumbs, &Breadcrumb::navigateRequested, this, [this](const QString &p) { navigate(p); });

    m_filterEdit = new QLineEdit(this);
    m_filterEdit->setPlaceholderText(tr("Filter this folder…"));
    m_filterEdit->setClearButtonEnabled(true);
    m_filterEdit->setFixedWidth(220);
    m_filterEdit->addAction(Theme::icon(QStringLiteral("search")), QLineEdit::LeadingPosition);
    m_filterEdit->hide();
    m_filterEdit->installEventFilter(this);

    m_header = new QWidget(this);
    m_header->setObjectName(QStringLiteral("paneHeader"));
    m_header->setAttribute(Qt::WA_StyledBackground);
    auto *hl = new QHBoxLayout(m_header);
    hl->setContentsMargins(8, 7, 8, 7);
    hl->setSpacing(4);
    hl->addWidget(m_backBtn);
    hl->addWidget(m_fwdBtn);
    hl->addSpacing(4);
    hl->addWidget(m_crumbs, 1);
    hl->addSpacing(4);
    hl->addWidget(m_filterEdit);
    hl->addWidget(m_searchBtn);
    hl->addWidget(m_viewBtn);
    hl->addWidget(m_menuBtn);

    // ---------------------------------------------------------------- model & views
    m_model = new QStandardItemModel(0, 6, this);
    m_model->setHorizontalHeaderLabels({tr("Name"), tr("Size"), tr("Modified"), tr("Permissions"), tr("Owner"), tr("Location")});
    m_proxy = new FileSortProxy(this);
    m_proxy->setSourceModel(m_model);
    m_proxy->setShowHidden(showHidden);
    connect(m_filterEdit, &QLineEdit::textChanged, this, [this](const QString &t) {
        m_proxy->setFilterText(t);
        updateStatus();
    });

    auto *list = new DragTreeView(this);
    list->onStartDrag = [this, list] { startDrag(list); };
    m_list = list;
    m_list->setObjectName(QStringLiteral("details"));
    m_list->setModel(m_proxy);
    m_list->setRootIsDecorated(false);
    m_list->setUniformRowHeights(true);
    m_list->setIconSize(QSize(20, 20));
    m_list->setSortingEnabled(true);
    m_list->sortByColumn(0, Qt::AscendingOrder);
    m_list->header()->setStretchLastSection(false);
    m_list->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_list->header()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    m_list->header()->resizeSection(1, 90);
    m_list->header()->resizeSection(2, 160);
    m_list->header()->resizeSection(3, 110);
    m_list->header()->resizeSection(4, 90);
    m_list->header()->resizeSection(ColLocation, 220);
    m_list->setColumnHidden(ColLocation, true);

    auto *grid = new DragListView(this);
    grid->onStartDrag = [this, grid] { startDrag(grid); };
    m_grid = grid;
    m_grid->setObjectName(QStringLiteral("grid"));
    m_grid->setModel(m_proxy);
    m_grid->setViewMode(QListView::IconMode);
    m_grid->setFlow(QListView::LeftToRight);
    m_grid->setWrapping(true);
    m_grid->setResizeMode(QListView::Adjust);
    m_grid->setMovement(QListView::Static);
    m_grid->setUniformItemSizes(true);
    m_gridDelegate = new GridDelegate(AppSettings::get().iconSize, m_grid);
    m_grid->setItemDelegate(m_gridDelegate);
    m_grid->setSelectionRectVisible(true);
    m_grid->setMouseTracking(true);

    // both views share one selection
    QItemSelectionModel *oldSel = m_grid->selectionModel();
    m_grid->setSelectionModel(m_list->selectionModel());
    delete oldSel;

    for (QAbstractItemView *v : {static_cast<QAbstractItemView *>(m_list), static_cast<QAbstractItemView *>(m_grid)}) {
        v->setSelectionMode(QAbstractItemView::ExtendedSelection);
        v->setSelectionBehavior(QAbstractItemView::SelectRows);
        v->setEditTriggers(QAbstractItemView::NoEditTriggers);
        v->setContextMenuPolicy(Qt::CustomContextMenu);
        v->setDragEnabled(true);
        v->setAcceptDrops(true);
        v->setDragDropMode(QAbstractItemView::DragDrop);
        v->setDefaultDropAction(Qt::CopyAction);
        v->viewport()->setAcceptDrops(true);
        v->viewport()->installEventFilter(this);
        v->setFrameShape(QFrame::NoFrame);
        connect(v, &QAbstractItemView::activated, this, &ExplorerPane::activate);
        connect(v, &QAbstractItemView::clicked, this, [this](const QModelIndex &idx) {
            if (AppSettings::get().singleClick && QGuiApplication::keyboardModifiers() == Qt::NoModifier &&
                !style()->styleHint(QStyle::SH_ItemView_ActivateItemOnSingleClick))
                activate(idx);
        });
        connect(v, &QWidget::customContextMenuRequested, this, [this, v](const QPoint &pos) { showContextMenu(v, pos); });
    }
    connect(m_list->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this] {
        if (m_populating)
            return;
        updateStatus();
        updateActions();
    });
    connect(QGuiApplication::clipboard(), &QClipboard::dataChanged, this, &ExplorerPane::updateActions);

    m_stack = new QStackedWidget(this);
    m_stack->addWidget(m_grid);
    m_stack->addWidget(m_list);
    m_stack->installEventFilter(this);

    // ---------------------------------------------------------------- overlays
    m_pill = new QLabel(m_stack);
    m_pill->setObjectName(QStringLiteral("pill"));
    m_pill->setAttribute(Qt::WA_TransparentForMouseEvents);

    m_empty = new QWidget(m_stack);
    m_empty->setAttribute(Qt::WA_TransparentForMouseEvents);
    m_emptyIcon = new QLabel(m_empty);
    m_emptyIcon->setAlignment(Qt::AlignCenter);
    m_emptyText = new QLabel(m_empty);
    m_emptyText->setObjectName(QStringLiteral("emptyText"));
    m_emptyText->setAlignment(Qt::AlignCenter);
    m_emptyText->setWordWrap(true);
    auto *el = new QVBoxLayout(m_empty);
    el->addStretch(1);
    el->addWidget(m_emptyIcon);
    el->addSpacing(8);
    el->addWidget(m_emptyText);
    el->addStretch(1);
    m_empty->hide();

    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(0);
    lay->addWidget(m_header);
    lay->addWidget(m_stack, 1);

    // ---------------------------------------------------------------- actions
    makeAction(tr("Back"), {}, QKeySequence(Qt::ALT | Qt::Key_Left), &ExplorerPane::goBack);
    makeAction(tr("Forward"), {}, QKeySequence(Qt::ALT | Qt::Key_Right), &ExplorerPane::goForward);
    makeAction(tr("Up"), {}, QKeySequence(Qt::ALT | Qt::Key_Up), &ExplorerPane::goUp);
    makeAction(tr("Up"), {}, QKeySequence(Qt::Key_Backspace), &ExplorerPane::goUp);
    makeAction(tr("Home"), {}, QKeySequence(Qt::ALT | Qt::Key_Home), &ExplorerPane::goHome);
    makeAction(tr("Refresh"), {}, QKeySequence(Qt::Key_F5), &ExplorerPane::refresh);
    makeAction(tr("Edit Path"), {}, QKeySequence(Qt::CTRL | Qt::Key_L), &ExplorerPane::focusPath);
    makeAction(tr("Filter"), {}, QKeySequence::Find, &ExplorerPane::toggleSearch);
    auto *gridAct = new QAction(this);
    gridAct->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_1));
    gridAct->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    addAction(gridAct);
    connect(gridAct, &QAction::triggered, this, [this] { setViewMode(GridView); });
    auto *listAct = new QAction(this);
    listAct->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_2));
    listAct->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    addAction(listAct);
    connect(listAct, &QAction::triggered, this, [this] { setViewMode(ListView); });

    m_actOpen = makeAction(tr("Open"), QStringLiteral("open"), {}, &ExplorerPane::openSelected);
    m_actOpenTab = new QAction(Theme::icon(QStringLiteral("tab")), tr("Open in New Tab"), this);
    connect(m_actOpenTab, &QAction::triggered, this, [this] {
        const auto sel = selectedEntries();
        if (sel.size() == 1 && sel[0].isDir)
            emit openInNewTab(m_backend, pathFor(sel[0]));
    });
    m_actOpenLocation = makeAction(tr("Open Item Location"), QStringLiteral("location"), {}, &ExplorerPane::openItemLocation);
    m_actCopy = makeAction(tr("Copy"), QStringLiteral("copy"), QKeySequence::Copy, &ExplorerPane::copySelected);
    m_actCut = makeAction(tr("Cut"), QStringLiteral("cut"), QKeySequence::Cut, &ExplorerPane::cutSelected);
    m_actPaste = makeAction(tr("Paste"), QStringLiteral("paste"), QKeySequence::Paste, &ExplorerPane::paste);
    m_actRename = makeAction(tr("Rename…"), QStringLiteral("rename"), QKeySequence(Qt::Key_F2), &ExplorerPane::renameSelected);
    m_actDelete = makeAction(m_backend->isLocal() ? tr("Move to Trash") : tr("Delete Permanently"), QStringLiteral("trash"),
                             QKeySequence::Delete, &ExplorerPane::deleteSelected);
    m_actNewFolder = makeAction(tr("New Folder…"), QStringLiteral("folder-plus"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_N),
                                &ExplorerPane::newFolder);
    m_actUploadFiles = makeAction(tr("Upload Files…"), QStringLiteral("upload"), {}, &ExplorerPane::uploadFiles);
    m_actUploadFolder = makeAction(tr("Upload Folder…"), QStringLiteral("upload"), {}, &ExplorerPane::uploadFolder);
    m_actDownload = makeAction(tr("Download To…"), QStringLiteral("download"), {}, &ExplorerPane::downloadSelected);
    m_actCopyPath = makeAction(tr("Copy Path"), QStringLiteral("path"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_C),
                               &ExplorerPane::copyPathToClipboard);
    m_actTerminal = makeAction(tr("Open Terminal Here"), QStringLiteral("terminal"), QKeySequence(Qt::Key_F4), &ExplorerPane::openTerminal);
    m_actPin = makeAction(tr("Pin to Sidebar"), QStringLiteral("pin"), QKeySequence(Qt::CTRL | Qt::Key_D), &ExplorerPane::pinSelected);

    m_watcher = new QFileSystemWatcher(this);
    connect(m_watcher, &QFileSystemWatcher::fileChanged, this, &ExplorerPane::onWatchedFileChanged);

    applySettings();
    setViewMode(mode);
    updateCrumbs();
    updateActions();
    updateStatus();
}

QString ExplorerPane::title() const
{
    if (isVirtual())
        return Recent::label(m_path);
    QString dir = m_path.isEmpty() ? QString() : m_backend->fileName(m_path);
    if (m_backend->isLocal() && m_path == QDir::homePath())
        dir = tr("Home");
    if (dir.isEmpty() || dir == QLatin1String("/"))
        dir = m_backend->isLocal() ? m_path : QString();
    if (m_backend->isLocal())
        return dir.isEmpty() ? tr("Local") : dir;
    return dir.isEmpty() ? m_backend->displayName() : QStringLiteral("%1 — %2").arg(dir, m_backend->displayName());
}

void ExplorerPane::applySettings()
{
    const AppSettings &s = AppSettings::get();
    const int px = s.iconSize;
    m_gridDelegate->setIconSize(px);
    m_grid->setIconSize(QSize(px, px));
    m_grid->setGridSize(GridDelegate::cellFor(px));
    m_grid->doItemsLayout();
    m_proxy->setShowHidden(s.showHidden);
    m_grid->viewport()->update();
    m_list->viewport()->update();
    updateStatus();
}

QAbstractItemView *ExplorerPane::activeView() const
{
    return m_mode == GridView ? static_cast<QAbstractItemView *>(m_grid) : static_cast<QAbstractItemView *>(m_list);
}

const FileEntry *ExplorerPane::entryFor(const QString &key) const
{
    auto it = m_byKey.constFind(key);
    if (it == m_byKey.constEnd() || *it < 0 || *it >= m_entries.size())
        return nullptr;
    return &m_entries[*it];
}

QString ExplorerPane::pathFor(const FileEntry &e) const
{
    return e.fullPath.isEmpty() ? m_backend->join(m_path, e.name) : e.fullPath;
}

bool ExplorerPane::isVirtual() const { return m_backend->isLocal() && Recent::isVirtual(m_path); }

bool ExplorerPane::writable() const { return !m_backend->isReadOnly() && !isVirtual() && !m_path.isEmpty(); }

void ExplorerPane::setShowHidden(bool show)
{
    m_proxy->setShowHidden(show);
    updateStatus();
}

void ExplorerPane::setViewMode(ViewMode mode)
{
    const bool changed = m_mode != mode;
    m_mode = mode;
    m_stack->setCurrentWidget(mode == GridView ? static_cast<QWidget *>(m_grid) : m_list);
    m_viewBtn->setIcon(Theme::icon(mode == GridView ? QStringLiteral("list") : QStringLiteral("grid")));
    m_viewBtn->setToolTip(mode == GridView ? tr("List view (Ctrl+2)") : tr("Grid view (Ctrl+1)"));
    m_empty->raise();
    m_pill->raise();
    if (!m_busy)
        activeView()->setFocus();
    const QModelIndex cur = m_list->selectionModel()->currentIndex();
    if (cur.isValid())
        activeView()->scrollTo(cur);
    if (changed)
        emit viewModeChanged(mode);
}

void ExplorerPane::toggleSearch()
{
    const bool show = !m_filterEdit->isVisible() || !m_filterEdit->hasFocus();
    if (show) {
        m_filterEdit->show();
        m_filterEdit->setFocus();
        m_filterEdit->selectAll();
    } else {
        m_filterEdit->clear();
        m_filterEdit->hide();
        activeView()->setFocus();
    }
    m_searchBtn->setChecked(m_filterEdit->isVisible());
}

// ------------------------------------------------------------ overlays & status

void ExplorerPane::positionOverlays()
{
    if (!m_empty || !m_pill)
        return;
    m_empty->setGeometry(m_stack->rect());
    m_pill->adjustSize();
    m_pill->move(m_stack->width() - m_pill->width() - 18, m_stack->height() - m_pill->height() - 14);
}

void ExplorerPane::flash(const QString &msg)
{
    m_pill->setText(msg);
    m_pill->show();
    m_pill->raise();
    positionOverlays();
    QTimer::singleShot(2500, this, [this] {
        if (!m_busy)
            updateStatus();
    });
}

void ExplorerPane::updateCrumbs()
{
    QList<Crumb> crumbs;
    if (isVirtual()) {
        crumbs << Crumb{Recent::label(m_path), m_path, Theme::icon(Recent::icon(m_path))};
        m_crumbs->setCrumbs(crumbs, m_path);
        return;
    }
    QString rest = m_path;
    QString acc;

    if (m_backend->isLocal()) {
        const QString home = QDir::homePath();
        if (!m_path.isEmpty() && (m_path == home || m_path.startsWith(home + '/'))) {
            crumbs << Crumb{tr("Home"), home, Theme::icon(QStringLiteral("home"))};
            acc = home;
            rest = m_path.mid(home.size());
        } else {
#ifdef Q_OS_WIN
            const QString drive = m_path.left(3); // "C:/"
            crumbs << Crumb{drive.left(2), drive, Theme::icon(QStringLiteral("drive"))};
            acc = drive;
            rest = m_path.mid(3);
#else
            crumbs << Crumb{tr("File System"), QStringLiteral("/"), Theme::icon(QStringLiteral("drive"))};
            acc = QStringLiteral("/");
#endif
        }
    } else {
        QString label = m_backend->displayName();
        if (m_backend->isReadOnly())
            label += tr(" (read-only)");
        crumbs << Crumb{label, QStringLiteral("/"), Theme::icon(m_backend->iconName())};
        acc = QStringLiteral("/");
    }

    for (const QString &seg : rest.split('/', Qt::SkipEmptyParts)) {
        acc = m_backend->join(acc, seg);
        crumbs << Crumb{seg, acc, {}};
    }
    m_crumbs->setCrumbs(crumbs, m_path);
}

void ExplorerPane::updateStatus()
{
    if (m_busy)
        return;

    const int shown = m_proxy->rowCount();
    const bool connected = !m_path.isEmpty();

    // empty-state placeholder
    QString emptyMsg;
    QString emptyIcon = QStringLiteral("folder");
    if (!connected && !m_backend->isLocal()) {
        emptyMsg = tr("Not connected to %1\nPress F5 to connect").arg(m_backend->displayName());
        emptyIcon = m_backend->iconName();
    } else if (connected && shown == 0) {
        if (!m_filterEdit->text().isEmpty()) {
            emptyMsg = tr("No matches for “%1”").arg(m_filterEdit->text());
            emptyIcon = QStringLiteral("search");
        } else if (!m_entries.isEmpty()) {
            emptyMsg = tr("Only hidden files here\nPress Ctrl+H to show them");
            emptyIcon = QStringLiteral("eye");
        } else if (isVirtual()) {
            emptyMsg = m_path == Recent::Installed ? tr("Nothing installed in the last 30 days") : tr("No files modified in this period");
            emptyIcon = Recent::icon(m_path);
        } else {
            emptyMsg = tr("Folder is empty");
        }
    }
    if (!emptyMsg.isEmpty()) {
        m_emptyIcon->setPixmap(Theme::icon(emptyIcon).pixmap(QSize(64, 64), devicePixelRatioF(), QIcon::Disabled));
        m_emptyText->setText(emptyMsg);
        m_empty->show();
        m_empty->raise();
    } else {
        m_empty->hide();
    }

    // floating status pill
    if (!connected) {
        m_pill->hide();
        return;
    }
    QString s;
    const auto sel = selectedEntries();
    if (!sel.isEmpty()) {
        qint64 bytes = 0;
        for (const auto &e : sel)
            bytes += e.isDir ? 0 : e.size;
        s = tr("%n selected", "", sel.size());
        if (bytes > 0)
            s += QStringLiteral("  ·  %1").arg(fmtSize(bytes));
    } else {
        int folders = 0;
        qint64 bytes = 0;
        for (int r = 0; r < shown; ++r) {
            const FileEntry *e = entryFor(m_proxy->index(r, 0).data(RoleKey).toString());
            if (!e)
                continue;
            if (e->isDir)
                ++folders;
            else
                bytes += e->size;
        }
        const int files = shown - folders;
        QStringList parts;
        if (folders)
            parts << tr("%n folder(s)", "", folders);
        if (files)
            parts << (m_path == Recent::Installed ? tr("%n app(s)", "", files)
                                                   : tr("%n file(s)", "", files) + QStringLiteral(" (%1)").arg(fmtSize(bytes)));
        if (parts.isEmpty()) {
            m_pill->hide();
            return;
        }
        s = parts.join(QStringLiteral(", "));
        if (m_backend->isReadOnly())
            s += tr("  ·  read-only");
    }
    m_pill->setText(s);
    m_pill->show();
    m_pill->raise();
    positionOverlays();
}

// ------------------------------------------------------------ async plumbing

void ExplorerPane::setBusy(bool busy, const QString &msg)
{
    m_busy = busy;
    m_stack->setEnabled(!busy);
    m_crumbs->setEnabled(!busy);
    if (busy) {
        setCursor(Qt::BusyCursor);
        m_pill->setText(msg);
        m_pill->show();
        m_pill->raise();
        positionOverlays();
    } else {
        unsetCursor();
        updateStatus();
    }
    updateActions();
}

void ExplorerPane::handleError(const QString &msg, bool offerReconnect)
{
    if (offerReconnect && !m_backend->isLocal() && !m_backend->isAlive()) {
        emit connectionChanged();
        const auto r = QMessageBox::question(this, tr("Connection lost"),
                                             tr("%1\n\nThe connection to %2 was lost. Reconnect?")
                                                 .arg(msg, m_backend->displayName()));
        if (r == QMessageBox::Yes)
            connectAndOpen(m_path);
        return;
    }
    QMessageBox::warning(this, tr("Error"), msg);
}

void ExplorerPane::runAsync(const QString &msg, std::function<void()> work, std::function<void()> onOk,
                            std::function<void()> onFinally, bool offerReconnect)
{
    setBusy(true, msg);
    auto err = std::make_shared<QString>();
    auto cancelled = std::make_shared<bool>(false);
    auto *w = new QFutureWatcher<void>(this);
    connect(w, &QFutureWatcher<void>::finished, this, [=] {
        w->deleteLater();
        setBusy(false);
        if (onFinally)
            onFinally();
        if (*cancelled)
            return;
        if (!err->isEmpty()) {
            handleError(*err, offerReconnect);
            return;
        }
        if (onOk)
            onOk();
    });
    w->setFuture(QtConcurrent::run([work, err, cancelled] {
        try {
            work();
        } catch (const CancelledError &) {
            *cancelled = true;
        } catch (const std::exception &e) {
            *err = QString::fromUtf8(e.what());
            if (err->isEmpty())
                *err = QStringLiteral("Unknown error");
        } catch (...) {
            *err = QStringLiteral("Unknown error");
        }
    }));
}

void ExplorerPane::runTransfer(const QString &title, std::function<void(const ProgressFn &)> work,
                               std::function<void()> onOk, std::function<void()> onFinally)
{
    auto st = std::make_shared<TransferState>();
    auto *dlg = new QProgressDialog(title, tr("Cancel"), 0, 1000, this);
    dlg->setWindowTitle(title);
    dlg->setWindowModality(Qt::WindowModal);
    dlg->setMinimumDuration(400);
    dlg->setAutoClose(false);
    dlg->setAutoReset(false);
    dlg->setMinimumWidth(440);
    dlg->setValue(0);
    connect(dlg, &QProgressDialog::canceled, this, [st] { st->cancel = true; });

    auto *timer = new QTimer(dlg);
    connect(timer, &QTimer::timeout, dlg, [st, dlg, title] {
        QString file;
        int files;
        {
            std::lock_guard<std::mutex> lk(st->mx);
            file = st->file;
            files = st->files;
        }
        const qint64 d = st->done, t = st->total;
        dlg->setLabelText(QStringLiteral("<b>%1</b><br>%2<br><span style='color:gray'>file %3  ·  %4 of %5</span>")
                              .arg(title.toHtmlEscaped(), file.toHtmlEscaped())
                              .arg(files)
                              .arg(fmtSize(d), fmtSize(t)));
        dlg->setValue(t > 0 ? int(d * 1000 / t) : 0);
    });
    timer->start(100);

    ProgressFn fn = [st](const QString &f, qint64 d, qint64 t) {
        {
            std::lock_guard<std::mutex> lk(st->mx);
            if (st->file != f || st->files == 0) {
                ++st->files;
                st->file = f;
            }
        }
        st->done = d;
        st->total = t;
        return !st->cancel.load();
    };

    runAsync(
        title, [work, fn] { work(fn); }, onOk,
        [dlg, onFinally] {
            dlg->close();
            dlg->deleteLater();
            if (onFinally)
                onFinally();
        });
}

// ------------------------------------------------------------ navigation

void ExplorerPane::connectAndOpen(const QString &path)
{
    if (m_busy)
        return;
    auto be = m_backend;
    runAsync(
        tr("Opening %1…").arg(be->displayName()), [be] { be->reconnect(); },
        [this, path] {
            emit titleChanged();
            emit connectionChanged();
            navigate(path.isEmpty() ? m_backend->homePath() : path, false);
        },
        [this] { updateCrumbs(); }, false);
}

void ExplorerPane::navigate(const QString &path, bool addHistory)
{
    if (m_busy)
        return;
    const QString target = m_backend->normalize(path);
    auto be = m_backend;
    auto result = std::make_shared<QList<FileEntry>>();
    runAsync(
        Recent::isVirtual(target) ? tr("Searching…") : tr("Loading…"), [be, target, result] { *result = be->list(target); },
        [this, target, result, addHistory] {
            if (addHistory && !m_path.isEmpty() && m_path != target) {
                m_back << m_path;
                m_fwd.clear();
            }
            const bool sameDir = m_path == target;
            const bool wasVirtual = isVirtual();
            m_path = target;
            m_entries = *result;
            if (!sameDir) {
                m_filterEdit->clear();
                m_filterEdit->hide();
                m_searchBtn->setChecked(false);
                // Recent folders: newest first, with a Location column
                const bool virt = isVirtual();
                m_list->setColumnHidden(ColLocation, !virt);
                m_list->setColumnHidden(3, virt);
                m_list->setColumnHidden(4, virt);
                if (virt)
                    m_list->sortByColumn(2, Qt::DescendingOrder);
                else if (wasVirtual)
                    m_list->sortByColumn(0, Qt::AscendingOrder);
            }
            populate();
            updateCrumbs();
            emit titleChanged();
        },
        [this] { updateActions(); });
}

void ExplorerPane::goBack()
{
    if (m_back.isEmpty() || m_busy)
        return;
    const QString target = m_back.takeLast();
    m_fwd << m_path;
    m_selectAfter.clear();
    navigate(target, false);
}

void ExplorerPane::goForward()
{
    if (m_fwd.isEmpty() || m_busy)
        return;
    const QString target = m_fwd.takeLast();
    m_back << m_path;
    navigate(target, false);
}

void ExplorerPane::goUp()
{
    if (m_path.isEmpty() || m_busy || isVirtual())
        return;
    const QString up = m_backend->parent(m_path);
    if (up == m_path)
        return;
    m_selectAfter = m_backend->fileName(m_path);
    navigate(up);
}

void ExplorerPane::goHome()
{
    if (!m_busy)
        navigate(m_backend->homePath());
}

void ExplorerPane::refresh()
{
    if (m_busy)
        return;
    if (!m_backend->isLocal() && !m_backend->isAlive()) {
        connectAndOpen(m_path);
        return;
    }
    if (m_path.isEmpty())
        goHome();
    else
        navigate(m_path, false);
}

void ExplorerPane::focusPath() { m_crumbs->startEditing(); }

// ------------------------------------------------------------ listing

QIcon ExplorerPane::iconFor(const FileEntry &e)
{
    // Heap-allocated on purpose: icons must not be destroyed after QApplication on exit.
    static QMimeDatabase *db = new QMimeDatabase;
    static QHash<QString, QIcon> *cache = new QHash<QString, QIcon>;

    if (!e.iconName.isEmpty()) { // application entries
        const QString key = QStringLiteral("app:") + e.iconName;
        auto it = cache->constFind(key);
        if (it != cache->constEnd())
            return *it;
        QIcon ic = QFileInfo(e.iconName).isAbsolute() ? QIcon(e.iconName) : QIcon::fromTheme(e.iconName);
        if (ic.isNull())
            ic = QIcon::fromTheme(QStringLiteral("application-x-executable"));
        if (ic.isNull())
            ic = Theme::icon(QStringLiteral("package"));
        cache->insert(key, ic);
        return ic;
    }

    const QString key = e.isDir ? QStringLiteral("inode/directory") : db->mimeTypeForFile(e.name, QMimeDatabase::MatchExtension).name();
    auto it = cache->constFind(key);
    if (it != cache->constEnd())
        return *it;
    QIcon ic;
    if (e.isDir) {
        ic = QIcon::fromTheme(QStringLiteral("folder"));
        if (ic.isNull())
            ic = Theme::folderIcon();
    } else {
        const QMimeType mt = db->mimeTypeForName(key);
        ic = QIcon::fromTheme(mt.iconName());
        if (ic.isNull())
            ic = QIcon::fromTheme(mt.genericIconName());
        if (ic.isNull())
            ic = Theme::fileIcon();
    }
    cache->insert(key, ic);
    return ic;
}

void ExplorerPane::populate()
{
    const QLocale loc;
    m_populating = true;
    m_byKey.clear();
    m_items.clear();
    m_list->selectionModel()->clear();
    m_list->setSortingEnabled(false);
    m_model->removeRows(0, m_model->rowCount());

    const QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    for (int i = 0; i < m_entries.size(); ++i) {
        const FileEntry &e = m_entries[i];
        const QString key = e.fullPath.isEmpty() ? e.name : e.fullPath;
        m_byKey.insert(key, i);

        auto *name = new QStandardItem(iconFor(e), e.name);
        name->setData(e.name, RoleName);
        name->setData(key, RoleKey);
        name->setData(e.isDir, RoleIsDir);
        name->setData(e.isLink, RoleIsLink);
        name->setData(e.hidden, RoleHidden);
        name->setData(e.name, RoleSort);
        name->setToolTip(e.fullPath.isEmpty() ? (e.isLink ? tr("%1 (link)").arg(e.name) : e.name)
                                              : QStringLiteral("%1\n%2").arg(e.name, e.location));
        m_items.insert(key, name);

        auto *size = new QStandardItem(e.isDir || (e.size == 0 && !e.iconName.isEmpty()) ? QString() : fmtSize(e.size));
        size->setData(QVariant::fromValue<qint64>(e.isDir ? -1 : e.size), RoleSort);

        auto *mod = new QStandardItem(e.modified.isValid() ? loc.toString(e.modified, QStringLiteral("d MMM yyyy  HH:mm")) : QString());
        mod->setData(QVariant::fromValue<qint64>(e.modified.isValid() ? e.modified.toSecsSinceEpoch() : 0), RoleSort);

        const QString perms = permString(e);
        auto *perm = new QStandardItem(perms);
        perm->setData(perms, RoleSort);
        perm->setFont(mono);
        auto *own = new QStandardItem(e.owner);
        own->setData(e.owner, RoleSort);
        auto *locItem = new QStandardItem(e.location);
        locItem->setData(e.location, RoleSort);

        const QList<QStandardItem *> row{name, size, mod, perm, own, locItem};
        for (auto *it : row) {
            it->setEditable(false);
            if (it != name)
                it->setForeground(Theme::dimText());
        }
        m_model->appendRow(row);
    }
    m_list->setSortingEnabled(true);
    m_populating = false;

    QModelIndex select;
    if (!m_selectAfter.isEmpty()) {
        for (int r = 0; r < m_proxy->rowCount(); ++r) {
            const QModelIndex idx = m_proxy->index(r, 0);
            if (idx.data(RoleName).toString() == m_selectAfter) {
                select = idx;
                break;
            }
        }
    }
    m_selectAfter.clear();
    QAbstractItemView *v = activeView();
    if (select.isValid()) {
        v->setCurrentIndex(select);
        v->scrollTo(select);
    } else {
        if (m_proxy->rowCount() > 0)
            m_list->selectionModel()->setCurrentIndex(m_proxy->index(0, 0), QItemSelectionModel::NoUpdate);
        v->scrollToTop();
    }
    v->setFocus();
    updateStatus();
    updateActions();
    loadThumbnails();
}

void ExplorerPane::loadThumbnails()
{
    const int gen = ++m_thumbGen;
    if (!m_backend->isLocal() || !AppSettings::get().thumbnails)
        return;

    static const QSet<QString> formats = [] {
        QSet<QString> s;
        for (const QByteArray &f : QImageReader::supportedImageFormats())
            s.insert(QString::fromLatin1(f).toLower());
        s.remove(QStringLiteral("svg")); // themed icons look better for these
        s.remove(QStringLiteral("svgz"));
        s.remove(QStringLiteral("pdf"));
        return s;
    }();

    QList<QPair<QString, QString>> files; // key, path
    for (const FileEntry &e : m_entries) {
        if (e.isDir || e.size <= 0 || e.size > 40LL * 1024 * 1024 || !e.iconName.isEmpty())
            continue;
        if (formats.contains(QFileInfo(e.name).suffix().toLower()))
            files << qMakePair(e.fullPath.isEmpty() ? e.name : e.fullPath, pathFor(e));
        if (files.size() >= 500)
            break;
    }
    if (files.isEmpty())
        return;

    using Result = QList<QPair<QString, QImage>>;
    const int maxPx = qMax(160, AppSettings::get().iconSize * 2);
    auto *w = new QFutureWatcher<Result>(this);
    connect(w, &QFutureWatcher<Result>::finished, this, [this, w, gen] {
        w->deleteLater();
        if (gen != m_thumbGen)
            return; // folder changed meanwhile
        for (const auto &[key, img] : w->result()) {
            if (auto *it = m_items.value(key))
                it->setIcon(QIcon(QPixmap::fromImage(img)));
        }
    });
    w->setFuture(QtConcurrent::run([files, maxPx] {
        Result out;
        for (const auto &[key, path] : files) {
            QImageReader r(path);
            r.setAutoTransform(true);
            QSize s = r.size();
            if (!s.isValid())
                continue;
            if (s.width() > maxPx || s.height() > maxPx)
                s.scale(maxPx, maxPx, Qt::KeepAspectRatio);
            r.setScaledSize(s);
            const QImage img = r.read();
            if (!img.isNull())
                out << qMakePair(key, img);
        }
        return out;
    }));
}

QList<FileEntry> ExplorerPane::selectedEntries() const
{
    QList<FileEntry> out;
    if (m_populating)
        return out;
    for (const QModelIndex &idx : m_list->selectionModel()->selectedRows(0))
        if (const FileEntry *e = entryFor(idx.data(RoleKey).toString()))
            out << *e;
    return out;
}

QList<ClipItem> ExplorerPane::selectedItems() const
{
    QList<ClipItem> out;
    for (const FileEntry &e : selectedEntries())
        if (e.iconName.isEmpty()) // apps in Recently Installed aren't files to copy
            out << ClipItem{pathFor(e), e.isDir, e.isLink};
    return out;
}

void ExplorerPane::updateActions()
{
    if (!m_actPaste)
        return;
    const auto sel = selectedEntries();
    const bool ready = !m_busy && !m_path.isEmpty();
    const bool remote = !m_backend->isLocal();
    const bool canWrite = ready && writable();
    const bool virt = isVirtual();
    const bool apps = m_path == Recent::Installed;
    m_actOpen->setEnabled(ready && sel.size() == 1);
    m_actOpenTab->setEnabled(ready && sel.size() == 1 && sel[0].isDir);
    m_actOpenLocation->setEnabled(ready && sel.size() == 1 && !sel[0].fullPath.isEmpty() && !apps);
    m_actCopy->setEnabled(ready && !sel.isEmpty() && !apps);
    m_actCut->setEnabled(ready && !sel.isEmpty() && !apps && (m_backend->isLocal() || !m_backend->isReadOnly()));
    m_actPaste->setEnabled(canWrite && pasteSource().isValid());
    m_actRename->setEnabled(ready && sel.size() == 1 && !m_backend->isReadOnly() && !apps);
    m_actDelete->setEnabled(ready && !sel.isEmpty() && !m_backend->isReadOnly() && !apps);
    m_actNewFolder->setEnabled(canWrite);
    m_actUploadFiles->setEnabled(canWrite && remote);
    m_actUploadFolder->setEnabled(canWrite && remote);
    m_actDownload->setEnabled(ready && remote && !sel.isEmpty());
    m_actCopyPath->setEnabled(ready && !apps);
    m_actTerminal->setEnabled(ready && !virt && (m_backend->isLocal() || dynamic_cast<SftpBackend *>(m_backend.get())));
    m_actPin->setEnabled(ready && !apps && (!virt || !sel.isEmpty()));
    m_backBtn->setEnabled(!m_busy && !m_back.isEmpty());
    m_fwdBtn->setEnabled(!m_busy && !m_fwd.isEmpty());
}

// ------------------------------------------------------------ opening

void ExplorerPane::activate(const QModelIndex &index)
{
    if (const FileEntry *e = entryFor(m_proxy->index(index.row(), 0).data(RoleKey).toString()))
        openEntry(FileEntry(*e)); // copy: navigating replaces m_entries
}

void ExplorerPane::openSelected()
{
    const auto sel = selectedEntries();
    if (sel.size() == 1)
        openEntry(sel[0]);
}

void ExplorerPane::openEntry(const FileEntry &e)
{
    const QString full = pathFor(e);
    if (!e.iconName.isEmpty() || (m_path == Recent::Installed && full.endsWith(QLatin1String(".desktop")))) {
        if (full.isEmpty())
            return;
        const QString err = Recent::launch(full);
        if (err.isEmpty())
            flash(tr("Starting %1…").arg(e.name));
        else
            QMessageBox::warning(this, tr("Launch"), err);
        return;
    }
    if (e.isDir) {
        navigate(full);
    } else if (m_backend->isLocal()) {
        if (!QDesktopServices::openUrl(QUrl::fromLocalFile(full)))
            QMessageBox::warning(this, tr("Open"), tr("No application is set up to open %1").arg(e.name));
    } else {
        openRemoteFile(full);
    }
}

void ExplorerPane::openItemLocation()
{
    const auto sel = selectedEntries();
    if (sel.size() != 1)
        return;
    const QString full = pathFor(sel[0]);
    m_selectAfter = QFileInfo(full).fileName();
    navigate(QFileInfo(full).absolutePath());
}

void ExplorerPane::openRemoteFile(const QString &remotePath)
{
    const QString hash = QString::fromLatin1(
        QCryptographicHash::hash((m_backend->id() + remotePath).toUtf8(), QCryptographicHash::Md5).toHex().left(12));
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::TempLocation) + QStringLiteral("/ssh-explorer/") + hash;
    QDir().mkpath(dir);
    const QString local = dir + '/' + m_backend->fileName(remotePath);
    m_watcher->removePath(local);

    auto be = m_backend;
    const bool watch = !be->isReadOnly();
    runTransfer(
        tr("Opening %1").arg(be->fileName(remotePath)),
        [be, remotePath, local](const ProgressFn &fn) { be->copyToLocal(remotePath, local, fn); },
        [this, local, remotePath, watch] {
            if (watch) {
                m_edited.insert(local, remotePath);
                m_watcher->addPath(local);
            }
            if (!QDesktopServices::openUrl(QUrl::fromLocalFile(local)))
                QMessageBox::warning(this, tr("Open"), tr("No application is set up to open %1").arg(local));
        },
        {});
}

void ExplorerPane::onWatchedFileChanged(const QString &local)
{
    if (!m_edited.contains(local) || m_pendingUpload.contains(local))
        return;
    m_pendingUpload.insert(local);
    // Editors often save by replacing the file; wait a moment and re-watch it.
    QTimer::singleShot(800, this, [this, local] {
        if (!QFileInfo::exists(local)) {
            m_pendingUpload.remove(local);
            return;
        }
        m_watcher->addPath(local);
        const QString remote = m_edited.value(local);
        const auto r = QMessageBox::question(this, tr("Upload changes?"),
                                             tr("%1 was changed.\n\nUpload it back to %2:%3?")
                                                 .arg(QFileInfo(local).fileName(), m_backend->displayName(), remote));
        m_pendingUpload.remove(local);
        if (r != QMessageBox::Yes)
            return;
        if (m_busy) {
            QMessageBox::information(this, tr("Busy"), tr("Another operation is running. Save the file again when it finishes."));
            return;
        }
        auto be = m_backend;
        const QString remoteDir = be->parent(remote);
        runTransfer(
            tr("Uploading %1").arg(QFileInfo(local).fileName()),
            [be, local, remote](const ProgressFn &fn) { be->copyFromLocal(local, remote, fn); }, {},
            [this, be, remoteDir] {
                emit contentChanged(be, remoteDir);
                if (m_path == remoteDir)
                    refresh();
            });
    });
}

// ------------------------------------------------------------ file operations

void ExplorerPane::newFolder()
{
    if (m_busy || !writable())
        return;
    QSet<QString> taken;
    for (const auto &e : m_entries)
        taken << e.name;
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("New Folder"), tr("Folder name:"), QLineEdit::Normal,
                                               uniqueName(tr("New Folder"), taken), &ok)
                             .trimmed();
    if (!ok || name.isEmpty())
        return;
    if (name.contains('/') || name == QLatin1String(".") || name == QLatin1String("..")) {
        QMessageBox::warning(this, tr("New Folder"), tr("Invalid folder name."));
        return;
    }
    auto be = m_backend;
    const QString path = be->join(m_path, name);
    m_selectAfter = name;
    runAsync(tr("Creating %1…").arg(name), [be, path] { be->makeDir(path); }, {}, [this] { refresh(); });
}

void ExplorerPane::renameSelected()
{
    const auto sel = selectedEntries();
    if (sel.size() != 1 || m_busy || m_backend->isReadOnly())
        return;
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("Rename"), tr("New name:"), QLineEdit::Normal, sel[0].name, &ok).trimmed();
    if (!ok || name.isEmpty() || name == sel[0].name)
        return;
    if (name.contains('/')) {
        QMessageBox::warning(this, tr("Rename"), tr("Names cannot contain '/'."));
        return;
    }
    auto be = m_backend;
    const QString from = pathFor(sel[0]);
    const QString to = be->join(be->parent(from), name);
    m_selectAfter = name;
    runAsync(tr("Renaming…"), [be, from, to] { be->rename(from, to); }, {}, [this] { refresh(); });
}

void ExplorerPane::deleteSelected()
{
    const auto items = selectedItems();
    if (items.isEmpty() || m_busy || m_backend->isReadOnly())
        return;
    const QString what = items.size() == 1 ? QStringLiteral("“%1”").arg(m_backend->fileName(items[0].path))
                                           : tr("%n items", "", items.size());
    const QString msg = m_backend->isLocal()
                            ? tr("Move %1 to the trash?").arg(what)
                            : tr("Permanently delete %1 from %2?\n\nThis cannot be undone.").arg(what, m_backend->displayName());
    const bool ask = !m_backend->isLocal() || AppSettings::get().confirmTrash;
    if (ask && QMessageBox::question(this, tr("Delete"), msg, QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return;
    auto be = m_backend;
    runAsync(
        tr("Deleting…"),
        [be, items] {
            for (const auto &it : items)
                be->remove(it.path, it.isDir, it.isLink);
        },
        {}, [this] { refresh(); });
}

// ------------------------------------------------------------ clipboard

void ExplorerPane::putOnSystemClipboard(const QList<ClipItem> &items, bool cut)
{
    auto *md = new QMimeData;
    md->setData(QString::fromLatin1(kMime), pidTag() + (cut ? ":cut" : ":copy"));
    QStringList paths;
    QList<QUrl> urls;
    for (const ClipItem &it : items) {
        paths << it.path;
        if (m_backend->isLocal())
            urls << QUrl::fromLocalFile(it.path);
    }
    if (!urls.isEmpty()) {
        // Understood by Nautilus/Thunar/Nemo (gnome) and Dolphin (KDE)
        md->setUrls(urls);
        QByteArray g = cut ? "cut" : "copy";
        for (const QUrl &u : urls)
            g += '\n' + u.toEncoded();
        md->setData(QString::fromLatin1(kGnomeMime), g);
        md->setData(QString::fromLatin1(kKdeCutMime), cut ? "1" : "0");
    }
    md->setText(paths.join('\n'));
    QGuiApplication::clipboard()->setMimeData(md);
}

ExplorerPane::PasteSource ExplorerPane::pasteSource() const
{
    PasteSource src;
    const QMimeData *md = QGuiApplication::clipboard()->mimeData();
    if (!md)
        return src;

    // Our own copy/cut (works for remote files too)
    if (md->hasFormat(QString::fromLatin1(kMime)) && md->data(QString::fromLatin1(kMime)).startsWith(pidTag())) {
        if (m_clip->backend && !m_clip->items.isEmpty()) {
            src.backend = m_clip->backend;
            src.items = m_clip->items;
            src.cut = m_clip->cut;
        }
        return src;
    }

    // Files copied/cut in another file manager
    QList<ClipItem> items;
    for (const QUrl &u : md->urls())
        if (u.isLocalFile()) {
            const QFileInfo fi(u.toLocalFile());
            items << ClipItem{QDir::cleanPath(fi.absoluteFilePath()), fi.isDir(), fi.isSymLink()};
        }
    if (items.isEmpty() && md->hasFormat(QString::fromLatin1(kGnomeMime))) {
        const QList<QByteArray> lines = md->data(QString::fromLatin1(kGnomeMime)).split('\n');
        for (int i = 1; i < lines.size(); ++i) {
            const QUrl u = QUrl::fromEncoded(lines[i].trimmed());
            if (u.isLocalFile()) {
                const QFileInfo fi(u.toLocalFile());
                items << ClipItem{QDir::cleanPath(fi.absoluteFilePath()), fi.isDir(), fi.isSymLink()};
            }
        }
    }
    if (!items.isEmpty()) {
        src.backend = LocalBackend::instance();
        src.items = items;
        src.cut = md->data(QString::fromLatin1(kGnomeMime)).startsWith("cut") ||
                  md->data(QString::fromLatin1(kKdeCutMime)) == "1";
        return src;
    }

    // A screenshot or copied image
    if (md->hasImage())
        src.image = qvariant_cast<QImage>(md->imageData());
    return src;
}

void ExplorerPane::copySelected()
{
    const auto items = selectedItems();
    if (items.isEmpty())
        return;
    m_clip->backend = m_backend;
    m_clip->items = items;
    m_clip->cut = false;
    putOnSystemClipboard(items, false);
    flash(tr("%n item(s) copied", "", items.size()));
}

void ExplorerPane::cutSelected()
{
    const auto items = selectedItems();
    if (items.isEmpty() || m_backend->isReadOnly())
        return;
    m_clip->backend = m_backend;
    m_clip->items = items;
    m_clip->cut = true;
    putOnSystemClipboard(items, true);
    flash(tr("%n item(s) cut", "", items.size()));
}

void ExplorerPane::paste()
{
    if (m_busy || !writable())
        return;
    const PasteSource src = pasteSource();
    if (!src.image.isNull()) {
        const QString dir = QStandardPaths::writableLocation(QStandardPaths::TempLocation) + QStringLiteral("/ssh-explorer-paste");
        QDir().mkpath(dir);
        const QString file = dir + QStringLiteral("/Pasted image %1.png")
                                       .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH.mm.ss")));
        if (!src.image.save(file, "PNG")) {
            QMessageBox::warning(this, tr("Paste"), tr("Could not save the pasted image."));
            return;
        }
        startCopy(LocalBackend::instance(), {ClipItem{file, false, false}}, m_backend, m_path, false);
        return;
    }
    if (!src.isValid()) {
        flash(tr("Nothing to paste"));
        return;
    }
    if (src.cut && src.backend->isReadOnly()) {
        startCopy(src.backend, src.items, m_backend, m_path, false);
        return;
    }
    startCopy(src.backend, src.items, m_backend, m_path, src.cut);
    if (src.cut) {
        m_clip->items.clear();
        m_clip->backend.reset();
        QGuiApplication::clipboard()->clear();
    }
}

void ExplorerPane::uploadFiles()
{
    const QStringList files = QFileDialog::getOpenFileNames(this, tr("Upload Files to %1").arg(m_path), QDir::homePath());
    QList<ClipItem> items;
    for (const QString &f : files)
        items << ClipItem{f, false, false};
    startCopy(LocalBackend::instance(), items, m_backend, m_path, false);
}

void ExplorerPane::uploadFolder()
{
    const QString dir = QFileDialog::getExistingDirectory(this, tr("Upload Folder to %1").arg(m_path), QDir::homePath());
    if (!dir.isEmpty())
        startCopy(LocalBackend::instance(), {ClipItem{dir, true, false}}, m_backend, m_path, false);
}

void ExplorerPane::downloadSelected()
{
    const auto items = selectedItems();
    if (items.isEmpty())
        return;
    const QString dir = QFileDialog::getExistingDirectory(
        this, tr("Download To"), QStandardPaths::writableLocation(QStandardPaths::DownloadLocation));
    if (!dir.isEmpty())
        startCopy(m_backend, items, LocalBackend::instance(), dir, false);
}

void ExplorerPane::startCopy(std::shared_ptr<Backend> src, QList<ClipItem> items, std::shared_ptr<Backend> dst,
                             const QString &dstDir, bool move)
{
    if (items.isEmpty() || m_busy)
        return;
    if (dst->isReadOnly() || (dst->isLocal() && Recent::isVirtual(dstDir))) {
        flash(tr("Can't paste here"));
        return;
    }
    if (move && src->isReadOnly())
        move = false;
    const bool sameBackend = src == dst;
    const bool knowTaken = dst == m_backend && dstDir == m_path;
    QSet<QString> taken;
    if (knowTaken)
        for (const auto &e : m_entries)
            taken << e.name;

    struct Job {
        ClipItem item;
        QString dest;
        QString name;
    };
    QList<Job> jobs;
    QStringList conflicts;
    const QString nd = dst->normalize(dstDir);

    for (const ClipItem &it : items) {
        QString name = src->fileName(it.path);
        if (sameBackend) {
            const QString np = dst->normalize(it.path);
            if (it.isDir && !it.isLink && (nd == np || nd.startsWith(np.endsWith('/') ? np : np + '/'))) {
                QMessageBox::warning(this, tr("Paste"), tr("Cannot copy a folder into itself."));
                return;
            }
            if (src->parent(np) == nd) {
                if (move)
                    continue;                   // moving onto itself: nothing to do
                name = uniqueName(name, taken); // duplicate in place
                taken << name;
                jobs << Job{it, dst->join(dstDir, name), name};
                continue;
            }
        }
        const QString dest = dst->join(dstDir, name);
        const bool exists = knowTaken ? taken.contains(name) : (dst->isLocal() && QFileInfo::exists(dest));
        if (exists)
            conflicts << name;
        jobs << Job{it, dest, name};
    }

    if (!conflicts.isEmpty()) {
        QString list = conflicts.mid(0, 10).join('\n');
        if (conflicts.size() > 10)
            list += QStringLiteral("\n…");
        QMessageBox box(QMessageBox::Question, tr("Replace?"),
                        tr("%n item(s) already exist in the destination:", "", conflicts.size()) + QStringLiteral("\n\n") + list,
                        QMessageBox::NoButton, this);
        auto *replace = box.addButton(tr("Replace"), QMessageBox::AcceptRole);
        auto *skip = box.addButton(tr("Skip These"), QMessageBox::ActionRole);
        box.addButton(QMessageBox::Cancel);
        box.exec();
        if (box.clickedButton() == skip) {
            const QSet<QString> skipSet(conflicts.begin(), conflicts.end());
            jobs.erase(std::remove_if(jobs.begin(), jobs.end(), [&](const Job &j) { return skipSet.contains(j.name); }), jobs.end());
        } else if (box.clickedButton() != replace) {
            return;
        }
    }
    if (jobs.isEmpty())
        return;

    const QString srcDir = src->parent(items.first().path);
    auto finish = [this, src, dst, nd, srcDir, move] {
        emit contentChanged(dst, nd);
        if (move)
            emit contentChanged(src, srcDir);
        refresh();
    };

    if (move && sameBackend) {
        runAsync(
            tr("Moving…"),
            [dst, jobs] {
                for (const Job &j : jobs) {
                    if (dst->exists(j.dest))
                        dst->remove(j.dest, j.item.isDir, j.item.isLink);
                    dst->rename(j.item.path, j.dest);
                }
            },
            {}, finish);
        return;
    }

    runTransfer(
        move ? tr("Moving") : tr("Copying"),
        [src, dst, jobs, move](const ProgressFn &fn) {
            for (const Job &j : jobs) {
                transferOne(src, dst, j.item.path, j.dest, fn);
                if (move)
                    src->remove(j.item.path, j.item.isDir, j.item.isLink);
            }
        },
        {}, finish);
}

void ExplorerPane::copyPathToClipboard()
{
    QStringList paths;
    for (const auto &it : selectedItems())
        paths << it.path;
    if (paths.isEmpty())
        paths << m_path;
    QGuiApplication::clipboard()->setText(paths.join('\n'));
    flash(tr("Path copied"));
}

void ExplorerPane::pinSelected()
{
    const auto sel = selectedEntries();
    if (sel.isEmpty()) {
        if (!isVirtual() && !m_path.isEmpty())
            emit pinRequested(m_backend, m_path, true);
        return;
    }
    for (const FileEntry &e : sel)
        if (e.iconName.isEmpty())
            emit pinRequested(m_backend, pathFor(e), e.isDir);
}

void ExplorerPane::openTerminal()
{
    if (m_path.isEmpty() || isVirtual())
        return;
    QStringList cmd;
    QString workDir = QDir::homePath();
    if (m_backend->isLocal()) {
        workDir = m_path;
    } else if (auto *s = dynamic_cast<SftpBackend *>(m_backend.get())) {
        cmd = s->sshCommand();
        static const QRegularExpression winPath(QStringLiteral("^/[A-Za-z]:"));
        if (!winPath.match(m_path).hasMatch()) {
            QString q = m_path;
            q.replace('\'', QStringLiteral("'\\''"));
            cmd.insert(1, QStringLiteral("-t"));
            cmd << QStringLiteral("cd '%1' && exec \"$SHELL\" -l").arg(q);
        }
    } else {
        return;
    }
    if (!launchTerminal(cmd, workDir))
        QMessageBox::warning(this, tr("Terminal"), tr("No terminal emulator found. Set one in Settings → Behaviour."));
}

// ------------------------------------------------------------ drag & drop

void ExplorerPane::startDrag(QAbstractItemView *view)
{
    const auto items = selectedItems();
    if (items.isEmpty() || m_busy)
        return;
    g_drag = DragPayload{m_backend, items};

    std::shared_ptr<RemoteDragState> remote;
    QMimeData *md = nullptr;
    QList<QUrl> urls;
    if (m_backend->isLocal()) { // other apps can take local files directly
        md = new QMimeData;
        for (const ClipItem &it : items)
            urls << QUrl::fromLocalFile(it.path);
    } else {
        const QString root = QStandardPaths::writableLocation(QStandardPaths::TempLocation) + QStringLiteral("/ssh-explorer-drag");
        cleanOldDragFolders(root);
        const QString dir = root + '/' + QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss-zzz"));
        QDir().mkpath(dir);
        QList<QPair<QString, QString>> jobs; // remote path, local path
        for (const ClipItem &it : items) {
            const QString local = dir + '/' + m_backend->fileName(it.path);
            jobs << qMakePair(it.path, local);
            urls << QUrl::fromLocalFile(local);
        }
        remote = std::make_shared<RemoteDragState>();
        auto be = m_backend;
        remote->work = [be, jobs]() -> QString {
            try {
                for (const auto &[from, to] : jobs)
                    be->copyToLocal(from, to, {});
                return {};
            } catch (const std::exception &e) {
                return QString::fromUtf8(e.what());
            }
        };
        md = new RemoteDragMime(remote);
    }
    md->setData(QString::fromLatin1(kMime), pidTag() + ":drag");
    md->setUrls(urls);

    // drag image: first item's icon with a count badge
    const auto sel = selectedEntries();
    const int px = 48;
    QPixmap pm(px + 16, px + 16);
    pm.fill(Qt::transparent);
    {
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing);
        QIcon ic = sel.isEmpty() ? Theme::fileIcon() : iconFor(sel.first());
        ic.paint(&p, QRect(4, 4, px, px));
        if (items.size() > 1) {
            const QRect badge(px - 8, px - 8, 22, 22);
            p.setPen(Qt::NoPen);
            p.setBrush(Theme::accent());
            p.drawEllipse(badge);
            p.setPen(Qt::white);
            QFont f = font();
            f.setBold(true);
            f.setPointSizeF(f.pointSizeF() * 0.8);
            p.setFont(f);
            p.drawText(badge, Qt::AlignCenter, QString::number(items.size()));
        }
    }

    auto *drag = new QDrag(view);
    drag->setMimeData(md);
    drag->setPixmap(pm);
    drag->setHotSpot(QPoint(px / 2, px / 2));
    if (remote) {
        // leaving our window (target becomes null): start fetching for the other app
        connect(drag, &QDrag::targetChanged, this, [this, remote](QObject *target) {
            if (!target && !remote->started) {
                remote->start();
                flash(tr("Fetching for drop…"));
            }
        });
    }
    Qt::DropActions actions = Qt::CopyAction;
    if (!m_backend->isReadOnly())
        actions |= Qt::MoveAction;
    drag->exec(actions, Qt::CopyAction);
    g_drag = DragPayload{};

    if (remote && remote->started) {
        // report problems with the background download (the drop itself can't show them)
        auto *w = new QFutureWatcher<QString>(this);
        connect(w, &QFutureWatcher<QString>::finished, this, [this, w] {
            const QString err = w->result();
            w->deleteLater();
            if (!err.isEmpty())
                QMessageBox::warning(this, tr("Drag and drop"), tr("Could not fetch the files for dropping:\n\n%1").arg(err));
        });
        w->setFuture(remote->future);
    }
}

bool ExplorerPane::eventFilter(QObject *obj, QEvent *ev)
{
    if (!m_grid || !m_list || !m_stack || !m_pill)
        return QWidget::eventFilter(obj, ev); // still constructing
    if (obj == m_stack && ev->type() == QEvent::Resize) {
        positionOverlays();
        return false;
    }
    if (obj == m_filterEdit && ev->type() == QEvent::KeyPress) {
        auto *ke = static_cast<QKeyEvent *>(ev);
        if (ke->key() == Qt::Key_Escape) {
            m_filterEdit->clear();
            m_filterEdit->hide();
            m_searchBtn->setChecked(false);
            activeView()->setFocus();
            return true;
        }
        if (ke->key() == Qt::Key_Down || ke->key() == Qt::Key_Return) {
            activeView()->setFocus();
            if (m_proxy->rowCount() > 0)
                activeView()->setCurrentIndex(m_proxy->index(0, 0));
            return true;
        }
    }

    QAbstractItemView *view = nullptr;
    if (obj == m_grid->viewport())
        view = m_grid;
    else if (obj == m_list->viewport())
        view = m_list;
    if (!view)
        return QWidget::eventFilter(obj, ev);

    if (ev->type() == QEvent::Wheel && view == m_grid) {
        auto *we = static_cast<QWheelEvent *>(ev);
        if (we->modifiers() & Qt::ControlModifier) {
            const int step = we->angleDelta().y() > 0 ? 8 : we->angleDelta().y() < 0 ? -8 : 0;
            AppSettings &st = AppSettings::get();
            const int px = qBound(32, st.iconSize + step, 160);
            if (px != st.iconSize) {
                st.iconSize = px;
                st.save();
                SettingsBus::instance()->notify();
            }
            return true;
        }
    }

    auto localItems = [](const QMimeData *md) {
        QList<ClipItem> out;
        if (!md || !md->hasUrls())
            return out;
        for (const QUrl &u : md->urls())
            if (u.isLocalFile()) {
                const QFileInfo fi(u.toLocalFile());
                out << ClipItem{QDir::cleanPath(fi.absoluteFilePath()), fi.isDir(), fi.isSymLink()};
            }
        return out;
    };

    // Where would a drop land, and would it move or copy?
    auto target = [this, view](const QPoint &pos) {
        QString t = m_path;
        const QModelIndex idx = view->indexAt(pos);
        if (idx.isValid()) {
            const QModelIndex n = m_proxy->index(idx.row(), 0);
            if (n.data(RoleIsDir).toBool())
                if (const FileEntry *e = entryFor(n.data(RoleKey).toString()))
                    t = pathFor(*e);
        }
        return t;
    };
    auto wantsMove = [this](const QDropEvent *de, bool own) {
        const Qt::KeyboardModifiers mods = de->modifiers();
        if (mods & Qt::ControlModifier)
            return false;
        if (mods & Qt::ShiftModifier)
            return true;
        // like other file managers: moving within one place, copying between places
        return own && g_drag.backend == m_backend;
    };

    switch (ev->type()) {
    case QEvent::DragEnter:
    case QEvent::DragMove: {
        auto *de = static_cast<QDragMoveEvent *>(ev);
        const bool own = isOwnDrag(de->mimeData());
        if (!m_busy && writable() && (own || !localItems(de->mimeData()).isEmpty())) {
            de->setDropAction(wantsMove(de, own) ? Qt::MoveAction : Qt::CopyAction);
            de->accept();
        } else {
            de->ignore();
        }
        return true;
    }
    case QEvent::Drop: {
        auto *de = static_cast<QDropEvent *>(ev);
        const bool own = isOwnDrag(de->mimeData());
        std::shared_ptr<Backend> src;
        QList<ClipItem> items;
        if (own) {
            src = g_drag.backend;
            items = g_drag.items;
        } else {
            src = LocalBackend::instance();
            items = localItems(de->mimeData());
        }
        if (items.isEmpty() || !writable())
            return true;
        const bool move = wantsMove(de, own);
        de->setDropAction(move ? Qt::MoveAction : Qt::CopyAction);
        de->accept();
        const QString dest = target(de->position().toPoint());
        // defer so the drag source isn't blocked by our dialogs
        QTimer::singleShot(0, this, [this, src, items, dest, move] { startCopy(src, items, m_backend, dest, move); });
        return true;
    }
    default:
        return QWidget::eventFilter(obj, ev);
    }
}

// ------------------------------------------------------------ menus

void ExplorerPane::showContextMenu(QAbstractItemView *view, const QPoint &pos)
{
    const QModelIndex idx = view->indexAt(pos);
    if (!idx.isValid())
        view->clearSelection();
    else if (!view->selectionModel()->isSelected(idx))
        view->setCurrentIndex(idx);
    updateActions();

    const auto sel = selectedEntries();
    const bool apps = m_path == Recent::Installed;
    QMenu menu(this);
    if (!sel.isEmpty()) {
        menu.addAction(m_actOpen);
        if (sel.size() == 1 && sel[0].isDir)
            menu.addAction(m_actOpenTab);
        if (isVirtual() && !apps)
            menu.addAction(m_actOpenLocation);
        if (apps)
            return void(menu.exec(view->viewport()->mapToGlobal(pos)));
        menu.addSeparator();
        if (!m_backend->isReadOnly())
            menu.addAction(m_actCut);
        menu.addAction(m_actCopy);
    }
    if (writable())
        menu.addAction(m_actPaste);
    menu.addSeparator();
    if (!sel.isEmpty() && !m_backend->isReadOnly()) {
        menu.addAction(m_actRename);
        menu.addAction(m_actDelete);
        menu.addSeparator();
    }
    if (writable())
        menu.addAction(m_actNewFolder);
    if (!m_backend->isLocal()) {
        menu.addSeparator();
        if (writable()) {
            menu.addAction(m_actUploadFiles);
            menu.addAction(m_actUploadFolder);
        }
        if (!sel.isEmpty())
            menu.addAction(m_actDownload);
    }
    menu.addSeparator();
    m_actPin->setText(sel.isEmpty() ? tr("Pin This Folder") : tr("Pin to Sidebar"));
    if (m_actPin->isEnabled())
        menu.addAction(m_actPin);
    menu.addAction(m_actCopyPath);
    if (m_actTerminal->isEnabled())
        menu.addAction(m_actTerminal);
    menu.exec(view->viewport()->mapToGlobal(pos));
}

void ExplorerPane::showAppMenu()
{
    updateActions();
    QMenu menu(this);
    if (writable())
        menu.addAction(m_actNewFolder);
    if (m_actTerminal->isEnabled())
        menu.addAction(m_actTerminal);
    if (!m_backend->isLocal() && writable()) {
        menu.addAction(m_actUploadFiles);
        menu.addAction(m_actUploadFolder);
    }
    m_actPin->setText(tr("Pin This Folder"));
    if (!isVirtual() && !m_path.isEmpty()) {
        QAction *pinHere = menu.addAction(Theme::icon(QStringLiteral("pin")), tr("Pin This Folder"));
        connect(pinHere, &QAction::triggered, this, [this] { emit pinRequested(m_backend, m_path, true); });
    }
    menu.addSeparator();

    QMenu *sortMenu = menu.addMenu(Theme::icon(QStringLiteral("sort")), tr("Sort By"));
    auto *group = new QActionGroup(sortMenu);
    const int col = m_list->header()->sortIndicatorSection();
    const Qt::SortOrder order = m_list->header()->sortIndicatorOrder();
    const QList<QPair<QString, int>> sorts{{tr("Name"), 0}, {tr("Size"), 1}, {tr("Modified"), 2}};
    for (const auto &[label, c] : sorts) {
        QAction *a = sortMenu->addAction(label);
        a->setCheckable(true);
        a->setChecked(col == c);
        group->addAction(a);
        const int cc = c;
        connect(a, &QAction::triggered, this, [this, cc] {
            m_list->sortByColumn(cc, cc == 0 ? Qt::AscendingOrder : Qt::DescendingOrder);
        });
    }
    sortMenu->addSeparator();
    QAction *rev = sortMenu->addAction(tr("Reversed Order"));
    rev->setCheckable(true);
    rev->setChecked(order == Qt::DescendingOrder);
    connect(rev, &QAction::triggered, this, [this, col, order] {
        m_list->sortByColumn(col, order == Qt::AscendingOrder ? Qt::DescendingOrder : Qt::AscendingOrder);
    });

    QAction *viewToggle = menu.addAction(Theme::icon(m_mode == GridView ? QStringLiteral("list") : QStringLiteral("grid")),
                                         m_mode == GridView ? tr("List View") : tr("Grid View"));
    connect(viewToggle, &QAction::triggered, this, [this] { setViewMode(m_mode == GridView ? ListView : GridView); });
    QAction *refreshAct = menu.addAction(Theme::icon(QStringLiteral("refresh")), tr("Refresh"));
    refreshAct->setShortcut(QKeySequence(Qt::Key_F5));
    connect(refreshAct, &QAction::triggered, this, &ExplorerPane::refresh);

    if (!m_globalActions.isEmpty()) {
        menu.addSeparator();
        menu.addActions(m_globalActions);
    }
    const QPoint at = m_menuBtn->mapToGlobal(QPoint(m_menuBtn->width(), m_menuBtn->height() + 4));
    menu.exec(at - QPoint(menu.sizeHint().width(), 0));
}
