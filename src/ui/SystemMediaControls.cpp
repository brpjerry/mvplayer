#include "ui/SystemMediaControls.h"
#include "ui/MediaSession.h"

#include <QElapsedTimer>
#include <QFile>
#include <QMutex>
#include <QPlatformSurfaceEvent>
#include <QUrl>
#include <QWindow>

#include <qt_windows.h>

#include <roapi.h>
#include <shcore.h>
#include <shlwapi.h>
#include <systemmediatransportcontrolsinterop.h>
#include <windows.media.h>
#include <windows.storage.streams.h>
#include <winstring.h>
#include <wrl/client.h>

#include <atomic>
#include <cmath>
#include <functional>

using Microsoft::WRL::ComPtr;
using namespace ABI::Windows::Media;
using namespace ABI::Windows::Storage::Streams;
using ABI::Windows::Foundation::ITypedEventHandler;
using ABI::Windows::Foundation::TimeSpan;

namespace {

// A string for one call: Windows copies what it keeps.
class Text
{
public:
    explicit Text(const QString &s)
        : m_s(s)
    {
        ::WindowsCreateStringReference(reinterpret_cast<const wchar_t *>(m_s.utf16()), UINT32(m_s.size()), &m_header, &m_handle);
    }
    Q_DISABLE_COPY_MOVE(Text)
    operator HSTRING() const { return m_handle; }

private:
    QString m_s;
    HSTRING_HEADER m_header = {};
    HSTRING m_handle = nullptr;
};

TimeSpan timeSpan(double seconds)
{
    return {std::llround(seconds * 1e7)}; // in units of 100 ns
}

// Calls a function on an event of the controls. Windows does so on a thread
// of its own.
template <typename Args, typename ArgsInterface>
class Handler final : public ITypedEventHandler<SystemMediaTransportControls *, Args *>
{
    using Interface = ITypedEventHandler<SystemMediaTransportControls *, Args *>;

public:
    explicit Handler(std::function<void(ArgsInterface *)> call)
        : m_call(std::move(call))
    {
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void **out) override
    {
        // (IAgileObject: it may be called from any thread.)
        if (id != __uuidof(Interface) && id != __uuidof(IUnknown) && id != __uuidof(IAgileObject)) {
            *out = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        *out = static_cast<Interface *>(this);
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_refs; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG left = --m_refs;
        if (left == 0)
            delete this;
        return left;
    }
    HRESULT STDMETHODCALLTYPE Invoke(ISystemMediaTransportControls *, ArgsInterface *args) override
    {
        m_call(args);
        return S_OK;
    }

private:
    std::atomic<ULONG> m_refs = 0;
    std::function<void(ArgsInterface *)> m_call;
};

// The session the events are for, until the controls are gone: one that is
// on its way then has nobody left to tell.
struct Listener {
    QMutex lock;
    MediaSession *session = nullptr;

    void tell(const std::function<void(MediaSession *)> &what)
    {
        const QMutexLocker locked(&lock);
        if (session)
            QMetaObject::invokeMethod(session, [session = session, what] { what(session); }, Qt::QueuedConnection);
    }
};

} // namespace

struct SystemMediaControls::Controls {
    ComPtr<ISystemMediaTransportControls> smtc;
    ComPtr<ISystemMediaTransportControls2> timeline; // the same, for the position
    ComPtr<ISystemMediaTransportControlsDisplayUpdater> display;
    EventRegistrationToken pressed = {}, sought = {};
    std::shared_ptr<Listener> listener = std::make_shared<Listener>();

    // The position told last, and when: it moves on by itself while playing.
    double position = -1;
    bool playing = false;
    QElapsedTimer since;

    ~Controls()
    {
        {
            const QMutexLocker locked(&listener->lock);
            listener->session = nullptr;
        }
        smtc->put_IsEnabled(false);
        smtc->remove_ButtonPressed(pressed);
        timeline->remove_PlaybackPositionChangeRequested(sought);
    }
};

SystemMediaControls::SystemMediaControls(MediaSession *session, QWindow *window)
    : QObject(window)
    , m_session(session)
    , m_window(window)
{
    window->installEventFilter(this);
    connect(session, &MediaSession::trackChanged, this, &SystemMediaControls::showTrack);
    connect(session, &MediaSession::playingChanged, this, &SystemMediaControls::showState);
    connect(session, &MediaSession::canStepChanged, this, &SystemMediaControls::showState);
    connect(session, &MediaSession::positionChanged, this, &SystemMediaControls::showPosition);
    connect(session, &MediaSession::durationChanged, this, [this] {
        if (m_controls)
            m_controls->position = -1; // (told again at once: the length goes with it)
        showPosition();
    });
    if (window->handle())
        open();
}

SystemMediaControls::~SystemMediaControls() = default;

// The controls belong to the window's handle, and go and come with it.
bool SystemMediaControls::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_window && event->type() == QEvent::PlatformSurface) {
        if (static_cast<QPlatformSurfaceEvent *>(event)->surfaceEventType() == QPlatformSurfaceEvent::SurfaceCreated)
            open();
        else
            m_controls.reset();
    }
    return QObject::eventFilter(watched, event);
}

void SystemMediaControls::open()
{
    m_controls.reset();
    ComPtr<ISystemMediaTransportControlsInterop> interop;
    ComPtr<ISystemMediaTransportControls> smtc;
    ComPtr<ISystemMediaTransportControls2> timeline;
    ComPtr<ISystemMediaTransportControlsDisplayUpdater> display;
    HRESULT r = ::RoGetActivationFactory(Text(QStringLiteral("Windows.Media.SystemMediaTransportControls")), IID_PPV_ARGS(&interop));
    if (SUCCEEDED(r))
        r = interop->GetForWindow(reinterpret_cast<HWND>(m_window->winId()), IID_PPV_ARGS(&smtc));
    if (SUCCEEDED(r))
        r = smtc.As(&timeline);
    if (SUCCEEDED(r))
        r = smtc->get_DisplayUpdater(&display);
    if (FAILED(r)) {
        qWarning("media controls: not available (0x%08lx)", static_cast<unsigned long>(r));
        return;
    }
    auto c = std::make_unique<Controls>();
    c->smtc = smtc;
    c->timeline = timeline;
    c->display = display;
    c->listener->session = m_session;

    using Pressed = Handler<SystemMediaTransportControlsButtonPressedEventArgs, ISystemMediaTransportControlsButtonPressedEventArgs>;
    const ComPtr<Pressed> onPressed(new Pressed([listener = c->listener](ISystemMediaTransportControlsButtonPressedEventArgs *args) {
        SystemMediaTransportControlsButton button = {};
        if (FAILED(args->get_Button(&button)))
            return;
        listener->tell([button](MediaSession *session) {
            if (!session->hasTrack())
                return;
            switch (button) {
            case SystemMediaTransportControlsButton_Play:
                emit session->playRequested();
                break;
            case SystemMediaTransportControlsButton_Pause:
                emit session->pauseRequested();
                break;
            case SystemMediaTransportControlsButton_Stop:
                emit session->stopRequested();
                break;
            case SystemMediaTransportControlsButton_Next:
                if (session->canStep())
                    emit session->nextRequested();
                break;
            case SystemMediaTransportControlsButton_Previous:
                emit session->previousRequested();
                break;
            default:
                break;
            }
        });
    }));
    smtc->add_ButtonPressed(onPressed.Get(), &c->pressed);
    using Sought = Handler<PlaybackPositionChangeRequestedEventArgs, IPlaybackPositionChangeRequestedEventArgs>;
    const ComPtr<Sought> onSought(new Sought([listener = c->listener](IPlaybackPositionChangeRequestedEventArgs *args) {
        TimeSpan to = {};
        if (FAILED(args->get_RequestedPlaybackPosition(&to)))
            return;
        listener->tell([to](MediaSession *session) {
            if (session->hasTrack())
                emit session->seekRequested(qMax(0.0, double(to.Duration) / 1e7));
        });
    }));
    timeline->add_PlaybackPositionChangeRequested(onSought.Get(), &c->sought);
    m_controls = std::move(c);
    showTrack();
}

void SystemMediaControls::showTrack()
{
    if (!m_controls)
        return;
    // Without a video the app is not among the players.
    m_controls->smtc->put_IsEnabled(m_session->hasTrack());
    m_controls->position = -1;
    if (!m_session->hasTrack())
        return;
    const QVariantMap track = m_session->track();
    const auto &display = m_controls->display;
    display->ClearAll();
    display->put_Type(MediaPlaybackType_Music); // (the kind that has an artist)
    ComPtr<IMusicDisplayProperties> music;
    if (SUCCEEDED(display->get_MusicProperties(&music))) {
        music->put_Title(Text(track.value(QStringLiteral("title")).toString()));
        music->put_Artist(Text(track.value(QStringLiteral("artist")).toString()));
        music->put_AlbumArtist(Text(track.value(QStringLiteral("albumArtist")).toString()));
    }
    // The picture as a copy in memory: the file can be replaced or deleted
    // while the video plays.
    QFile cover(track.value(QStringLiteral("thumb")).toUrl().toLocalFile());
    if (!cover.fileName().isEmpty() && cover.open(QIODevice::ReadOnly)) {
        const QByteArray bytes = cover.readAll();
        ComPtr<IStream> stream;
        stream.Attach(::SHCreateMemStream(reinterpret_cast<const BYTE *>(bytes.constData()), UINT(bytes.size())));
        ComPtr<IRandomAccessStream> source;
        ComPtr<IRandomAccessStreamReferenceStatics> references;
        ComPtr<IRandomAccessStreamReference> picture;
        if (stream && SUCCEEDED(::CreateRandomAccessStreamOverStream(stream.Get(), BSOS_DEFAULT, IID_PPV_ARGS(&source)))
            && SUCCEEDED(::RoGetActivationFactory(Text(QStringLiteral("Windows.Storage.Streams.RandomAccessStreamReference")), IID_PPV_ARGS(&references)))
            && SUCCEEDED(references->CreateFromStream(source.Get(), &picture)))
            display->put_Thumbnail(picture.Get());
    }
    display->Update();
    showState();
}

void SystemMediaControls::showState()
{
    if (!m_controls || !m_session->hasTrack())
        return;
    const auto &smtc = m_controls->smtc;
    smtc->put_IsPlayEnabled(true);
    smtc->put_IsPauseEnabled(true);
    smtc->put_IsStopEnabled(true);
    smtc->put_IsNextEnabled(m_session->canStep());
    smtc->put_IsPreviousEnabled(true); // (as in the player's own bar: at the least it starts over)
    smtc->put_PlaybackStatus(m_session->playing() ? MediaPlaybackStatus_Playing : MediaPlaybackStatus_Paused);
    showPosition();
}

// Told every few seconds, as Windows asks for, and at once where it is not
// where playback would have brought it (a seek, a pause, another video).
void SystemMediaControls::showPosition()
{
    if (!m_controls || !m_session->hasTrack())
        return;
    Controls &c = *m_controls;
    const double now = m_session->position();
    if (c.position >= 0 && c.playing == m_session->playing()) {
        const double elapsed = c.since.elapsed() / 1000.0;
        if (c.playing ? elapsed < 5 && std::abs(now - c.position - elapsed) < 1 : now == c.position)
            return;
    }
    ComPtr<IInspectable> made;
    ComPtr<ISystemMediaTransportControlsTimelineProperties> line;
    if (FAILED(::RoActivateInstance(Text(QStringLiteral("Windows.Media.SystemMediaTransportControlsTimelineProperties")), &made)) || FAILED(made.As(&line)))
        return;
    const double length = qMax(m_session->length(), now);
    line->put_StartTime(timeSpan(0));
    line->put_MinSeekTime(timeSpan(0));
    line->put_Position(timeSpan(now));
    line->put_MaxSeekTime(timeSpan(length));
    line->put_EndTime(timeSpan(length));
    c.timeline->UpdateTimelineProperties(line.Get());
    c.position = now;
    c.playing = m_session->playing();
    c.since.start();
}
