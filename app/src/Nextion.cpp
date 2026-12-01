#include "Nextion.h"
#include <cstdio>

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QPointer>
#include <QSocketNotifier>
#include <QThread>

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <termios.h>
#include <thread>
#include <unistd.h>

namespace {
const QByteArray kEnd("\xff\xff\xff", 3);
constexpr int kScanBauds[] = {115200, 9600, 19200, 38400, 57600, 230400, 250000, 256000, 512000, 921600, 4800, 2400};

qint64 nowMs() { return QDateTime::currentMSecsSinceEpoch(); }

// The software serial port on GPIO 5/6 (kernel/soft_uart) keeps time in software, so it is
// only reliable at low baud rates.
bool isSoftPort(const QString &dev) { return dev.contains("ttySOFT"); }
int softBaud = 9600;

speed_t speedOf(int baud)
{
    switch (baud) {
    case 2400: return B2400;
    case 4800: return B4800;
    case 9600: return B9600;
    case 19200: return B19200;
    case 38400: return B38400;
    case 57600: return B57600;
    case 115200: return B115200;
    case 230400: return B230400;
    case 460800: return B460800;
    case 921600: return B921600;
#ifdef B500000
    case 512000: return B500000;   // not a standard rate; the nearest the driver takes
#endif
    default: return B0;
    }
}

bool setBaud(int fd, int baud)
{
    termios t{};
    if (tcgetattr(fd, &t) != 0) return false;
    const speed_t s = speedOf(baud);
    if (s == B0) return false;
    cfsetispeed(&t, s);
    cfsetospeed(&t, s);
    return tcsetattr(fd, TCSANOW, &t) == 0;
}

int openTty(const QString &path, int baud, QString *err)
{
    const int fd = ::open(QFile::encodeName(path).constData(), O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        if (err) *err = QString("%1: %2").arg(path, strerror(errno));
        return -1;
    }
    termios t{};
    tcgetattr(fd, &t);
    cfmakeraw(&t);
    t.c_cflag |= CLOCAL | CREAD;
    t.c_cflag &= ~(CRTSCTS | CSTOPB | PARENB);
    t.c_cc[VMIN] = 0;
    t.c_cc[VTIME] = 0;
    tcsetattr(fd, TCSANOW, &t);
    setBaud(fd, baud);
    tcflush(fd, TCIOFLUSH);
    return fd;
}

bool writeAll(int fd, const QByteArray &data, int timeoutMs = 5000)
{
    qint64 done = 0;
    const qint64 deadline = nowMs() + timeoutMs;
    while (done < data.size()) {
        const ssize_t n = ::write(fd, data.constData() + done, size_t(data.size() - done));
        if (n > 0) { done += n; continue; }
        if (n < 0 && errno != EAGAIN && errno != EINTR) return false;
        if (nowMs() > deadline) return false;
        pollfd p{fd, POLLOUT, 0};
        ::poll(&p, 1, 50);
    }
    tcdrain(fd);
    return true;
}

// One byte, or -1 after the deadline
int readByte(int fd, qint64 deadline)
{
    for (;;) {
        unsigned char c;
        const ssize_t n = ::read(fd, &c, 1);
        if (n == 1) return c;
        const qint64 left = deadline - nowMs();
        if (left <= 0) return -1;
        pollfd p{fd, POLLIN, 0};
        ::poll(&p, 1, int(std::min<qint64>(left, 50)));
    }
}

// Send `connect` at this baud rate; the display's "comok ..." reply, or "". What came back is
// left in *got, for the error message when nothing answers.
QString probe(int fd, int baud, QByteArray *got = nullptr)
{
    if (!setBaud(fd, baud)) return {};
    tcflush(fd, TCIOFLUSH);
    writeAll(fd, kEnd + "DRAKJHSUYDGBNCJHGJKSHBDN" + kEnd + "connect" + kEnd + "\xff\xff" "connect" + kEnd, 1000);
    QByteArray buf;
    // ~140 bytes there and back, and some slack (more for a software port, whose writes may
    // still be going out when tcdrain returns)
    const qint64 deadline = nowMs() + (baud <= 19200 ? 600 : 200) + 2800000 / baud;
    for (int c; (c = readByte(fd, deadline)) >= 0;) {
        buf += char(c);
        const int i = int(buf.indexOf("comok"));
        if (i >= 0 && buf.indexOf(kEnd, i) > i) {
            // Both connects are answered: let the second answer arrive, then drop it.
            const qint64 settle = nowMs() + 60;
            while (readByte(fd, settle) >= 0) {}
            return QString::fromLatin1(buf.mid(i, buf.indexOf(kEnd, i) - i));
        }
    }
    if (got) *got = buf;
    return {};
}

QString canonical(const QString &path)
{
    const QString c = QFileInfo(path).canonicalFilePath();
    return c.isEmpty() ? path : c;
}

// Serial ports that might have the display on them
QStringList candidates(const QString &wanted, const QString &exclude)
{
    QStringList out;
    if (!wanted.isEmpty() && wanted != "auto") return {wanted};
    QStringList found = {"/dev/ttySC0", "/dev/ttySC1"};   // SC16IS752 I2C UART (Zero 2 W)
    const QDir dev("/dev");
    // ...then USB adapters, the Pi 4's extra UARTs, and last the software serial port on GPIO 5/6
    for (const QString &pattern : QStringList{"ttyUSB*", "ttyACM*", "ttyAMA*", "ttySOFT*"})
        for (const QString &n : dev.entryList({pattern}, QDir::System, QDir::Name)) found << "/dev/" + n;
    const QString ex = exclude.isEmpty() ? QString() : canonical(exclude);
    for (const QString &p : found)
        if (QFileInfo::exists(p) && canonical(p) != ex && !out.contains(p)) out << p;
    return out;
}

struct Found {
    int fd = -1;
    QString dev, comok;
    int baud = 0;
};

Found find(const QStringList &ports, bool fullScan, QString *err)
{
    QStringList tried;
    for (const QString &p : ports) {
        QString e;
        const int fd = openTty(p, Nextion::portBaud(p), &e);
        if (fd < 0) { tried << e; continue; }
        QByteArray got;   // what came back at the port's own baud rate
        for (int baud : kScanBauds) {
            if (!fullScan && baud != 115200 && baud != 9600) continue;
            if (isSoftPort(p) && baud > 19200) continue;   // beyond what it can time
            QByteArray g;
            const QString ok = probe(fd, baud, &g);
            if (!ok.isEmpty()) return {fd, p, ok, baud};
            if (baud == Nextion::portBaud(p)) got = g;
        }
        ::close(fd);
        QString what = p + ": no answer";
        if (!got.isEmpty())
            what += QString(" (%1 bytes back at %2 baud: %3)").arg(got.size()).arg(Nextion::portBaud(p))
                        .arg(QString::fromLatin1(got.left(40).toHex(' ')));
        tried << what;
    }
    if (err) *err = tried.isEmpty() ? QString("no serial ports found") : tried.join("; ");
    return {};
}

QString field(const QString &comok, int i)   // comok 1,30601-0,NX3224T028_011R,163,61488,D264B8204F0E1828,4194304
{
    return comok.section(' ', 1).section(',', i, i);
}

// Moves the display to the port's working baud rate (and saves that in it), so the port can
// stay there.
bool toFullSpeed(Found &f)
{
    const int want = Nextion::portBaud(f.dev);
    if (f.baud == want) return true;
    writeAll(f.fd, "bauds=" + QByteArray::number(want) + kEnd);
    QThread::msleep(150);
    const QString ok = probe(f.fd, want);
    if (ok.isEmpty()) {   // stay where it was
        setBaud(f.fd, f.baud);
        return false;
    }
    f.baud = want;
    return true;
}

QString errorText(int code)
{
    switch (code) {
    case 0x00: return "invalid instruction";
    case 0x02: return "invalid component";
    case 0x03: return "invalid page";
    case 0x04: return "invalid picture";
    case 0x05: return "invalid font: the display's TFT doesn't have fonts 0, 1 and 2 (see nextion/README.md)";
    case 0x1A: return "invalid variable";
    case 0x1B: return "invalid operation";
    case 0x1E: return "wrong number of parameters";
    case 0x23: return "variable name too long";
    case 0x24: return "serial buffer overflow";
    default: return QString("error 0x%1").arg(code, 2, 16, QChar('0'));
    }
}
}

Nextion::Nextion(QObject *parent) : QObject(parent)
{
    connect(&health_, &QTimer::timeout, this, &Nextion::healthCheck);
    health_.start(2000);
}

Nextion::~Nextion()
{
    if (fd_ >= 0) ::close(fd_);
}

bool Nextion::open(const QString &dev, const QString &exclude, QString *err)
{
    wanted_ = dev.isEmpty() ? QString("auto") : dev;
    exclude_ = exclude;
    Found f = find(candidates(wanted_, exclude_), true, err);
    if (f.fd < 0) return false;
    toFullSpeed(f);
    fd_ = f.fd;
    dev_ = f.dev;
    model_ = field(f.comok, 2);
    rn_ = new QSocketNotifier(fd_, QSocketNotifier::Read, this);
    connect(rn_, &QSocketNotifier::activated, this, &Nextion::readable);
    wn_ = new QSocketNotifier(fd_, QSocketNotifier::Write, this);
    wn_->setEnabled(false);
    connect(wn_, &QSocketNotifier::activated, this, &Nextion::writable);
    lastRx_.start();
    init();
    if (f.baud != portBaud(f.dev)) emit problem(QString("display stays at %1 baud").arg(f.baud));
    return true;
}

void Nextion::init()
{
    // Errors only (bkcmd=2), raw touch coordinates, never sleep (the app dims it instead).
    out_.clear();
    for (const char *c : {"bkcmd=2", "sendxy=1", "thsp=0", "ussp=0", "thup=1", "sleep=0"}) command(c);
}

quint16 Nextion::rgb(quint32 c)
{
    const quint32 r = (c >> 16) & 0xff, g = (c >> 8) & 0xff, b = c & 0xff;
    return quint16(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

int Nextion::portBaud(const QString &dev) { return isSoftPort(dev) ? softBaud : kBaud; }

void Nextion::setSoftBaud(int baud)
{
    if (baud == 2400 || baud == 4800 || baud == 9600 || baud == 19200) softBaud = baud;
}

int Nextion::charWidth(int font) { return font == 2 ? 16 : font == 1 ? 12 : 8; }

QString Nextion::printable(const QString &s)
{
    QString out;
    for (QChar c : s) {
        const ushort u = c.unicode();
        out += u == '"' ? QChar('\'') : u >= 32 && u < 127 ? c : u == 0x2192 ? QChar('>') : QChar('?');
    }
    return out;
}

void Nextion::command(const QByteArray &cmd)
{
    if (fd_ < 0) return;
    if (out_.size() > 65536) out_.clear();   // the display isn't taking anything
    out_ += cmd + kEnd;
    writable();
}

void Nextion::cls(quint16 c) { command("cls " + QByteArray::number(c)); }

void Nextion::fill(int x, int y, int w, int h, quint16 c)
{
    if (w > 0 && h > 0) command(QString("fill %1,%2,%3,%4,%5").arg(x).arg(y).arg(w).arg(h).arg(c).toLatin1());
}

void Nextion::frame(int x, int y, int w, int h, quint16 c)
{
    command(QString("draw %1,%2,%3,%4,%5").arg(x).arg(y).arg(x + w - 1).arg(y + h - 1).arg(c).toLatin1());
}

void Nextion::text(int x, int y, int w, int h, int font, quint16 fg, quint16 bg, int align, const QString &s)
{
    const QString t = printable(s).left(std::max(0, w / charWidth(font)));
    // xstr x,y,w,h,font,pco,bco,xcen,ycen,sta(1 = solid background),"text"
    command(QString("xstr %1,%2,%3,%4,%5,%6,%7,%8,1,1,\"%9\"")
                .arg(x).arg(y).arg(w).arg(h).arg(font).arg(fg).arg(bg).arg(align).arg(t).toLatin1());
}

void Nextion::brightness(int percent) { command("dim=" + QByteArray::number(std::clamp(percent, 0, 100))); }

bool Nextion::flush(int timeoutMs)
{
    if (fd_ < 0) return false;
    const bool ok = writeAll(fd_, out_, timeoutMs);
    out_.clear();
    if (wn_) wn_->setEnabled(false);
    return ok;
}

void Nextion::writable()
{
    while (fd_ >= 0 && !out_.isEmpty()) {
        const ssize_t n = ::write(fd_, out_.constData(), size_t(out_.size()));
        if (n > 0) { out_.remove(0, n); continue; }
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) break;
        lost(QString("write failed: %1").arg(strerror(errno)));
        return;
    }
    if (wn_) wn_->setEnabled(fd_ >= 0 && !out_.isEmpty());
}

void Nextion::readable()
{
    char buf[256];
    const ssize_t n = ::read(fd_, buf, sizeof buf);
    if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {   // USB adapter unplugged
        lost(n == 0 ? QString("port closed") : QString("read failed: %1").arg(strerror(errno)));
        return;
    }
    if (n < 0) return;
    lastRx_.restart();
    in_.append(buf, int(n));
    while (!in_.isEmpty()) {
        int len = 0;   // fixed-length frames: their data can hold 0xff bytes
        switch (quint8(in_[0])) {
        case 0x67: case 0x68: len = 9; break;   // touch x, y, press / release
        case 0x65: len = 7; break;              // component touch
        case 0x66: len = 5; break;              // page number (sendme)
        case 0x71: len = 8; break;              // number
        }
        if (len && in_.size() < len) break;
        if (len && in_.mid(len - 3, 3) == kEnd) {
            frameReceived(in_.left(len - 3));
            in_.remove(0, len);
            continue;
        }
        const int end = int(in_.indexOf(kEnd));
        if (end < 0) {
            if (in_.size() > 1024) in_.clear();
            break;
        }
        frameReceived(in_.left(end));
        in_.remove(0, end + 3);
    }
}

void Nextion::frameReceived(const QByteArray &f)
{
    if (f.isEmpty()) return;
    const int code = quint8(f[0]);
    if ((code == 0x67 || code == 0x68) && f.size() >= 6) {
        static const bool logTouches = qEnvironmentVariableIntValue("DTRX_TOUCH_LOG") != 0;
        if (logTouches) {
            std::fprintf(stderr, "touch frame %s\n", f.toHex(' ').constData());
            std::fflush(stderr);
        }
        const int x = (quint8(f[1]) << 8) | quint8(f[2]), y = (quint8(f[3]) << 8) | quint8(f[4]);
        emit touched(x, y, f[5] != 0);
        return;
    }
    if (code == 0x66 || code == 0x65 || code == 0x71 || code == 0x70 || code == 0x01) return;
    if (f.startsWith("comok")) return;   // the answer to the second `connect` of a probe
    if (code == 0x88 || (code == 0x00 && f.size() == 3)) {   // the display restarted (power, or new TFT)
        init();
        emit restarted();
        return;
    }
    if (code == 0x24) emit restarted();   // overflowed: part of the screen is missing
    if (!reported_.contains(code)) {
        reported_.insert(code);
        emit problem("display: " + errorText(code));
    }
}

void Nextion::lost(const QString &why)
{
    if (fd_ < 0) return;
    emit problem(QString("display on %1 lost: %2").arg(dev_, why));
    delete rn_;
    delete wn_;
    rn_ = wn_ = nullptr;
    ::close(fd_);
    fd_ = -1;
    out_.clear();
    in_.clear();
}

// Every 2 s: ask for the page number, so a silent display is noticed; reconnect when lost.
void Nextion::healthCheck()
{
    static int ticks = 0;
    ++ticks;
    if (fd_ >= 0) {
        if (lastRx_.elapsed() > 7000) lost("not answering");
        else command("sendme");
        return;
    }
    if (wanted_.isEmpty() || ticks % 5) return;   // never opened, or wait 10 s between tries
    // Probe in the background: it takes up to a second a port, and calls may be playing.
    static bool busy = false;
    if (busy) return;
    busy = true;
    const QStringList ports = candidates(wanted_, exclude_);   // a USB adapter may come back as another ttyUSB
    QPointer<Nextion> self(this);
    std::thread([self, ports] {
        Found f = find(ports, false, nullptr);
        if (f.fd >= 0) toFullSpeed(f);
        QMetaObject::invokeMethod(qApp, [self, f] {
            busy = false;
            if (!self || f.fd < 0) { if (f.fd >= 0) ::close(f.fd); return; }
            Nextion *n = self.data();
            n->fd_ = f.fd;
            n->dev_ = f.dev;
            n->model_ = field(f.comok, 2);
            n->rn_ = new QSocketNotifier(f.fd, QSocketNotifier::Read, n);
            connect(n->rn_, &QSocketNotifier::activated, n, &Nextion::readable);
            n->wn_ = new QSocketNotifier(f.fd, QSocketNotifier::Write, n);
            n->wn_->setEnabled(false);
            connect(n->wn_, &QSocketNotifier::activated, n, &Nextion::writable);
            n->lastRx_.restart();
            n->init();
            emit n->problem(QString("display found again on %1").arg(f.dev));
            emit n->restarted();
        });
    }).detach();
}

// ---------------------------------------------------------------- TFT upload
// 1. find the display's baud rate with `connect`;
// 2. v1.2: `whmi-wris <size>,<baud>,1`, or v1.1: `whmi-wri <size>,<baud>,0`, then switch to <baud>;
// 3. wait for 0x05, then send 4096-byte chunks. After each the display answers 0x05 (next chunk)
//    or, with v1.2, 0x08 and a 4-byte little-endian offset: it already holds the same data up
//    to there, so carry on from it (0 = just carry on).
bool Nextion::upload(const QString &dev, const QString &exclude, const QString &tft, int uploadBaud,
                     const std::function<void(const QString &)> &log, QString *err)
{
    auto fail = [err](const QString &e) { if (err) *err = e; return false; };
    QFile file(tft);
    if (!file.open(QIODevice::ReadOnly)) return fail(tft + ": " + file.errorString());
    const QByteArray data = file.readAll();
    if (data.isEmpty()) return fail(tft + " is empty");
    if (uploadBaud && speedOf(uploadBaud) == B0) return fail(QString("unsupported upload baud %1").arg(uploadBaud));

    QString e;
    Found f = find(candidates(dev.isEmpty() ? QString("auto") : dev, exclude), true, &e);
    if (f.fd < 0) return fail("display not found: " + e);
    if (!uploadBaud) uploadBaud = portBaud(f.dev);
    if (isSoftPort(f.dev) && uploadBaud > 19200) uploadBaud = softBaud;
    const int fd = f.fd;
    struct Closer { int fd; ~Closer() { ::close(fd); } } closer{fd};
    log(QString("Found %1 on %2 at %3 baud, firmware %4, flash %5 bytes")
            .arg(field(f.comok, 2), f.dev).arg(f.baud).arg(field(f.comok, 3), field(f.comok, 6)));
    const QString model = field(f.comok, 2);
    if (!model.isEmpty() && !model.startsWith("NX3224T028", Qt::CaseInsensitive))
        log("Warning: expected an NX3224T028, the display says " + model);
    const qint64 flash = field(f.comok, 6).toLongLong();
    if (flash && data.size() > flash)
        return fail(QString("the TFT is %1 bytes but the display holds %2").arg(data.size()).arg(flash));

    // Returns -1 on timeout, 0 for 0x05, or the offset sent with 0x08
    auto ack = [fd](int ms) -> qint64 {
        const qint64 deadline = nowMs() + ms;
        for (int c; (c = readByte(fd, deadline)) >= 0;) {
            if (c == 0x05) return 0;
            if (c == 0x08) {
                quint32 off = 0;
                for (int i = 0; i < 4; ++i) {
                    const int b = readByte(fd, deadline + 1000);
                    if (b < 0) return -1;
                    off |= quint32(b) << (8 * i);
                }
                return off;
            }
        }
        return -1;
    };

    QString proto;
    for (const QString &p : QStringList{"1.2", "1.1"}) {
        writeAll(fd, "sleep=0" + kEnd);
        QThread::msleep(100);
        tcflush(fd, TCIFLUSH);
        const QByteArray cmd = (p == "1.2" ? QString("whmi-wris %1,%2,1") : QString("whmi-wri %1,%2,0"))
                                   .arg(data.size()).arg(uploadBaud).toLatin1();
        log(QString::fromLatin1(cmd));
        writeAll(fd, cmd + kEnd);
        QThread::msleep(50);
        setBaud(fd, uploadBaud);
        if (ack(p == "1.2" ? 3000 : 5000) >= 0) { proto = p; break; }
        log("No answer to " + QString::fromLatin1(cmd.left(cmd.indexOf(' '))));
        if (probe(fd, f.baud).isEmpty()) return fail("the display stopped answering; power-cycle it and try again");
    }
    if (proto.isEmpty()) return fail("the display didn't accept the upload");
    log("Sending " + QString::number(data.size()) + " bytes, protocol v" + proto);

    qint64 pos = 0, skipped = 0;
    int lastPct = -1;
    bool first = true;
    while (pos < data.size()) {
        const QByteArray chunk = data.mid(pos, 4096);
        if (!writeAll(fd, chunk, 10000)) return fail("write failed; power-cycle the display and try again");
        pos += chunk.size();
        const bool last = pos >= data.size();
        const qint64 r = ack(last ? 3000 : first ? 10000 : 5000);   // the first chunk waits for the flash erase
        first = false;
        if (r < 0) {
            if (last) break;   // some firmware restarts without a last 0x05
            return fail(QString("no answer at byte %1; power-cycle the display and try again").arg(pos));
        }
        if (r > 0) {
            if (proto != "1.2" || r > data.size()) return fail(QString("the display asked for byte %1").arg(r));
            if (r > pos) skipped += r - pos;
            pos = r;
        }
        const int pct = int(pos * 100 / data.size());
        if (pct / 10 != lastPct / 10) log(QString("%1%").arg(pct));
        lastPct = pct;
    }
    log(skipped ? QString("Done (%1 KB already there, skipped); the display restarts").arg(skipped / 1024)
                : QString("Done; the display restarts with the new TFT"));
    return true;
}
