// Minimal driver harness for the cross-process smoke test.
//
// Connects a REAL PresonusProtocol to a REAL TheatricalPresonus bridge over
// OMB, calls the three wired setters, and exits. It asserts nothing itself --
// the assertions live in smoke.sh, which reads what the MOCK CONSOLE decoded
// at the far end of the chain.
//
// WHY THIS EXISTS, given the unit tests already pass:
// tests/test_presonus_protocol.cpp proves the driver speaks OMB to a stub
// written in this repo. It cannot prove the driver and the bridge AGREE --
// both sides were written from the same schema, by the same hand, and a
// shared misreading of that schema would satisfy both. This harness is the
// only thing in either repo that puts the two real implementations on one
// socket. If they disagree about a field name, a unit, or an ack, this is
// where it shows.
//
// Usage: omb_smoke_driver <host> <port> <channel>
// Exit:  0 on success, non-zero with a reason on stderr.

#include "protocol/MixerCapabilities.h"
#include "protocol/presonus/PresonusProtocol.h"

#include <QCoreApplication>
#include <QTimer>
#include <QtGlobal>

#include <cstdio>

using namespace OpenMix;

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);

    const QString host = argc > 1 ? QString::fromLatin1(argv[1]) : QStringLiteral("127.0.0.1");
    const int port = argc > 2 ? QString::fromLatin1(argv[2]).toInt() : omb::kDefaultPort;
    const int channel = argc > 3 ? QString::fromLatin1(argv[3]).toInt() : 9;

    PresonusProtocol driver(MixerCapabilities::forProtocolId("studiolive-32sx"));

    int exitCode = 0;
    QString firstError;

    // Any refusal is a failure of the smoke test. This is the signal that
    // carries "the bridge refused <op>: <code>", so a driver/server
    // disagreement about a field or a range surfaces here rather than being
    // silently absorbed.
    QObject::connect(&driver, &MixerProtocol::connectionError, &app,
                     [&firstError](const QString& e) {
                         if (firstError.isEmpty())
                             firstError = e;
                         std::fprintf(stderr, "driver error: %s\n", qPrintable(e));
                     });

    if (!driver.connect(host, port)) {
        std::fprintf(stderr, "connect() refused outright\n");
        return 2;
    }

    // Wait for the TWO-HOP Connected: OMB socket up AND the bridge reporting
    // the console link up. Deliberately not "socket connected" -- reporting
    // ready off a proxy signal is the mistake this project already paid for.
    QTimer deadline;
    deadline.setSingleShot(true);
    QObject::connect(&deadline, &QTimer::timeout, &app, [&] {
        std::fprintf(stderr, "timed out waiting for Connected (state=%d, status=%s)\n",
                     static_cast<int>(driver.connectionState()),
                     qPrintable(driver.connectionStatus()));
        exitCode = 3;
        app.quit();
    });
    deadline.start(15000);

    QTimer poll;
    poll.setInterval(50);
    QObject::connect(&poll, &QTimer::timeout, &app, [&] {
        if (driver.connectionState() != ConnectionState::Connected)
            return;
        poll.stop();
        deadline.stop();

        std::fprintf(stderr, "connected: %s\n", qPrintable(driver.connectionStatus()));

        // The three wired setters, in real units. -6.0 dB is chosen because it
        // is NOT a fixed point of any plausible wrong conversion: as a 0..1
        // wire value it would be nonsense, and through the console's fader
        // table it lands on a wire value distinct from the dB number. A value
        // like 0 dB would be far weaker evidence.
        driver.setChannelFaderDb(channel, -6.0);
        driver.setChannelMute(channel, true);
        driver.setChannelName(channel, QStringLiteral("SmokeTest"));

        // Give the bridge time to write to the console and answer. Any error
        // reply lands on connectionError above and fails the run.
        QTimer::singleShot(1200, &app, [&] {
            if (!firstError.isEmpty())
                exitCode = 4;
            app.quit();
        });
    });
    poll.start();

    app.exec();

    if (exitCode == 0)
        std::fprintf(stderr, "driver harness done, no errors reported\n");
    return exitCode;
}
