#include "Settings.h"

#include <QSettings>

AppSettings &AppSettings::get()
{
    static AppSettings s;
    return s;
}

void AppSettings::load()
{
    QSettings q;
    const AppSettings d;
    theme = q.value("theme", d.theme).toString();
    accent = q.value("accent", d.accent).toString();
    opacity = qBound(40, q.value("opacity", d.opacity).toInt(), 100);
    iconSize = qBound(32, q.value("iconSize", d.iconSize).toInt(), 160);
    thumbnails = q.value("thumbnails", d.thumbnails).toBool();
    viewMode = q.value("viewMode", d.viewMode).toInt();
    showHidden = q.value("showHidden", d.showHidden).toBool();
    singleClick = q.value("singleClick", d.singleClick).toBool();
    confirmTrash = q.value("confirmTrash", d.confirmTrash).toBool();
    restoreLast = q.value("restoreLast", d.restoreLast).toBool();
    lastPath = q.value("lastPath").toString();
    terminal = q.value("terminal").toString();
    fastTransfers = q.value("fastTransfers", d.fastTransfers).toBool();
    showKnownHosts = q.value("showKnownHosts", d.showKnownHosts).toBool();
    showUnmounted = q.value("showUnmounted", d.showUnmounted).toBool();
    showRecent = q.value("showRecent", d.showRecent).toBool();
    ntfsMode = q.value("ntfsMode", d.ntfsMode).toInt();
    pins.clear();
    const int n = q.beginReadArray("pins");
    for (int i = 0; i < n; ++i) {
        q.setArrayIndex(i);
        Pin p;
        p.label = q.value("label").toString();
        p.kind = q.value("kind").toString();
        p.path = q.value("path").toString();
        p.target = q.value("target").toString();
        p.user = q.value("user").toString();
        p.port = q.value("port").toInt();
        p.isDir = q.value("isDir", true).toBool();
        if (!p.kind.isEmpty() && !p.path.isEmpty())
            pins << p;
    }
    q.endArray();
}

void AppSettings::save() const
{
    QSettings q;
    q.setValue("theme", theme);
    q.setValue("accent", accent);
    q.setValue("opacity", opacity);
    q.setValue("iconSize", iconSize);
    q.setValue("thumbnails", thumbnails);
    q.setValue("viewMode", viewMode);
    q.setValue("showHidden", showHidden);
    q.setValue("singleClick", singleClick);
    q.setValue("confirmTrash", confirmTrash);
    q.setValue("restoreLast", restoreLast);
    q.setValue("lastPath", lastPath);
    q.setValue("terminal", terminal);
    q.setValue("fastTransfers", fastTransfers);
    q.setValue("showKnownHosts", showKnownHosts);
    q.setValue("showUnmounted", showUnmounted);
    q.setValue("showRecent", showRecent);
    q.setValue("ntfsMode", ntfsMode);
    q.remove("pins");
    q.beginWriteArray("pins", pins.size());
    for (int i = 0; i < pins.size(); ++i) {
        q.setArrayIndex(i);
        const Pin &p = pins[i];
        q.setValue("label", p.label);
        q.setValue("kind", p.kind);
        q.setValue("path", p.path);
        q.setValue("target", p.target);
        q.setValue("user", p.user);
        q.setValue("port", p.port);
        q.setValue("isDir", p.isDir);
    }
    q.endArray();
}

SettingsBus *SettingsBus::instance()
{
    static SettingsBus bus;
    return &bus;
}
