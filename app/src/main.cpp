// Touch Screen Transceiver: the radio on a Raspberry Pi Zero 2 W (or Pi 4) with the DV3000 AMBE
// board, a Nextion NX3224T028 touch screen and a USB headset.
//
//   digital-transceiver [--ambe /dev/ttyAMA0] [--nextion auto|DEV]
//   digital-transceiver --nextion-upload dtrx.tft [--nextion DEV] [--upload-baud N]
//                                                  flash the display's TFT, then exit (at 115200
//                                                  baud, or 9600 on /dev/ttySOFT0)
//   digital-transceiver [--nextion DEV] --display-message LINE...
//                                                  draw some lines and leave them (used at the
//                                                  end of shutdown: "Safe to unplug")
//   --soft-baud N                                  the baud rate on /dev/ttySOFT0 (default 9600;
//                                                  19200 is quicker but less reliable)
//   digital-transceiver --replay capture.bin       feed a capture (settings and logs untouched)
//   digital-transceiver --mic-test                 microphone levels for 3 s
//   digital-transceiver --ambe DEV --ambe-test recording.wav
//
// --nextion auto (the default) probes the serial ports for the display: an SC16IS752 I2C UART
// (/dev/ttySC0), USB serial adapters (/dev/ttyUSB*, /dev/ttyACM*), the Pi 4's extra UARTs
// (/dev/ttyAMA*) and the software serial port on GPIO 5/6 (/dev/ttySOFT0, kernel/soft_uart),
// never the AMBE board's port.
//
// Wiring: Radio (the radio itself) <- TouchPanel (what the screen shows and what touches do)
// <- Nextion (the display on its serial port), the headset's call button and an optional PTT
// button on GPIO 23.
#include "AmbeChip.h"
#include "Gpio.h"
#include "gpio_v2.h"
#include "HeadsetButtons.h"
#include "Nextion.h"
#include "Radio.h"
#include "TouchPanel.h"

#include <QCoreApplication>
#include <QProcess>
#include <QSocketNotifier>
#include <QTimer>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <memory>
#include <sys/socket.h>
#include <unistd.h>

int ambeSelfTest(const QString &spec, const QString &wav);   // AmbeSelfTest.cpp

namespace {
constexpr unsigned kPttGpio = 23;   // optional PTT button (header pin 16) to GND

QString argValue(const QStringList &args, const QString &name)
{
    const int i = int(args.indexOf(name));
    return i > 0 && i + 1 < args.size() ? args[i + 1] : QString();
}

// Quit cleanly on SIGTERM / SIGINT (the init script stops the radio with SIGTERM), so the
// networks are unlinked and the settings saved. The handler only writes to a socket; the event
// loop does the rest.
int signalFds[2] = {-1, -1};

void quitOnSignals()
{
    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, signalFds) != 0) return;
    auto *n = new QSocketNotifier(signalFds[1], QSocketNotifier::Read, qApp);
    QObject::connect(n, &QSocketNotifier::activated, qApp, [] {
        char c;
        if (::read(signalFds[1], &c, 1) > 0) QCoreApplication::quit();
    });
    struct sigaction sa = {};
    sa.sa_handler = [](int) { const char c = 1; (void)!::write(signalFds[0], &c, 1); };
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    sigaction(SIGTERM, &sa, nullptr);
    sigaction(SIGINT, &sa, nullptr);
}

// Draw some lines on the display and leave them. Runs at the very end of shutdown, when the
// filesystems are read-only, so it uses nothing but the display.
int displayMessage(const QString &dev, const QString &exclude, const QStringList &lines)
{
    Nextion n;
    if (!n.open(dev, exclude)) return 1;
    n.brightness(100);
    n.cls(Nextion::rgb(0x000000));
    int y = 120 - 20 * int(lines.size());
    for (int i = 0; i < lines.size(); ++i) {
        const int font = i == 0 ? 2 : 1;
        n.text(0, y, Nextion::kWidth, font == 2 ? 36 : 28, font, Nextion::rgb(i == 0 ? 0xffffff : 0xffb000),
               Nextion::rgb(0x000000), 1, lines[i]);
        y += font == 2 ? 44 : 32;
    }
    return n.flush() ? 0 : 1;
}

int upload(const QString &dev, const QString &exclude, const QString &tft, int baud)
{
    QString err;
    const bool ok = Nextion::upload(dev, exclude, tft, baud, [](const QString &line) {
        fprintf(stdout, "%s\n", qPrintable(line));
        fflush(stdout);
    }, &err);
    if (!ok) fprintf(stderr, "Upload failed: %s\n", qPrintable(err));
    return ok ? 0 : 1;
}

int micTest()
{
    const Settings cfg = Settings::load();
    auto mic = std::make_shared<AudioIn>();
    auto levels = std::make_shared<QStringList>();
    QString err;
    if (!mic->start(cfg.transmit.inputDevice, qApp, [levels](const std::vector<int16_t> &f) {
            double acc = 0, pk = 0;
            for (int16_t v : f) { acc += double(v) * v; pk = std::max(pk, std::abs(double(v))); }
            if (levels->size() < 1000) *levels << QString("%1/%2").arg(int(std::sqrt(acc / f.size()))).arg(int(pk));
        }, &err)) {
        fprintf(stdout, "MIC ERROR %s\n", qPrintable(err));
        return 1;
    }
    QTimer::singleShot(3000, qApp, [mic, levels] {
        mic->stop();
        fprintf(stdout, "MIC frames=%d rms/peak: %s\n", int(levels->size()), qPrintable(levels->mid(0, 150).join(' ')));
        QCoreApplication::quit();
    });
    return QCoreApplication::exec();
}

// A PTT button between GPIO 23 and GND, if one is wired: hold to talk.
bool gpioPtt(TouchPanel &panel, QString *err)
{
    const int fd = Gpio::requestInputs({kPttGpio}, 10000, err);
    if (fd < 0) return false;
    auto *n = new QSocketNotifier(fd, QSocketNotifier::Read, qApp);
    QObject::connect(n, &QSocketNotifier::activated, &panel, [fd, &panel] {
        gpio_v2_line_event ev[8];
        const ssize_t got = ::read(fd, ev, sizeof ev);
        for (ssize_t i = 0; i < got / ssize_t(sizeof ev[0]); ++i)
            panel.hardwarePtt(ev[i].id == GPIO_V2_LINE_EVENT_FALLING_EDGE);   // pulled to GND = pressed
    });
    return true;
}
}

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);   // writes nothing to disk, so --display-message is safe on a read-only root
    const QStringList args = QCoreApplication::arguments();
    const QString ambe = argValue(args, "--ambe");
    const QString nextionDev = args.contains("--nextion") ? argValue(args, "--nextion") : QString("auto");
    if (args.contains("--soft-baud")) Nextion::setSoftBaud(argValue(args, "--soft-baud").toInt());
    const QString notThisPort = ambe.isEmpty() ? QString("/dev/ttyAMA0") : ambe;   // the AMBE board's

    if (const int i = int(args.indexOf("--display-message")); i > 0)   // the rest are the lines
        return displayMessage(args.indexOf("--nextion") > 0 && args.indexOf("--nextion") < i ? nextionDev : QString("auto"),
                              notThisPort, args.mid(i + 1));
    if (args.contains("--nextion-upload")) {
        const int baud = args.contains("--upload-baud") ? argValue(args, "--upload-baud").toInt() : 0;
        return upload(nextionDev, notThisPort, argValue(args, "--nextion-upload"), baud);
    }

    // The same settings and log folders as the desktop app, so its settings.json can be copied over.
    QCoreApplication::setOrganizationName("digital-transceiver");
    QCoreApplication::setApplicationName("digital-transceiver");

    if (args.contains("--ambe-test"))
        return ambeSelfTest(ambe.isEmpty() ? QString("/dev/ttyAMA0") : ambe, argValue(args, "--ambe-test"));
    if (args.contains("--mic-test")) return micTest();

    const QString replay = argValue(args, "--replay");
    Radio radio(replay.isEmpty());

    // AMBE vocoder chip (otherwise the software vocoders)
    QString vocoder = "Vocoders: software";
    if (!ambe.isEmpty()) {
        QString err;
        if (AmbeChip *chip = AmbeChip::open(ambe, &err)) {
            vocoder = QString("AMBE %1 on %2").arg(chip->productId(), ambe);
            radio.logEvent("INFO", QString("AMBE chip %1 (%2) on %3").arg(chip->productId(), chip->version(), ambe));
        } else {
            radio.logEvent("ERROR", "AMBE chip: " + err + "; using software vocoders");
        }
    }

    // The touch screen. The radio runs without it, and it's picked up if it appears later.
    Nextion screen;
    QObject::connect(&screen, &Nextion::problem, &radio, [&radio](const QString &p) { radio.logEvent("ERROR", p); });
    QString err;
    if (screen.open(nextionDev, notThisPort, &err))
        radio.logEvent("INFO", QString("Touch screen %1 on %2").arg(screen.model(), screen.device()));
    else
        radio.logEvent("ERROR", "No touch screen found (" + err + "); still looking");
    TouchPanel panel(radio, screen);
    panel.setInfo(vocoder);

    err.clear();
    if (replay.isEmpty() && gpioPtt(panel, &err))
        radio.logEvent("INFO", QString("PTT button on GPIO %1").arg(kPttGpio));
    else if (replay.isEmpty())
        radio.logEvent("INFO", "No PTT button on GPIO: " + err);

    if (replay.isEmpty()) {   // the headset's call button ("Teams") toggles PTT
        auto *headset = new HeadsetButtons(&app);
        QObject::connect(headset, &HeadsetButtons::clicked, &panel, &TouchPanel::togglePtt);
        auto logDevices = [headset, &radio] {
            const QStringList d = headset->devices();
            radio.logEvent("INFO", d.isEmpty() ? QString("Headset call button: none found")
                                               : "Headset call button toggles PTT: " + d.join(", "));
        };
        QObject::connect(headset, &HeadsetButtons::devicesChanged, &radio, logDevices);
        logDevices();
    }
    if (replay.isEmpty()) radio.start();
    else radio.startReplay(replay);

    // Shut down from the menu: on the radio that powers the Pi off (S90dtrx stops this app on the
    // way; the screen shows "Shutting down" until the end of shutdown replaces it with "Safe to
    // unplug"). On a PC (not root) or in a replay it only quits the app.
    QObject::connect(&panel, &TouchPanel::shutdownRequested, &app, [&] {
        if (!replay.isEmpty() || ::geteuid() != 0) {
            QTimer::singleShot(1000, &app, &QCoreApplication::quit);
            return;
        }
        radio.shutdown();   // unlink from the networks and save the settings now
        screen.flush();
        if (!QProcess::startDetached("/sbin/poweroff", {})) {
            radio.logEvent("ERROR", "Shutdown: cannot run /sbin/poweroff");
            panel.message("Shutdown failed", "Unplug with care", 10000);
        }
    });

    quitOnSignals();
    QObject::connect(&app, &QCoreApplication::aboutToQuit, &radio, &Radio::shutdown);
    return QCoreApplication::exec();
}
