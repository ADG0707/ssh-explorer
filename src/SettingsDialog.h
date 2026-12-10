#pragma once

#include <QDialog>

class QLabel;
class QListWidget;
class QStackedWidget;
class QVBoxLayout;

// Changes apply live and are saved immediately.
class SettingsDialog : public QDialog {
    Q_OBJECT
public:
    explicit SettingsDialog(bool windowIsTranslucent, QWidget *parent = nullptr);

private:
    QWidget *page(const QString &title, const QString &subtitle, QVBoxLayout *&body);
    QWidget *appearancePage();
    QWidget *behaviourPage();
    QWidget *sidebarPage();
    void changed();

    QListWidget *m_nav;
    QStackedWidget *m_pages;
    QLabel *m_restartHint = nullptr;
    bool m_translucent;
};
