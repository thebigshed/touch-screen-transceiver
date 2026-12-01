#pragma once
// The radio's touch screen: what the Nextion shows and what each touch does. It drives the
// Radio (Radio.h) and draws on the display through Nextion (Nextion.h).
//
// Main screen (320x240):
//
//   +-------------------------------------------+
//   | 192.168.1.75             12:41 |  MENU    |   status: IP address, or a problem
//   +------+------+------+------+------+--------+
//   | DMR  | DSTR | YSF  | P25  | NXDN | M17    |   mode buttons
//   +------+------+------+------+------+--------+
//   | DSTR | REF001 C                       | v |   TX destination: tap for the list
//   +-------------------------------------------+
//   | M6OZE                          DSTR       |   the call on air, or the last one heard
//   | Ozzy                           0:07       |
//   | >CQCQCQ                                   |
//   +-------+-------+-------+-------------------+
//   |   -   |  80%  |   +   |       PTT         |   volume down, mute, up; PTT
//   +-------+-------+-------+-------------------+
//
// Mode buttons: tap = listen (RX) on / off; hold = make it the TX mode. Their colour:
//   grey      disabled (not connected in settings.json)
//   slate     enabled, not listening
//   green     listening
//   blue      active: a call is being heard in that mode
//   amber     the current TX mode
//   red       transmitting
// A bright green bar along the bottom of a button means it's listening, whatever its colour.
//
// The destination list ("dropdown") shows the TX mode's reflectors or talkgroups; < and > at
// the top change the TX mode, the right-hand column scrolls (tap the bar to jump), a tap on a
// row links to it. For D-Star and M17 the bottom row changes the module letter.
//
// PTT: hold to talk (or tap on, tap off with transmit.latch in settings.json). The headset's
// call button and an optional PTT button on GPIO 23 work too.
//
// The screen dims after a while without a touch or a call (Menu: brightness and dim time);
// the first touch on a dimmed screen only wakes it.
#include <QElapsedTimer>
#include <QHash>
#include <QList>
#include <QObject>
#include <QPair>
#include <QRect>
#include <QString>
#include <QTimer>

class Nextion;
class Radio;

class TouchPanel : public QObject {
    Q_OBJECT
public:
    TouchPanel(Radio &radio, Nextion &screen, QObject *parent = nullptr);

    void message(const QString &line1, const QString &line2, int ms);   // in the call panel
    void togglePtt();                // headset call button
    void hardwarePtt(bool down);     // PTT button on GPIO
    void setInfo(const QString &s) { info_ = s; }   // shown on the menu page (e.g. the AMBE chip)

signals:
    void shutdownRequested();

private:
    enum class Page { Main, List, Menu, Confirm, Off };
    enum Act {
        NoAct, ModeBtn, OpenList, OpenMenu, VolDown, VolUp, Mute, Ptt,
        ListPrevMode, ListNextMode, ListRow, ListPageUp, ListPageDown, ListTrack, ModDown, ModUp, Unlink, Close,
        BrightDown, BrightUp, DimTime, Shutdown, ConfirmYes, Back,
    };
    struct Target { QRect r; Act act; int arg; };

    // drawing
    void refresh();
    void redrawAll();
    void drawMain(qint64 now);
    void drawList();
    void drawMenu();
    void drawConfirm();
    void drawOff();
    void box(const QString &key, const QRect &r, const QString &text, int font, quint32 fg, quint32 bg,
             int align = 1, quint32 border = 0);
    void bar(const QString &key, const QRect &r, quint32 colour);
    void button(const QRect &r, Act act, int arg, const QString &text, int font, quint32 fg, quint32 bg,
                quint32 border = 0);
    bool isPressed(Act act, int arg) const { return pressing_ && pressedT_.act == act && pressedT_.arg == arg; }
    void arrow(const QString &key, const QRect &r, quint32 fg, quint32 bg, bool up);
    void setPage(Page p);

    // touches
    void touched(int x, int y, bool down);
    void act(const Target &t);
    void holdTimeout();
    void healStep();
    void repeatTimeout();
    void wake();

    // the destination list
    void openList(const QString &mode);
    void buildList();
    void choose(int index);
    void stepModule(int dir);
    void stepListMode(int dir);
    int rowsVisible() const { return 5; }

    // state helpers
    QString destination(const QString &mode) const;
    QString statusText(bool *problem);
    quint32 modeFill(int i, bool *listening) const;
    void startTx(const QString &why);
    void stopTx(const QString &why);
    void saveDisplaySettings();

    Radio &radio_;
    Nextion &screen_;
    Page page_ = Page::Main;
    QHash<QString, QString> drawn_;   // what each part of the screen shows now
    QList<Target> targets_;
    Target pressedT_{};               // what the touch in progress pressed
    bool pressing_ = false;
    int touchY_ = 0;
    bool pressConsumed_ = false;      // the touch acted already (hold, PTT), so its release does nothing
    QTimer hold_, repeat_;
    QTimer heal_;        // redraws the screen a piece at a time (healStep)
    int healNext_ = 0;

    // the destination list
    QString listMode_;
    QList<QPair<QString, QString>> list_;   // (target, label)
    int listTop_ = 0, listCurrent_ = -1;
    QString module_;

    QString msg_[2];
    qint64 msgUntil_ = 0;
    QString lastHeard_, lastHeardName_, lastHeardTime_, lastHeardMode_;
    QString ip_, info_;
    qint64 ipCheckedMs_ = 0;
    bool pageUnread_ = false;
    bool pttHeld_ = false;            // touch or GPIO PTT is holding TX on

    // backlight
    int brightness_ = 80, dimSecs_ = 60;
    qint64 lastActivity_ = 0;
    bool dimmed_ = false, swallow_ = false;
    bool wasBusy_ = false;
};
