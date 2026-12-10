#pragma once

#include "ExplorerPane.h"
#include "Settings.h"
#include "SftpBackend.h"
#include "SshConfig.h"

#include <QMainWindow>
#include <QTimer>

class QListWidget;
class QListWidgetItem;
class QSplitter;
class QTabWidget;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    MainWindow();

protected:
    void closeEvent(QCloseEvent *ev) override;
    bool eventFilter(QObject *obj, QEvent *ev) override;

private:
    void buildUi();
    void reloadSidebar();
    void updateSidebarState();
    void pollDrives();
    void onSidebarClicked(QListWidgetItem *item);
    void sidebarContextMenu(const QPoint &pos);
    void applySettings();
    void showSettings();

    void mountDrive(const QString &device, bool readOnly, const QString &fsType = {}, const QString &label = {});
    void openNtfs(const QString &device, const QString &label, const QString &path = {});
    void addPin(const std::shared_ptr<Backend> &backend, const QString &path, bool isDir);
    void openPin(int index, bool newTab = false);
    QString pinBackendId(const Pin &pin) const;
    void unmountDrive(const QString &device, const QString &mountPoint);

    ExplorerPane *currentPane() const;
    ExplorerPane *addPane(std::shared_ptr<Backend> backend, const QString &path, bool needsConnect);
    void openLocal(const QString &path, bool newTab);
    void connectHost(const SshHost &host, bool forceNewTab = false, const QString &path = {});
    void disconnectHost(const QString &id);
    void showConnectDialog();
    void closeTab(int index);
    void updateTitle();
    Prompter makePrompter();

    QSplitter *m_split = nullptr;
    QListWidget *m_sidebar = nullptr;
    QTabWidget *m_tabs = nullptr;
    QAction *m_hiddenAct = nullptr;
    QList<QAction *> m_globalActions;
    QList<SshHost> m_hosts;
    Clipboard m_clip;
    QTimer m_keepAlive;
    QTimer m_drivePoll;
    QString m_driveSignature;
    bool m_translucent = false;
    bool m_mounting = false;
};
