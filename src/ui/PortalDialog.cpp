#include "ui/PortalDialog.h"

#ifdef MV_HAVE_DBUS
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QFile>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRandomGenerator>
#include <QRegularExpression>

#include <private/qguiapplication_p.h>
#include <qpa/qplatformintegration.h>
#include <qpa/qplatformtheme.h>
// The same class, renamed in Qt 6.9.
#if __has_include(<private/qdesktopunixservices_p.h>)
#include <private/qdesktopunixservices_p.h>
using UnixServices = QDesktopUnixServices;
#else
#include <private/qgenericunixservices_p.h>
using UnixServices = QGenericUnixServices;
#endif

namespace {

const QString kPortalService = QStringLiteral("org.freedesktop.portal.Desktop");
const QString kPortalPath = QStringLiteral("/org/freedesktop/portal/desktop");
const QString kFileChooser = QStringLiteral("org.freedesktop.portal.FileChooser");
const QString kRequest = QStringLiteral("org.freedesktop.portal.Request");

// As the portal takes a filter, a(sa(us)): its name, and its patterns, each
// after a 0 that says it is one (a 1 would be a MIME type).
using Pattern = std::pair<uint, QString>;
using Filter = std::pair<QString, QList<Pattern>>;

// *.[jJ][pP][gG] for *.jpg: portals tell upper case from lower, and Qt's
// dialogs do not. This is the form their documentation asks for.
QString anyCase(const QString &pattern)
{
    QString out;
    for (const QChar c : pattern) {
        if (c.toLower() == c.toUpper())
            out += c;
        else
            out += QLatin1Char('[') + c.toLower() + c.toUpper() + QLatin1Char(']');
    }
    return out;
}

// From "Pictures (*.jpg *.png)".
QList<Filter> portalFilters(const QStringList &filters)
{
    static const QRegularExpression form(QStringLiteral("^(.*)\\(([^()]*)\\)$"));
    QList<Filter> out;
    for (const QString &filter : filters) {
        const QRegularExpressionMatch m = form.match(filter);
        QList<Pattern> patterns;
        for (const QString &pattern : m.captured(2).split(QLatin1Char(' '), Qt::SkipEmptyParts))
            patterns.append({0, anyCase(pattern)});
        if (!patterns.isEmpty())
            out.append({m.captured(1).trimmed(), patterns});
    }
    return out;
}

} // namespace
#endif

void PortalDialog::open(const QString &title, bool folder, const QUrl &start, const QStringList &filters)
{
#ifdef MV_HAVE_DBUS
    if (m_busy)
        return;
    const QPlatformTheme *theme = QGuiApplicationPrivate::platformTheme();
    const bool qtHasOne = theme && theme->usePlatformNativeDialog(QPlatformTheme::FileDialog);
    if (!qtHasOne && QDBusConnection::sessionBus().isConnected()) {
        m_busy = true;
        // Folders came with version 3; an older portal would offer files.
        QDBusMessage call = QDBusMessage::createMethodCall(kPortalService, kPortalPath,
                                                           QStringLiteral("org.freedesktop.DBus.Properties"), QStringLiteral("Get"));
        call << kFileChooser << QStringLiteral("version");
        auto *reply = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(call, 3000), this);
        connect(reply, &QDBusPendingCallWatcher::finished, this, [this, reply, title, folder, start, filters] {
            reply->deleteLater();
            const QDBusPendingReply<QVariant> version = *reply;
            if (!version.isError() && version.value().toUInt() >= 3) {
                request(title, folder, start, filters);
            } else {
                finish();
                emit unavailable();
            }
        });
        return;
    }
#else
    Q_UNUSED(title)
    Q_UNUSED(folder)
    Q_UNUSED(start)
    Q_UNUSED(filters)
#endif
    emit unavailable();
}

#ifdef MV_HAVE_DBUS
void PortalDialog::request(const QString &title, bool folder, const QUrl &start, const QStringList &filters)
{
    qDBusRegisterMetaType<Pattern>();
    qDBusRegisterMetaType<QList<Pattern>>();
    qDBusRegisterMetaType<Filter>();
    qDBusRegisterMetaType<QList<Filter>>();

    QDBusConnection bus = QDBusConnection::sessionBus();
    const QString token = QStringLiteral("mvplayer%1").arg(QRandomGenerator::global()->generate());
    QVariantMap options{
        {QStringLiteral("handle_token"), token},
        {QStringLiteral("modal"), true},
        {QStringLiteral("directory"), folder},
    };
    if (start.isLocalFile()) // a path is bytes here, with a zero at the end
        options.insert(QStringLiteral("current_folder"), QFile::encodeName(start.toLocalFile()).append('\0'));
    if (const QList<Filter> list = portalFilters(filters); !list.isEmpty())
        options.insert(QStringLiteral("filters"), QVariant::fromValue(list));

    // The answer is a signal of an object whose path is known beforehand, so
    // that it is listened for before it can come.
    const QString path = QStringLiteral("%1/request/%2/%3")
                             .arg(kPortalPath, bus.baseService().mid(1).replace(QLatin1Char('.'), QLatin1Char('_')), token);
    m_request = path;
    bus.connect(kPortalService, path, kRequest, QStringLiteral("Response"), this, SLOT(onResponse(uint, QVariantMap)));

    QDBusMessage call = QDBusMessage::createMethodCall(kPortalService, kPortalPath, kFileChooser, QStringLiteral("OpenFile"));
    call << parentWindow() << title << options;
    auto *reply = new QDBusPendingCallWatcher(bus.asyncCall(call), this);
    connect(reply, &QDBusPendingCallWatcher::finished, this, [this, reply, path] {
        reply->deleteLater();
        if (m_request != path)
            return; // answered already
        if (reply->isError()) {
            finish();
            emit unavailable();
            return;
        }
        // The dialog is up. A portal that ends now, or that another takes
        // over from, never answers: the next open() must not wait for it.
        m_portalGone.setConnection(QDBusConnection::sessionBus());
        m_portalGone.setWatchMode(QDBusServiceWatcher::WatchForOwnerChange);
        m_portalGone.addWatchedService(kPortalService);
        connect(&m_portalGone, &QDBusServiceWatcher::serviceOwnerChanged, this, &PortalDialog::finish, Qt::UniqueConnection);
    });
}

void PortalDialog::onResponse(uint response, const QVariantMap &results)
{
    finish();
    // 0: chosen, 1: canceled, 2: ended in some other way, which is also what
    // closing the dialog's window comes to with some desktops.
    const QStringList uris = results.value(QStringLiteral("uris")).toStringList();
    if (response == 0 && !uris.isEmpty())
        emit chosen(QUrl(uris.constFirst())); // some portals leave spaces and such as they are
}

void PortalDialog::finish()
{
    if (!m_request.isEmpty())
        QDBusConnection::sessionBus().disconnect(kPortalService, m_request, kRequest, QStringLiteral("Response"), this,
                                                 SLOT(onResponse(uint, QVariantMap)));
    m_request.clear();
    m_portalGone.setWatchedServices({});
    m_busy = false;
}

// The window this belongs to, as the portal takes it: the dialog is placed
// over it and is modal to it. Empty where the platform has no such handle.
QString PortalDialog::parentWindow() const
{
    QWindow *window = nullptr;
    for (QObject *o = parent(); o && !window; o = o->parent()) {
        if (auto *item = qobject_cast<QQuickItem *>(o))
            window = item->window();
        else
            window = qobject_cast<QWindow *>(o);
    }
    auto *services = dynamic_cast<UnixServices *>(QGuiApplicationPrivate::platformIntegration()->services());
    return window && services ? services->portalWindowIdentifier(window) : QString();
}
#endif
