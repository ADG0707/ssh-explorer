#pragma once

#include "SshConfig.h"

#include <QDialog>

class QLineEdit;
class QSpinBox;
class QCheckBox;

class ConnectDialog : public QDialog {
    Q_OBJECT
public:
    explicit ConnectDialog(QWidget *parent = nullptr);

    SshHost host() const;
    bool saveToConfig() const;
    QString alias() const;

    void accept() override;

private:
    QLineEdit *m_host;
    QLineEdit *m_user;
    QSpinBox *m_port;
    QCheckBox *m_save;
    QLineEdit *m_alias;
};
