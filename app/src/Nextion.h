#pragma once
// A Nextion NX3224T028_011 (2.8", 320x240, resistive touch, Basic series) on a serial port.
//
// The Pi draws the whole screen with the Nextion instruction set (cls, fill, draw, xstr) and
// reads touches as raw coordinates (sendxy=1), so the display's TFT only has to hold the fonts
// (nextion/README.md). This class does the serial side:
//
//   - finds the display: on the port given, or with "auto" the first serial port that answers
//     `connect` (USB adapters, an SC16IS752 I2C UART, the Pi 4's extra UARTs), at any baud rate;
//   - moves it to 115200 baud, and saves that in the display (bauds=115200), so the next start
//     is quick (9600 on the software serial port, /dev/ttySOFT0, which can't time faster);
//   - queues drawing commands and writes them without blocking;
//   - reports touches, and a restart of the display (it must then be drawn again);
//   - notices when the display stops answering (unplugged, reset) and reconnects;
//   - flashes a .tft file over the same port (upload()).
#include <QByteArray>
#include <QElapsedTimer>
#include <QObject>
#include <QSet>
#include <QString>
#include <QTimer>
#include <functional>

class QSocketNotifier;

class Nextion : public QObject {
    Q_OBJECT
public:
    static constexpr int kWidth = 320, kHeight = 240;
    static constexpr int kBaud = 115200;
    static int portBaud(const QString &dev);   // the baud rate to run at: kBaud, or 9600 on ttySOFT*
    static void setSoftBaud(int baud);         // ttySOFT*'s rate instead: 2400-19200

    explicit Nextion(QObject *parent = nullptr);
    ~Nextion() override;

    // dev: a serial port, or "auto". exclude: a port never to probe (the AMBE board's).
    bool open(const QString &dev, const QString &exclude, QString *err = nullptr);
    bool isOpen() const { return fd_ >= 0; }
    QString device() const { return dev_; }
    QString model() const { return model_; }   // e.g. NX3224T028_011R

    // Drawing. Colours are RGB565 (rgb() converts 0xRRGGBB). align: 0 left, 1 centre, 2 right.
    static quint16 rgb(quint32 rrggbb);
    void command(const QByteArray &cmd);
    void cls(quint16 colour);
    void fill(int x, int y, int w, int h, quint16 colour);
    void frame(int x, int y, int w, int h, quint16 colour);   // rectangle outline
    void text(int x, int y, int w, int h, int font, quint16 fg, quint16 bg, int align, const QString &s);
    void brightness(int percent);                             // not saved in the display
    bool flush(int timeoutMs = 2000);                         // write everything queued now (blocking)
    static int charWidth(int font);                           // fonts 0, 1, 2: 16, 24, 32 px high
    static QString printable(const QString &s);               // ASCII only, as the fonts hold

    // Flash a TFT compiled by the Nextion Editor (blocking). Tries the fast v1.2 protocol, then
    // v1.1. The display restarts with the new TFT when it's done. uploadBaud 0: portBaud().
    static bool upload(const QString &dev, const QString &exclude, const QString &tft, int uploadBaud,
                       const std::function<void(const QString &)> &log, QString *err);

signals:
    void touched(int x, int y, bool down);
    void restarted();                  // drawn screen lost: draw everything again
    void problem(const QString &text); // for the event log (each problem once)

private:
    void readable();
    void writable();
    void frameReceived(const QByteArray &f);
    void healthCheck();
    void lost(const QString &why);
    bool reconnect(bool fullScan);
    void init();

    int fd_ = -1;
    QString dev_, wanted_, exclude_, model_;
    QSocketNotifier *rn_ = nullptr, *wn_ = nullptr;
    QByteArray in_, out_;
    QTimer health_;
    QElapsedTimer lastRx_;
    QSet<int> reported_;
};
