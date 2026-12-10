#include "Breadcrumb.h"

#include "Theme.h"

#include <QEvent>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMouseEvent>
#include <QToolButton>

Breadcrumb::Breadcrumb(QWidget *parent) : QFrame(parent)
{
    setObjectName(QStringLiteral("breadcrumb"));
    setFixedHeight(32);
    setCursor(Qt::IBeamCursor);

    m_box = new QWidget(this);
    m_box->setCursor(Qt::ArrowCursor);
    m_lay = new QHBoxLayout(m_box);
    m_lay->setContentsMargins(4, 0, 4, 0);
    m_lay->setSpacing(0);

    m_overflow = new QToolButton(m_box);
    m_overflow->setText(QStringLiteral("…"));
    m_overflow->setToolTip(tr("Show hidden path segments"));
    m_overflow->hide();
    connect(m_overflow, &QToolButton::clicked, this, [this] {
        QMenu menu(this);
        for (int i = 0; i < m_buttons.size(); ++i) {
            if (m_buttons[i]->isVisible())
                break;
            const QString p = m_crumbs[i].path;
            menu.addAction(m_crumbs[i].icon, m_crumbs[i].label, this, [this, p] { emit navigateRequested(p); });
        }
        menu.exec(m_overflow->mapToGlobal(QPoint(0, m_overflow->height())));
    });

    m_edit = new QLineEdit(this);
    m_edit->hide();
    m_edit->installEventFilter(this);
    connect(m_edit, &QLineEdit::returnPressed, this, [this] {
        const QString t = m_edit->text().trimmed();
        finishEditing();
        if (!t.isEmpty())
            emit navigateRequested(t);
    });

    auto *outer = new QHBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->addWidget(m_box, 1);
    outer->addWidget(m_edit, 1);
}

void Breadcrumb::setCrumbs(const QList<Crumb> &crumbs, const QString &fullPath)
{
    m_crumbs = crumbs;
    m_path = fullPath;
    if (!isEditing())
        rebuild();
}

void Breadcrumb::rebuild()
{
    for (auto *b : m_buttons)
        b->deleteLater();
    for (auto *s : m_seps)
        if (s)
            s->deleteLater();
    m_buttons.clear();
    m_seps.clear();

    // remove the trailing stretch from the previous build
    while (m_lay->count() > 0) {
        QLayoutItem *it = m_lay->takeAt(0);
        delete it;
    }
    m_lay->addWidget(m_overflow);

    for (int i = 0; i < m_crumbs.size(); ++i) {
        QWidget *sep = nullptr;
        if (i > 0) {
            auto *l = new QLabel(m_box);
            l->setPixmap(Theme::icon(QStringLiteral("chevron")).pixmap(QSize(14, 14), devicePixelRatioF()));
            l->setContentsMargins(1, 0, 1, 0);
            m_lay->addWidget(l);
            sep = l;
        }
        auto *b = new QToolButton(m_box);
        b->setText(m_crumbs[i].label);
        b->setIcon(m_crumbs[i].icon);
        b->setIconSize(QSize(16, 16));
        b->setToolButtonStyle(m_crumbs[i].icon.isNull() ? Qt::ToolButtonTextOnly : Qt::ToolButtonTextBesideIcon);
        b->setProperty("current", i == m_crumbs.size() - 1);
        b->setToolTip(m_crumbs[i].path);
        const QString p = m_crumbs[i].path;
        connect(b, &QToolButton::clicked, this, [this, p] { emit navigateRequested(p); });
        m_lay->addWidget(b);
        m_buttons << b;
        m_seps << sep;
    }
    m_lay->addStretch(1);
    relayout();
}

void Breadcrumb::relayout()
{
    if (m_buttons.isEmpty())
        return;
    const int avail = m_box->width() - 12;
    auto partWidth = [this](int i) {
        int w = m_buttons[i]->sizeHint().width();
        if (m_seps[i])
            w += m_seps[i]->sizeHint().width();
        return w;
    };
    int total = 0;
    for (int i = 0; i < m_buttons.size(); ++i)
        total += partWidth(i);

    if (total <= avail) {
        m_overflow->hide();
        for (int i = 0; i < m_buttons.size(); ++i) {
            m_buttons[i]->show();
            if (m_seps[i])
                m_seps[i]->show();
        }
        return;
    }

    // Keep the deepest segments; collapse the rest into "…"
    const int budget = avail - m_overflow->sizeHint().width();
    int used = 0;
    int first = m_buttons.size() - 1;
    for (int i = m_buttons.size() - 1; i >= 0; --i) {
        if (used + partWidth(i) > budget && i != m_buttons.size() - 1)
            break;
        used += partWidth(i);
        first = i;
    }
    m_overflow->setVisible(first > 0);
    for (int i = 0; i < m_buttons.size(); ++i) {
        const bool vis = i >= first;
        m_buttons[i]->setVisible(vis);
        if (m_seps[i])
            m_seps[i]->setVisible(vis && i > first);
    }
}

void Breadcrumb::startEditing(const QString &initial)
{
    m_box->hide();
    m_edit->show();
    m_edit->setText(initial.isEmpty() ? m_path : initial);
    m_edit->setFocus();
    if (initial.isEmpty())
        m_edit->selectAll();
}

bool Breadcrumb::isEditing() const { return m_edit->isVisible(); }

void Breadcrumb::finishEditing()
{
    if (!isEditing())
        return;
    m_edit->hide();
    m_box->show();
    rebuild();
}

void Breadcrumb::mousePressEvent(QMouseEvent *ev)
{
    if (ev->button() == Qt::LeftButton && !isEditing())
        startEditing();
    QFrame::mousePressEvent(ev);
}

void Breadcrumb::resizeEvent(QResizeEvent *ev)
{
    QFrame::resizeEvent(ev);
    relayout();
}

bool Breadcrumb::eventFilter(QObject *obj, QEvent *ev)
{
    if (obj == m_edit) {
        if (ev->type() == QEvent::KeyPress && static_cast<QKeyEvent *>(ev)->key() == Qt::Key_Escape) {
            finishEditing();
            return true;
        }
        if (ev->type() == QEvent::FocusOut)
            finishEditing();
    }
    return QFrame::eventFilter(obj, ev);
}
