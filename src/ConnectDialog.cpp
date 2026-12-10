#include "ConnectDialog.h"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>

ConnectDialog::ConnectDialog(QWidget *parent) : QDialog(parent)
{
    setWindowTitle(tr("Connect to Server"));

    m_host = new QLineEdit(this);
    m_host->setPlaceholderText(tr("server.example.com, 192.168.1.10 or user@host"));
    m_user = new QLineEdit(this);
    m_user->setPlaceholderText(tr("from ssh config / current user"));
    m_port = new QSpinBox(this);
    m_port->setRange(0, 65535);
    m_port->setSpecialValueText(tr("Default (22)"));
    m_port->setValue(0);
    m_save = new QCheckBox(tr("Save to ~/.ssh/config as:"), this);
    m_alias = new QLineEdit(this);
    m_alias->setPlaceholderText(tr("alias, e.g. homeserver"));
    m_alias->setEnabled(false);
    connect(m_save, &QCheckBox::toggled, m_alias, &QWidget::setEnabled);
    connect(m_host, &QLineEdit::textChanged, this, [this](const QString &t) {
        if (!m_alias->isModified())
            m_alias->setText(t.section('@', -1).section('.', 0, 0));
    });

    auto *hint = new QLabel(tr("Works with Linux and Windows (OpenSSH Server) hosts. "
                               "Keys from ssh-agent and ~/.ssh are tried first, then password."),
                            this);
    hint->setWordWrap(true);
    hint->setStyleSheet(QStringLiteral("color: palette(mid);"));

    auto *form = new QFormLayout;
    form->addRow(tr("Host:"), m_host);
    form->addRow(tr("User:"), m_user);
    form->addRow(tr("Port:"), m_port);
    form->addRow(m_save, m_alias);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("Connect"));
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto *lay = new QVBoxLayout(this);
    lay->addLayout(form);
    lay->addWidget(hint);
    lay->addWidget(buttons);
    resize(460, sizeHint().height());
}

void ConnectDialog::accept()
{
    if (m_host->text().trimmed().isEmpty()) {
        m_host->setFocus();
        return;
    }
    if (m_save->isChecked()) {
        const QString a = m_alias->text().trimmed();
        if (a.isEmpty() || a.contains(' ') || a.contains('*') || a.contains('?')) {
            QMessageBox::warning(this, windowTitle(), tr("Enter an alias without spaces or wildcards."));
            m_alias->setFocus();
            return;
        }
    }
    QDialog::accept();
}

SshHost ConnectDialog::host() const
{
    SshHost h;
    QString host = m_host->text().trimmed();
    QString user = m_user->text().trimmed();
    if (host.contains('@')) {
        if (user.isEmpty())
            user = host.section('@', 0, 0);
        host = host.section('@', 1);
    }
    h.alias = host;
    h.target = host;
    h.hostName = host;
    h.user = user;
    h.port = m_port->value();
    h.source = QStringLiteral("Manual");
    return h;
}

bool ConnectDialog::saveToConfig() const { return m_save->isChecked(); }
QString ConnectDialog::alias() const { return m_alias->text().trimmed(); }
