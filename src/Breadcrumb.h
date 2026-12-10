#pragma once

#include <QFrame>
#include <QIcon>

class QHBoxLayout;
class QLineEdit;
class QToolButton;

struct Crumb {
    QString label;
    QString path;
    QIcon icon;
};

// Clickable path segments; click empty space or press Ctrl+L to type a path.
class Breadcrumb : public QFrame {
    Q_OBJECT
public:
    explicit Breadcrumb(QWidget *parent = nullptr);

    void setCrumbs(const QList<Crumb> &crumbs, const QString &fullPath);
    void startEditing(const QString &initial = {});
    bool isEditing() const;

signals:
    void navigateRequested(const QString &path);

protected:
    void mousePressEvent(QMouseEvent *ev) override;
    void resizeEvent(QResizeEvent *ev) override;
    bool eventFilter(QObject *obj, QEvent *ev) override;

private:
    void rebuild();
    void relayout();
    void finishEditing();

    QWidget *m_box;
    QHBoxLayout *m_lay;
    QLineEdit *m_edit;
    QToolButton *m_overflow;
    QList<QToolButton *> m_buttons;
    QList<QWidget *> m_seps; // m_seps[i] precedes m_buttons[i] (null for i == 0)
    QList<Crumb> m_crumbs;
    QString m_path;
};
