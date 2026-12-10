#pragma once

#include "Backend.h"

#include <QCollator>
#include <QHash>
#include <QImage>
#include <QSet>
#include <QSortFilterProxyModel>
#include <QStyledItemDelegate>
#include <QWidget>

class Breadcrumb;
class QAbstractItemView;
class QAction;
class QFileSystemWatcher;
class QLabel;
class QLineEdit;
class QListView;
class QStackedWidget;
class QStandardItem;
class QStandardItemModel;
class QToolButton;
class QTreeView;

struct ClipItem {
    QString path;
    bool isDir = false;
    bool isLink = false;
};

// In-app clipboard (also mirrored to the system clipboard for local files)
struct Clipboard {
    std::shared_ptr<Backend> backend;
    QList<ClipItem> items;
    bool cut = false;
};

// What's being dragged out of a pane right now
struct DragPayload {
    std::shared_ptr<Backend> backend;
    QList<ClipItem> items;
};

enum FileRoles {
    RoleName = Qt::UserRole + 1,
    RoleIsDir,
    RoleIsLink,
    RoleHidden,
    RoleSort,
    RoleKey, // unique per row: full path for virtual folders, else the name
};

class FileSortProxy : public QSortFilterProxyModel {
public:
    explicit FileSortProxy(QObject *parent);
    void setShowHidden(bool show);
    void setFilterText(const QString &text);

protected:
    bool filterAcceptsRow(int row, const QModelIndex &parent) const override;
    bool lessThan(const QModelIndex &l, const QModelIndex &r) const override;

private:
    bool m_showHidden = false;
    QString m_text;
    QCollator m_coll;
};

// Icon-grid cell: big icon, up to three lines of wrapped, elided text.
class GridDelegate : public QStyledItemDelegate {
public:
    GridDelegate(int iconSize, QObject *parent);
    void setIconSize(int px);
    static QSize cellFor(int iconSize);
    void paint(QPainter *p, const QStyleOptionViewItem &opt, const QModelIndex &idx) const override;
    QSize sizeHint(const QStyleOptionViewItem &opt, const QModelIndex &idx) const override;

private:
    QSize m_cell;
    int m_icon;
};

class ExplorerPane : public QWidget {
    Q_OBJECT
public:
    enum ViewMode { GridView, ListView };

    ExplorerPane(std::shared_ptr<Backend> backend, Clipboard *clipboard, bool showHidden, ViewMode mode,
                 QWidget *parent = nullptr);

    std::shared_ptr<Backend> backend() const { return m_backend; }
    QString currentPath() const { return m_path; }
    QString title() const;
    bool isBusy() const { return m_busy; }

    void navigate(const QString &path, bool addHistory = true);
    void connectAndOpen(const QString &path = {});
    void setShowHidden(bool show);
    void setViewMode(ViewMode mode);
    ViewMode viewMode() const { return m_mode; }
    void setGlobalActions(const QList<QAction *> &actions) { m_globalActions = actions; }
    void applySettings();

    static const DragPayload &currentDrag();
    static bool isOwnDrag(const class QMimeData *md);

public slots:
    void goBack();
    void goForward();
    void goUp();
    void goHome();
    void refresh();
    void newFolder();
    void renameSelected();
    void deleteSelected();
    void copySelected();
    void cutSelected();
    void paste();
    void uploadFiles();
    void uploadFolder();
    void downloadSelected();
    void openSelected();
    void openItemLocation();
    void pinSelected();
    void copyPathToClipboard();
    void openTerminal();
    void focusPath();
    void toggleSearch();

signals:
    void titleChanged();
    void connectionChanged();
    void viewModeChanged(ExplorerPane::ViewMode mode);
    void openInNewTab(std::shared_ptr<Backend> backend, const QString &path);
    void contentChanged(std::shared_ptr<Backend> backend, const QString &dir);
    void pinRequested(std::shared_ptr<Backend> backend, const QString &path, bool isDir);

protected:
    bool eventFilter(QObject *obj, QEvent *ev) override;

private:
    struct PasteSource {
        std::shared_ptr<Backend> backend;
        QList<ClipItem> items;
        bool cut = false;
        QImage image;
        bool isValid() const { return (backend && !items.isEmpty()) || !image.isNull(); }
    };

    QAbstractItemView *activeView() const;
    const FileEntry *entryFor(const QString &key) const;
    QString pathFor(const FileEntry &e) const;
    bool isVirtual() const;
    bool writable() const;
    QList<FileEntry> selectedEntries() const;
    QList<ClipItem> selectedItems() const;
    PasteSource pasteSource() const;
    void putOnSystemClipboard(const QList<ClipItem> &items, bool cut);
    void startDrag(QAbstractItemView *view);
    void populate();
    void loadThumbnails();
    void updateStatus();
    void updateActions();
    void updateCrumbs();
    void positionOverlays();
    void flash(const QString &msg);
    void setBusy(bool busy, const QString &msg = {});
    void handleError(const QString &msg, bool offerReconnect);
    void runAsync(const QString &msg, std::function<void()> work, std::function<void()> onOk = {},
                  std::function<void()> onFinally = {}, bool offerReconnect = true);
    void runTransfer(const QString &title, std::function<void(const ProgressFn &)> work,
                     std::function<void()> onOk, std::function<void()> onFinally);
    void activate(const QModelIndex &index);
    void openEntry(const FileEntry &e);
    void openRemoteFile(const QString &remotePath);
    void startCopy(std::shared_ptr<Backend> src, QList<ClipItem> items, std::shared_ptr<Backend> dst,
                   const QString &dstDir, bool move);
    void onWatchedFileChanged(const QString &local);
    void showContextMenu(QAbstractItemView *view, const QPoint &pos);
    void showAppMenu();
    QIcon iconFor(const FileEntry &e);
    QAction *makeAction(const QString &text, const QString &icon, const QKeySequence &key,
                        void (ExplorerPane::*slot)());

    std::shared_ptr<Backend> m_backend;
    Clipboard *m_clip;
    QString m_path;
    QStringList m_back, m_fwd;
    QString m_selectAfter;
    bool m_busy = false;
    ViewMode m_mode = GridView;
    int m_thumbGen = 0;
    bool m_populating = false;

    QList<FileEntry> m_entries;
    QHash<QString, int> m_byKey;
    QHash<QString, QStandardItem *> m_items;

    QWidget *m_header = nullptr;
    QToolButton *m_backBtn = nullptr, *m_fwdBtn = nullptr, *m_searchBtn = nullptr, *m_viewBtn = nullptr,
                *m_menuBtn = nullptr;
    Breadcrumb *m_crumbs = nullptr;
    QLineEdit *m_filterEdit = nullptr;
    QStackedWidget *m_stack = nullptr;
    QListView *m_grid = nullptr;
    GridDelegate *m_gridDelegate = nullptr;
    QTreeView *m_list = nullptr;
    QStandardItemModel *m_model = nullptr;
    FileSortProxy *m_proxy = nullptr;
    QLabel *m_pill = nullptr;
    QWidget *m_empty = nullptr;
    QLabel *m_emptyIcon = nullptr;
    QLabel *m_emptyText = nullptr;

    QAction *m_actOpen = nullptr, *m_actOpenTab = nullptr, *m_actOpenLocation = nullptr, *m_actCopy = nullptr,
            *m_actCut = nullptr, *m_actPaste = nullptr, *m_actRename = nullptr, *m_actDelete = nullptr,
            *m_actNewFolder = nullptr, *m_actUploadFiles = nullptr, *m_actUploadFolder = nullptr,
            *m_actDownload = nullptr, *m_actCopyPath = nullptr, *m_actTerminal = nullptr, *m_actPin = nullptr;
    QList<QAction *> m_globalActions;

    QFileSystemWatcher *m_watcher = nullptr;
    QHash<QString, QString> m_edited; // local temp copy -> remote path
    QSet<QString> m_pendingUpload;
};
