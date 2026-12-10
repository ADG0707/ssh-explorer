#pragma once

#include "Backend.h"

#include <QCoreApplication>
#include <QMetaObject>
#include <QThread>

// Runs f on the GUI thread and returns its result, blocking the calling worker.
template <class F>
auto onUiThread(F f) -> decltype(f())
{
    using R = decltype(f());
    if (QThread::currentThread() == qApp->thread())
        return f();
    R result{};
    QMetaObject::invokeMethod(qApp, [&] { result = f(); }, Qt::BlockingQueuedConnection);
    return result;
}

inline QString permString(const FileEntry &e)
{
    QString s;
    s += e.isLink ? 'l' : (e.isDir ? 'd' : '-');
    const char *rwx = "rwxrwxrwx";
    for (int i = 0; i < 9; ++i)
        s += (e.permissions & (0400u >> i)) ? QChar(rwx[i]) : QChar('-');
    return s;
}
