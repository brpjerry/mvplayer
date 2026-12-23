#pragma once

#include <QObject>
#include <QStringList>
#include <QUrl>

#ifdef MV_HAVE_DBUS
#include <QDBusServiceWatcher>
#include <QVariantMap>
#endif

// The desktop's own dialog for choosing a folder or a file, on Linux: asked
// for over D-Bus, from the file chooser portal. Qt does that itself only
// where its platform theme says so. With no theme for the desktop (a plain
// Wayland compositor), or one that does not load (qt6ct built for another
// version of Qt), it shows a plain dialog of its own, in which a typed path
// cannot be opened. The app's theme is left alone: the portal's would replace
// what the user chose, fonts and all, and it has nothing to show when the
// portal turns the request down. Used by qml/PathDialog.qml.
class PortalDialog : public QObject
{
    Q_OBJECT

public:
    using QObject::QObject;

    // Asks for one folder, or for one file that matches one of `filters`
    // ("Pictures (*.jpg *.png)"), beginning in `start`. chosen() follows, or
    // nothing when the dialog is canceled, or unavailable() when Qt's dialog
    // is the one to show: there is no portal, it cannot do this, or Qt's is
    // the desktop's own. While the dialog is up a second call does nothing.
    Q_INVOKABLE void open(const QString &title, bool folder, const QUrl &start, const QStringList &filters);

signals:
    void chosen(const QUrl &url);
    void unavailable();

#ifdef MV_HAVE_DBUS
private slots:
    void onResponse(uint response, const QVariantMap &results);

private:
    void request(const QString &title, bool folder, const QUrl &start, const QStringList &filters);
    void finish();
    QString parentWindow() const;

    bool m_busy = false;
    QString m_request; // the request's D-Bus object, while there is one
    QDBusServiceWatcher m_portalGone;
#endif
};
