#pragma once

#include <QObject>

#include <memory>

class MediaSession;
class QWindow;

// Windows: the playing video in the system's media controls (the media
// flyout and the lock screen), and the media keys while another window has
// the focus, reading from and asking through a MediaSession. It is there
// while a video is loaded, as the app is on MPRIS, so that the keys reach
// other players when it is idle. The interface is the one Windows calls
// System Media Transport Controls. Made a child of the window, whose handle
// it is tied to.
class SystemMediaControls : public QObject
{
public:
    SystemMediaControls(MediaSession *session, QWindow *window);
    ~SystemMediaControls() override;

    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    struct Controls;

    void open();
    void showTrack();
    void showState();
    void showPosition();

    MediaSession *m_session;
    QWindow *m_window;
    std::unique_ptr<Controls> m_controls; // null: no window yet, or this Windows has none
};
