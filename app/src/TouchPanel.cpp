#include "TouchPanel.h"
#include "Nextion.h"
#include "Radio.h"

#include <QDateTime>
#include <QNetworkInterface>
#include <QSettings>
#include <QTime>
#include <algorithm>
#include <cstdio>

namespace {
// Colours (0xRRGGBB; the display shows them as RGB565)
constexpr quint32 kBg = 0x000000;
constexpr quint32 kBar = 0x10202f;        // status bar, titles
constexpr quint32 kField = 0x182633;      // destination field
constexpr quint32 kWhite = 0xffffff;
constexpr quint32 kGrey = 0x98a4b0;       // secondary text
constexpr quint32 kWarn = 0xffb000;       // problems, current link
constexpr quint32 kDisabled = 0x262626, kDisabledText = 0x707070;
constexpr quint32 kEnabled = kDisabled;  // enabled, not listening: grey like disabled (white text),
                                          // so it isn't taken for a call being heard (blue)
constexpr quint32 kListen = 0x1b7f34;     // listening
constexpr quint32 kActive = 0x1565c0;     // a call is being heard
constexpr quint32 kTxMode = 0xd07000;     // the TX mode
constexpr quint32 kTx = 0xe01010;         // transmitting
constexpr quint32 kStrip = 0x60ff60;      // "listening" bar
constexpr quint32 kButton = 0x34495e;     // ordinary buttons
constexpr quint32 kPttIdle = 0x8a1414;
constexpr quint32 kPressed = 0xd8d8d8, kPressedText = 0x000000;

constexpr qint64 kModeHoldMs = 700;       // mode button held this long: TX mode
constexpr int kDimPercent = 8;
const QList<int> kDimChoices = {30, 60, 300, 0};   // seconds; 0 = never

qint64 nowMs() { return QDateTime::currentMSecsSinceEpoch(); }

QString shortMode(const QString &m) { return m == "D-Star" ? QString("DSTR") : m; }

QString clock(qint64 ms)   // "12s", "3:05"
{
    const qint64 s = ms / 1000;
    return s < 60 ? QString("%1s").arg(s) : QString("%1:%2").arg(s / 60).arg(s % 60, 2, 10, QChar('0'));
}

bool hasModule(const QString &mode) { return mode == "D-Star" || mode == "M17"; }

QString dimText(int secs)
{
    return secs == 0 ? QString("Never") : secs < 60 ? QString("%1 s").arg(secs) : QString("%1 min").arg(secs / 60);
}

// Layout of the main screen
const QRect kStatus(0, 0, 206, 28), kClock(206, 0, 52, 28), kMenuBtn(260, 0, 60, 28);
QRect modeRect(int i) { return {1 + i * 53, 31, 52, 44}; }
const QRect kDestTag(0, 78, 60, 38), kDest(62, 78, 214, 38), kDestArrow(278, 78, 42, 38), kDestRow(0, 78, 320, 38);
const QRect kLine1(0, 119, 228, 32), kLine1R(228, 119, 92, 32);
const QRect kLine2(0, 151, 228, 16), kLine2R(228, 151, 92, 16);
const QRect kLine3(0, 167, 320, 16);
const QRect kVolDown(0, 186, 60, 54), kVol(62, 186, 72, 54), kVolUp(136, 186, 60, 54), kPtt(199, 186, 121, 54);

// The destination list
const QRect kListPrev(0, 0, 48, 36), kListTitle(50, 0, 220, 36), kListNext(272, 0, 48, 36);
QRect rowRect(int i) { return {0, 40 + i * 32, 270, 31}; }
const QRect kPgUp(274, 40, 46, 44), kTrack(274, 86, 46, 66), kPgDn(274, 154, 46, 44);
const QRect kModDown(0, 204, 56, 36), kModLabel(58, 204, 90, 36), kModUp(150, 204, 56, 36);
const QRect kUnlink(0, 204, 140, 36), kClose(210, 204, 110, 36);
}

TouchPanel::TouchPanel(Radio &radio, Nextion &screen, QObject *parent)
    : QObject(parent), radio_(radio), screen_(screen)
{
    QSettings s("digital-transceiver", "touch-screen");   // ~/.config/digital-transceiver/touch-screen.conf
    brightness_ = std::clamp(s.value("brightness", 80).toInt(), 10, 100);
    dimSecs_ = s.value("dimSeconds", 60).toInt();
    if (!kDimChoices.contains(dimSecs_)) dimSecs_ = 60;
    lastActivity_ = nowMs();

    hold_.setSingleShot(true);
    connect(&hold_, &QTimer::timeout, this, &TouchPanel::holdTimeout);
    connect(&repeat_, &QTimer::timeout, this, &TouchPanel::repeatTimeout);
    connect(&heal_, &QTimer::timeout, this, &TouchPanel::healStep);
    heal_.start(1000);

    connect(&radio_, &Radio::ticked, this, &TouchPanel::refresh);
    connect(&radio_, &Radio::txRefused, this, [this](const QString &why) { message("Cannot transmit", why, 3000); });
    connect(&radio_, &Radio::page, this, [this](uint32_t ric, const QString &text) {
        pageUnread_ = true;
        message(QString("Page %1").arg(ric), text, 15000);
    });
    connect(&screen_, &Nextion::touched, this, &TouchPanel::touched);
    connect(&screen_, &Nextion::restarted, this, [this] {
        screen_.brightness(dimmed_ ? kDimPercent : brightness_);
        redrawAll();
    });

    screen_.brightness(brightness_);
    message("Tap a mode: RX on/off", "Hold a mode: make it TX", 6000);
    redrawAll();
}

void TouchPanel::saveDisplaySettings()
{
    QSettings s("digital-transceiver", "touch-screen");
    s.setValue("brightness", brightness_);
    s.setValue("dimSeconds", dimSecs_);
}

void TouchPanel::message(const QString &line1, const QString &line2, int ms)
{
    msg_[0] = line1;
    msg_[1] = line2;
    msgUntil_ = nowMs() + ms;
    wake();
    if (page_ == Page::Off) setPage(Page::Main);   // shutting down failed
    else refresh();
}

QString TouchPanel::destination(const QString &mode) const
{
    if (mode == "DMR" && radio_.linked("DMR")) {
        const auto &t = radio_.settings().transmit;
        return QString("%1 %2").arg(t.dmrPrivate ? "Pvt" : "TG").arg(t.dmrTalkgroup);
    }
    const QString e = radio_.endpoint(mode);
    return e.isEmpty() && !mode.isEmpty() ? QString("not linked") : e;
}

// ---------------------------------------------------------------- PTT
void TouchPanel::startTx(const QString &why)
{
    pageUnread_ = false;
    wake();
    radio_.logEvent("INFO", "PTT on: " + why);
    radio_.startTx();
}

void TouchPanel::stopTx(const QString &why)
{
    if (radio_.txActive()) radio_.logEvent("INFO", "PTT off: " + why);
    radio_.stopTx();
}

void TouchPanel::togglePtt()
{
    if (page_ == Page::Off) return;
    if (radio_.txActive()) stopTx("headset call button");
    else startTx("headset call button");
}

void TouchPanel::hardwarePtt(bool down)
{
    if (page_ == Page::Off) return;
    pttHeld_ = down;
    if (down) startTx("PTT button");
    else stopTx("PTT button released");
}

// ---------------------------------------------------------------- touches
void TouchPanel::wake()
{
    lastActivity_ = nowMs();
    if (!dimmed_) return;
    dimmed_ = false;
    screen_.brightness(brightness_);
}

void TouchPanel::touched(int x, int y, bool down)
{
    // DTRX_TOUCH_LOG=1: every touch on stderr (/var/log/dtrx.log), with the target it hit
    static const bool logTouches = qEnvironmentVariableIntValue("DTRX_TOUCH_LOG") != 0;
    if (logTouches) {
        int act = -1;
        for (const Target &t : targets_)
            if (t.r.contains(x, y)) { act = t.act; break; }
        std::fprintf(stderr, "touch %s x=%d y=%d page=%d act=%d targets=%d dimmed=%d swallow=%d pressing=%d\n",
                     down ? "down" : "up", x, y, int(page_), act, int(targets_.size()), int(dimmed_),
                     int(swallow_), int(pressing_));
        std::fflush(stderr);
    }
    if (page_ == Page::Off) return;
    if (down) {
        if (dimmed_) {   // the first touch only wakes the screen
            wake();
            swallow_ = true;
            return;
        }
        wake();
        pageUnread_ = false;
        pressing_ = false;
        for (const Target &t : targets_)
            if (t.r.contains(x, y)) { pressedT_ = t; pressing_ = true; break; }
        if (!pressing_) return;
        touchY_ = y;
        pressConsumed_ = false;
        switch (pressedT_.act) {
        case ModeBtn:
            hold_.start(int(kModeHoldMs));
            break;
        case Ptt:
            pressConsumed_ = true;
            if (radio_.settings().transmit.latch) {
                if (radio_.txActive()) stopTx("PTT tapped"); else startTx("PTT tapped");
            } else {
                pttHeld_ = true;
                startTx("PTT touched");
            }
            break;
        case VolDown: case VolUp: case ListPageUp: case ListPageDown: case ModDown: case ModUp:
        case BrightDown: case BrightUp:
            pressConsumed_ = true;   // act now, then repeat while held
            act(pressedT_);
            repeat_.start(450);
            break;
        case ListTrack:
            pressConsumed_ = true;
            act(pressedT_);
            break;
        default:   // the rest act when let go over them
            break;
        }
        refresh();
        return;
    }
    if (swallow_) { swallow_ = false; return; }
    hold_.stop();
    repeat_.stop();
    if (!pressing_) return;
    const Target t = pressedT_;
    pressing_ = false;
    if (t.act == Ptt && pttHeld_ && !radio_.settings().transmit.latch) {
        pttHeld_ = false;
        stopTx("PTT let go");
    } else if (!pressConsumed_ && t.r.adjusted(-12, -12, 12, 12).contains(x, y)) {
        act(t);
    }
    refresh();
}

namespace {
// The screen area in a drawn_ signature ("x,y,w,h|...", after "bar " or "arrow ")
QRect sigRect(const QString &sig)
{
    QString s = sig.section('|', 0, 0);
    s = s.section(' ', -1);
    const QStringList n = s.split(',');
    if (n.size() != 4) return {};
    return QRect(n[0].toInt(), n[1].toInt(), n[2].toInt(), n[3].toInt());
}
}

// Once a second: forget one drawn part, and the parts overlapping it, so the next refresh draws
// them again. A command garbled on the way to the display (a bit lost on the software serial
// port) is accepted as something else and would otherwise stay on screen until that part
// changes; this way any damage is repaired within a minute or so.
void TouchPanel::healStep()
{
    if (page_ == Page::Off || pressing_ || dimmed_ || drawn_.isEmpty()) return;
    QStringList keys = drawn_.keys();
    keys.sort();
    if (healNext_ >= keys.size()) healNext_ = 0;
    const QRect r = sigRect(drawn_.value(keys[healNext_++]));
    if (r.isEmpty()) return;
    for (auto it = drawn_.begin(); it != drawn_.end();) {
        if (sigRect(it.value()).intersects(r)) it = drawn_.erase(it);
        else ++it;
    }
    refresh();
}

void TouchPanel::holdTimeout()
{
    if (!pressing_ || pressedT_.act != ModeBtn) return;
    pressConsumed_ = true;
    const QString mode = Radio::kModes[pressedT_.arg];
    if (!radio_.modeEnabled(mode)) message(shortMode(mode), "not enabled in settings.json", 2500);
    else if (radio_.txActive()) message("Transmitting", "let go of PTT first", 2000);
    else {
        radio_.setTxMode(mode);
        radio_.setRx(mode, true);   // transmitting needs the channel monitored
        message("TX " + shortMode(mode), destination(mode), 2000);
    }
    pressing_ = false;   // shows the new colour while still held
    refresh();
}

void TouchPanel::repeatTimeout()
{
    if (!pressing_) { repeat_.stop(); return; }
    repeat_.setInterval(120);
    act(pressedT_);
    refresh();
}

void TouchPanel::act(const Target &t)
{
    switch (t.act) {
    case ModeBtn: {
        const QString mode = Radio::kModes[t.arg];
        if (!radio_.modeEnabled(mode)) { message(shortMode(mode), "not enabled in settings.json", 2500); break; }
        const bool on = !radio_.rxOn(mode);
        radio_.setRx(mode, on);
        message("RX " + shortMode(mode), on ? "listening" : "off", 1500);
        break;
    }
    case OpenList:
        if (radio_.txMode().isEmpty()) message("No TX mode", "check the settings", 2500);
        else if (radio_.txActive()) message("Transmitting", "let go of PTT first", 2000);
        else openList(radio_.txMode());
        break;
    case OpenMenu: setPage(Page::Menu); break;
    case VolDown: radio_.setVolume(radio_.volume() - 5); break;
    case VolUp: radio_.setVolume(radio_.volume() + 5); break;
    case Mute: radio_.setMuted(!radio_.muted()); break;
    case ListPrevMode: stepListMode(-1); break;
    case ListNextMode: stepListMode(1); break;
    case ListRow: choose(t.arg); break;
    case ListPageUp: listTop_ = std::max(0, listTop_ - rowsVisible()); break;
    case ListPageDown:
        listTop_ = std::max(0, std::min(listTop_ + rowsVisible(), int(list_.size()) - rowsVisible()));
        break;
    case ListTrack: {
        const int span = std::max(0, int(list_.size()) - rowsVisible());
        const double f = std::clamp(double(touchY_ - kTrack.y()) / std::max(1, kTrack.height() - 1), 0.0, 1.0);
        listTop_ = int(f * span + 0.5);
        break;
    }
    case ModDown: stepModule(-1); break;
    case ModUp: stepModule(1); break;
    case Unlink:
        radio_.link(listMode_, QString());
        message("Unlinking", shortMode(listMode_), 2000);
        setPage(Page::Main);
        break;
    case Close: case Back: setPage(Page::Main); break;
    case BrightDown: case BrightUp:
        brightness_ = std::clamp(brightness_ + (t.act == BrightUp ? 10 : -10), 10, 100);
        screen_.brightness(brightness_);
        saveDisplaySettings();
        break;
    case DimTime:
        dimSecs_ = kDimChoices[(kDimChoices.indexOf(dimSecs_) + 1) % kDimChoices.size()];
        saveDisplaySettings();
        break;
    case Shutdown: setPage(Page::Confirm); break;
    case ConfirmYes:
        setPage(Page::Off);
        radio_.logEvent("INFO", "Shutdown: from the touch screen");
        emit shutdownRequested();
        break;
    default: break;
    }
}

// ---------------------------------------------------------------- the destination list
void TouchPanel::openList(const QString &mode)
{
    listMode_ = mode;
    module_.clear();
    if (hasModule(mode)) {
        module_ = radio_.currentLink(mode).section(' ', 1, 1).left(1).toUpper();
        if (module_.isEmpty()) module_ = radio_.settings().network.dstarModule.left(1).toUpper();
        if (module_.isEmpty()) module_ = "A";
    }
    buildList();
    listTop_ = std::max(0, std::min(listCurrent_ - 2, int(list_.size()) - rowsVisible()));
    setPage(Page::List);
}

// The mode's destinations, with listCurrent_ at the one in use (-1 if it isn't listed)
void TouchPanel::buildList()
{
    list_.clear();
    listCurrent_ = -1;
    const QString mode = listMode_;
    if (mode == "DMR") {   // talkgroups from settings.json; target "<id>" or "P<id>" (private)
        const Settings &s = radio_.settings();
        const uint32_t parrot = s.testCall.dmrEchoId;
        for (const QString &e : s.transmit.dmrTalkgroups) {
            bool ok = false;
            const uint32_t id = e.section(' ', 0, 0).toUInt(&ok);
            if (!ok || !id) continue;
            const QString name = e.section(' ', 1).trimmed();
            if (id == parrot) list_.append({QString("P%1").arg(id), name.isEmpty() ? QString("Parrot") : name});
            else list_.append({QString::number(id), QString("TG %1 %2").arg(id).arg(name).trimmed()});
        }
        const QString cur = (s.transmit.dmrPrivate ? "P" : "") + QString::number(s.transmit.dmrTalkgroup);
        auto it = std::find_if(list_.begin(), list_.end(), [&cur](const auto &e) { return e.first == cur; });
        if (it == list_.end()) {
            list_.prepend({cur, QString("%1 %2").arg(s.transmit.dmrPrivate ? "Private" : "TG").arg(s.transmit.dmrTalkgroup)});
            listCurrent_ = 0;
        } else {
            listCurrent_ = int(it - list_.begin());
        }
        return;
    }
    const QString current = radio_.currentLink(mode);
    for (const HostEntry &e : radio_.hostList(mode)) {
        const QString target = module_.isEmpty() ? e.id : e.id + " " + module_;
        const QString label = mode == "YSF" ? e.name.section("  ", 0, 0)
                              : mode == "P25" || mode == "NXDN" ? QString("TG %1 %2").arg(e.id, e.name) : target;
        if (!current.isEmpty() &&
            (current.compare(target, Qt::CaseInsensitive) == 0 ||
             (module_.isEmpty() && current.startsWith(e.id, Qt::CaseInsensitive)) ||
             (mode == "YSF" && current.compare(label, Qt::CaseInsensitive) == 0) || current == "TG " + e.id))
            listCurrent_ = int(list_.size());
        list_.append({target, label});
    }
}

void TouchPanel::choose(int index)
{
    if (index < 0 || index >= list_.size()) return;
    const auto [target, label] = list_[index];
    const QString mode = listMode_;
    setPage(Page::Main);
    if (mode == "DMR") {
        const bool priv = target.startsWith('P');
        radio_.setDmrTarget(target.mid(priv ? 1 : 0).toUInt(), priv);
        message("DMR TX to", label, 2000);
    } else {
        radio_.link(mode, target);
        message("Linking", label, 2500);
    }
}

void TouchPanel::stepModule(int dir)
{
    const int m = module_.isEmpty() ? 0 : module_.at(0).toLatin1() - 'A';
    module_ = QString(QChar(char('A' + ((m + dir) % 26 + 26) % 26)));
    buildList();
}

void TouchPanel::stepListMode(int dir)
{
    const QStringList modes = radio_.txModes();
    const int n = int(modes.size());
    if (n == 0) return;
    const int i = std::max(0, int(modes.indexOf(listMode_)));
    const QString next = modes[((i + dir) % n + n) % n];
    radio_.setTxMode(next);
    openList(next);
}

// ---------------------------------------------------------------- drawing
void TouchPanel::setPage(Page p)
{
    hold_.stop();
    repeat_.stop();
    pressing_ = false;
    page_ = p;
    redrawAll();
}

void TouchPanel::redrawAll()
{
    drawn_.clear();
    screen_.cls(Nextion::rgb(kBg));
    refresh();
}

// A box of text with a solid background; drawn only when it changes.
void TouchPanel::box(const QString &key, const QRect &r, const QString &text, int font, quint32 fg, quint32 bg,
                     int align, quint32 border)
{
    const QString sig = QString("%1,%2,%3,%4|%5|%6|%7|%8|%9|")
                            .arg(r.x()).arg(r.y()).arg(r.width()).arg(r.height())
                            .arg(font).arg(fg).arg(bg).arg(align).arg(border) + text;
    QString &was = drawn_[key];
    if (was == sig) return;
    was = sig;
    const quint16 b = Nextion::rgb(bg);
    if (align == 0) {   // a little room on the left (redrawn only when its colour changes)
        bar(key + ".pad", QRect(r.x(), r.y(), 4, r.height()), bg);
        screen_.text(r.x() + 4, r.y(), r.width() - 4, r.height(), font, Nextion::rgb(fg), b, 0, text);
    } else {
        screen_.text(r.x(), r.y(), r.width(), r.height(), font, Nextion::rgb(fg), b, align, text);
    }
    if (border)   // four pixels wide, so it shows at arm's length
        for (int i = 0; i < 4; ++i)
            screen_.frame(r.x() + i, r.y() + i, r.width() - 2 * i, r.height() - 2 * i, Nextion::rgb(border));
}

void TouchPanel::bar(const QString &key, const QRect &r, quint32 colour)
{
    const QString sig = QString("bar %1,%2,%3,%4|%5").arg(r.x()).arg(r.y()).arg(r.width()).arg(r.height()).arg(colour);
    QString &was = drawn_[key];
    if (was == sig) return;
    was = sig;
    screen_.fill(r.x(), r.y(), r.width(), r.height(), Nextion::rgb(colour));
}

// A triangle in a box (the list's arrows)
void TouchPanel::arrow(const QString &key, const QRect &r, quint32 fg, quint32 bg, bool up)
{
    const QString sig = QString("arrow %1,%2,%3,%4|%5|%6|%7").arg(r.x()).arg(r.y()).arg(r.width()).arg(r.height())
                            .arg(fg).arg(bg).arg(up);
    QString &was = drawn_[key];
    if (was == sig) return;
    was = sig;
    screen_.fill(r.x(), r.y(), r.width(), r.height(), Nextion::rgb(bg));
    // Five 2-pixel steps: few commands, which matters on the slow software serial port
    const int cx = r.x() + r.width() / 2, cy = r.y() + r.height() / 2 - 5;
    for (int i = 0; i < 5; ++i) {
        const int half = 2 * (up ? i : 4 - i);
        screen_.fill(cx - half, cy + 2 * i, 2 * half + 1, 2, Nextion::rgb(fg));
    }
}

void TouchPanel::button(const QRect &r, Act act, int arg, const QString &text, int font, quint32 fg, quint32 bg,
                        quint32 border)
{
    targets_.append({r, act, arg});
    const bool down = isPressed(act, arg);
    box(QString("btn%1.%2").arg(int(act)).arg(arg), r, text, font, down ? kPressedText : fg, down ? kPressed : bg, 1, border);
}

void TouchPanel::refresh()
{
    const qint64 now = nowMs();
    const OnAir &call = radio_.onAir();

    // Remember the last call heard, for the idle screen
    if (!call.mode.isEmpty() && !call.tx) {
        lastHeard_ = call.call;
        lastHeardName_ = call.name;
        lastHeardMode_ = call.mode;
        lastHeardTime_ = QTime::currentTime().toString("HH:mm");
    }

    // Backlight: bright while anything happens, dimmed after dimSecs_ without a touch or a call
    const bool busy = !call.mode.isEmpty() || radio_.txActive();
    if (busy) {
        if (!wasBusy_ || dimmed_) wake();
        lastActivity_ = now;
    }
    wasBusy_ = busy;
    if (!dimmed_ && dimSecs_ > 0 && page_ != Page::Off && now - lastActivity_ > dimSecs_ * 1000LL) {
        dimmed_ = true;
        if (page_ != Page::Main) setPage(Page::Main);
        screen_.brightness(kDimPercent);
    }

    targets_.clear();
    switch (page_) {
    case Page::Main: drawMain(now); break;
    case Page::List: drawList(); break;
    case Page::Menu: drawMenu(); break;
    case Page::Confirm: drawConfirm(); break;
    case Page::Off: drawOff(); break;
    }
}

quint32 TouchPanel::modeFill(int i, bool *listening) const
{
    const QString &m = Radio::kModes[i];
    const OnAir &call = radio_.onAir();
    *listening = radio_.modeEnabled(m) && radio_.rxOn(m);
    if (!radio_.modeEnabled(m)) return kDisabled;
    if (radio_.txActive() && m == radio_.txMode()) return kTx;
    if (!call.tx && m == call.mode) return kActive;
    return *listening ? kListen : kEnabled;   // the TX mode is shown by its outline
}

QString TouchPanel::statusText(bool *problem)
{
    *problem = true;
    if (pageUnread_) return "New page (touch to clear)";
    if (radio_.piStarOnline()) return "Pi-Star online: not logged in";
    for (const QString &m : Radio::kModes) {   // the first failed link, e.g. "DMR ! login failed"
        const QString e = radio_.modeEnabled(m) ? radio_.endpoint(m) : QString();
        if (e.startsWith('!')) return shortMode(m) + " " + e;
    }
    *problem = false;
    const qint64 now = nowMs();
    if (now - ipCheckedMs_ > 5000) {   // the Wi-Fi address can change
        ipCheckedMs_ = now;
        ip_.clear();
        for (const QHostAddress &a : QNetworkInterface::allAddresses())
            if (a.protocol() == QAbstractSocket::IPv4Protocol && !a.isLoopback()) { ip_ = a.toString(); break; }
    }
    if (ip_.isEmpty()) { *problem = true; return "No network"; }
    return ip_;
}

void TouchPanel::drawMain(qint64 now)
{
    const QString txm = radio_.txMode();
    const OnAir &call = radio_.onAir();

    // Status bar
    bool problem = false;
    const QString status = statusText(&problem);
    box("status", kStatus, status, 0, problem ? kWarn : kGrey, kBar, 0);
    box("clock", kClock, QTime::currentTime().toString("HH:mm"), 0, kWhite, kBar, 1);
    button(kMenuBtn, OpenMenu, 0, "MENU", 0, kWhite, kButton);

    // Mode buttons
    for (int i = 0; i < int(Radio::kModes.size()); ++i) {
        bool listening = false;
        const quint32 fill = modeFill(i, &listening);
        const QRect r = modeRect(i);
        const bool down = isPressed(ModeBtn, i);
        targets_.append({r, ModeBtn, i});
        const quint32 bg = down ? kPressed : fill;
        const bool enabled = radio_.modeEnabled(Radio::kModes[i]);
        // The TX mode: an amber outline, whatever the fill says about listening (white text reads
        // on every fill; amber text didn't on the blue of a call being heard)
        const bool isTx = enabled && Radio::kModes[i] == txm && fill != kTx;
        box(QString("mode%1").arg(i), QRect(r.x(), r.y(), r.width(), r.height() - 6), shortMode(Radio::kModes[i]), 0,
            down ? kPressedText : !enabled ? kDisabledText : kWhite, bg, 1, isTx && !down ? kTxMode : 0);
        bar(QString("strip%1").arg(i), QRect(r.x(), r.bottom() - 5, r.width(), 6), listening && !down ? kStrip : bg);
    }

    // TX destination ("dropdown")
    targets_.append({kDestRow, OpenList, 0});
    const bool destDown = isPressed(OpenList, 0);
    if (txm.isEmpty()) {
        box("desttag", kDestTag, "TX", 0, kDisabledText, kDisabled);
        box("dest", kDest, "No TX mode", 1, kGrey, destDown ? kPressed : kField, 0);
    } else {
        box("desttag", kDestTag, shortMode(txm), 0, kWhite, radio_.txActive() ? kTx : kTxMode);
        const QString d = destination(txm);
        box("dest", kDest, d, 1, destDown ? kPressedText : d == "not linked" || d.startsWith('!') ? kWarn : kWhite,
            destDown ? kPressed : kField, 0);
    }
    arrow("destarrow", kDestArrow, destDown ? kPressedText : kWhite, destDown ? kPressed : kField, false);

    // Call panel: transmitting, a message, the call on air, or the last call heard
    QString l1, l1r, l2, l2r, l3;
    int f1 = 2;
    quint32 c1 = kWhite, c1r = kGrey, c3 = kGrey;
    if (radio_.txActive()) {
        l1 = "TRANSMITTING"; c1 = kTx;
        l1r = shortMode(txm);
        l2 = ">" + destination(txm);
        l2r = clock(radio_.txElapsedMs());
    } else if (now < msgUntil_) {
        l1 = msg_[0]; f1 = 1;
        l2 = msg_[1];
    } else if (!call.mode.isEmpty()) {
        l1 = call.call;
        l1r = shortMode(call.mode); c1r = 0x64b5ff;
        l2 = call.name;
        l2r = clock(call.elapsedMs);
        l3 = ">" + call.target; c3 = kWhite;
    } else if (!lastHeard_.isEmpty()) {
        l1 = lastHeard_; c1 = kGrey;
        l1r = lastHeardTime_;
        l2 = lastHeardName_;
        l3 = "Last heard (" + shortMode(lastHeardMode_) + ")";
    } else {
        l3 = "No calls heard yet";
    }
    // A line with nothing on the right gets the whole width (messages)
    auto line = [this](const QString &key, const QRect &left, const QRect &right, const QString &text,
                       const QString &rtext, int font, quint32 fg, quint32 rfg) {
        if (rtext.isEmpty()) {
            box(key, left.united(right), text, font, fg, kBg, 0);
            drawn_.remove(key + "r");
        } else {
            box(key, left, text, font, fg, kBg, 0);
            box(key + "r", right, rtext, 0, rfg, kBg, 2);
        }
    };
    line("l1", kLine1, kLine1R, l1, l1r, f1, c1, c1r);
    line("l2", kLine2, kLine2R, l2, l2r, 0, kWhite, kWhite);
    box("l3", kLine3, l3, 0, c3, kBg, 0);

    // Volume and PTT
    button(kVolDown, VolDown, 0, "-", 2, kWhite, kButton);
    button(kVol, Mute, 0, radio_.muted() ? QString("MUTE") : QString("%1%").arg(radio_.volume()), 1,
           radio_.muted() ? kBg : kWhite, radio_.muted() ? kWarn : kField);
    button(kVolUp, VolUp, 0, "+", 2, kWhite, kButton);
    const bool canTx = !txm.isEmpty() && radio_.rxOn(txm) && radio_.settings().stationReady();
    if (radio_.txActive()) button(kPtt, Ptt, 0, "TX " + clock(radio_.txElapsedMs()), 1, kWhite, kTx);
    else button(kPtt, Ptt, 0, "PTT", 2, canTx ? kWhite : kDisabledText, canTx ? kPttIdle : kDisabled);
}

void TouchPanel::drawList()
{
    const int n = int(list_.size());
    button(kListPrev, ListPrevMode, 0, "<", 1, kWhite, kButton);
    box("ltitle", kListTitle, QString("%1  %2/%3").arg(shortMode(listMode_)).arg(n ? listTop_ + 1 : 0).arg(n),
        1, kWhite, kTxMode);
    button(kListNext, ListNextMode, 0, ">", 1, kWhite, kButton);

    for (int i = 0; i < rowsVisible(); ++i) {
        const int idx = listTop_ + i;
        const QRect r = rowRect(i);
        if (idx >= n) {
            box(QString("row%1").arg(i), r, i == 0 && n == 0 ? QString("No list yet: try again soon") : QString(), 1,
                kGrey, kBg, 0);
            continue;
        }
        targets_.append({r, ListRow, idx});
        const bool down = isPressed(ListRow, idx), cur = idx == listCurrent_;
        box(QString("row%1").arg(i), r, (cur ? "*" : " ") + list_[idx].second, 1,
            down ? kPressedText : cur ? kWarn : kWhite, down ? kPressed : i % 2 ? kBg : 0x0c141c, 0);
    }

    // Scrolling: page up, the bar (tap to jump), page down
    targets_.append({kPgUp, ListPageUp, 0});
    arrow("pgup", kPgUp, isPressed(ListPageUp, 0) ? kPressedText : kWhite, isPressed(ListPageUp, 0) ? kPressed : kButton, true);
    targets_.append({kTrack, ListTrack, 0});
    const int span = std::max(0, n - rowsVisible());
    const int thumbH = n <= rowsVisible() ? kTrack.height() - 4
                                          : std::max(10, (kTrack.height() - 4) * rowsVisible() / std::max(1, n));
    const int thumbY = kTrack.y() + 2 + (span ? (kTrack.height() - 4 - thumbH) * listTop_ / span : 0);
    const QString sig = QString("track %1 %2").arg(thumbY).arg(thumbH);
    if (drawn_["track"] != sig) {
        drawn_["track"] = sig;
        screen_.fill(kTrack.x(), kTrack.y(), kTrack.width(), kTrack.height(), Nextion::rgb(kField));
        screen_.fill(kTrack.x() + 10, thumbY, kTrack.width() - 20, thumbH, Nextion::rgb(kGrey));
    }
    targets_.append({kPgDn, ListPageDown, 0});
    arrow("pgdn", kPgDn, isPressed(ListPageDown, 0) ? kPressedText : kWhite, isPressed(ListPageDown, 0) ? kPressed : kButton, false);

    // Bottom row: module letter (D-Star, M17) or unlink; close
    if (hasModule(listMode_)) {
        button(kModDown, ModDown, 0, "<", 1, kWhite, kButton);
        box("modlabel", kModLabel, "Mod " + module_, 1, kWhite, kField);
        button(kModUp, ModUp, 0, ">", 1, kWhite, kButton);
    } else if (listMode_ != "DMR") {
        button(kUnlink, Unlink, 0, "Unlink", 1, kWhite, kButton);
    }
    button(kClose, Close, 0, "Close", 1, kWhite, kButton);
}

void TouchPanel::drawMenu()
{
    box("mtitle", QRect(0, 0, 320, 32), "Menu", 1, kWhite, kBar, 0);

    box("mbl", QRect(0, 42, 108, 40), "Brightness", 0, kGrey, kBg, 0);
    button(QRect(110, 42, 60, 40), BrightDown, 0, "-", 2, kWhite, kButton);
    box("mbv", QRect(172, 42, 76, 40), QString("%1%").arg(brightness_), 1, kWhite, kField);
    button(QRect(250, 42, 60, 40), BrightUp, 0, "+", 2, kWhite, kButton);

    box("mdl", QRect(0, 90, 108, 40), "Dim after", 0, kGrey, kBg, 0);
    button(QRect(110, 90, 200, 40), DimTime, 0, dimText(dimSecs_), 1, kWhite, kButton);

    const Settings &s = radio_.settings();
    bool problem = false;
    const QString ip = statusText(&problem);
    box("mi1", QRect(0, 138, 320, 16), QString("%1   DMR ID %2").arg(s.station.callsign).arg(s.station.dmrId), 0, kWhite, kBg, 0);
    box("mi2", QRect(0, 154, 320, 16), problem ? ip : "IP " + ip, 0, problem ? kWarn : kWhite, kBg, 0);
    box("mi3", QRect(0, 170, 320, 16), info_, 0, kGrey, kBg, 0);

    button(QRect(4, 194, 152, 44), Shutdown, 0, "Shut down", 1, kWhite, kPttIdle);
    button(QRect(164, 194, 152, 44), Back, 0, "Back", 1, kWhite, kButton);
}

void TouchPanel::drawConfirm()
{
    box("ctitle", QRect(0, 0, 320, 32), "Shut down?", 1, kWhite, kBar, 0);
    box("c1", QRect(0, 60, 320, 16), "The radio unlinks and the Pi turns off.", 0, kWhite, kBg, 0);
    box("c2", QRect(0, 84, 320, 16), "Unplug it when the screen says", 0, kWhite, kBg, 0);
    box("c3", QRect(0, 100, 320, 16), "\"Safe to unplug\".", 0, kWhite, kBg, 0);
    button(QRect(4, 180, 152, 54), Back, 0, "Cancel", 1, kWhite, kButton);
    button(QRect(164, 180, 152, 54), ConfirmYes, 0, "Shut down", 1, kWhite, kTx);
}

void TouchPanel::drawOff()
{
    box("o1", QRect(0, 90, 320, 32), "Shutting down", 1, kWhite, kBg);
    box("o2", QRect(0, 130, 320, 16), "Please wait...", 0, kGrey, kBg);
}
