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

        // THE 24-GROUP PROOF. Bit 19 = DCA 20, which no X32 client can address
        // at all: the X32 protocol has 8 DCAs and there is no bit 19 in it.
        // This is the one thing the native driver does that the shim cannot,
        // so it is the acceptance test for the whole project premise.
        driver.setChannelDcaMask(channel, 1u << 19);
        driver.setDcaMute(20, true);
        driver.setDcaName(20, QStringLiteral("HighGroup"));

        // Re-push the IDENTICAL mask. The bridge diffs against its shadow, so
        // this must emit ZERO further writes -- both cue systems re-push the
        // full layout every cue, and the alternative is a per-cue flood.
        QTimer::singleShot(400, &app, [&, channel] {
            driver.setChannelDcaMask(channel, 1u << 19);

            // Then REMOVE the channel from the group. The slot must go to 0,
            // not stay stuck -- a swallowed removal is the accumulation bug
            // that put two actors on one fader.
            QTimer::singleShot(400, &app, [&, channel] {
                driver.setChannelDcaMask(channel, 0u);
            });
        });

        // --- Fat Channel: EQ band 2, the compressor, and the HPF ----------
        //
        // Q 4.873 is chosen because it is the CAP anchor: the shim's claims
        // table records ps.wire 0.8442 -> 4.873 [FW], and an operator read 4.87
        // off the console surface at that wire value. So the number smoke.sh
        // asserts at the far end traces to a hardware reading, not to our own
        // arithmetic.
        //
        // None of these are fixed points of a wrong conversion: -6 dB of EQ
        // gain, 2500 Hz, Q 4.873 and -24 dB of threshold all land on distinct
        // wire values, so a driver that normalised anything would be visible.
        driver.setChannelEqBand(channel, 2, true, 0, 2500.0, -6.0, 4.873);
        // A SECOND Q, on band 3, that actually discriminates the curve family.
        // At Q 4.873 the firmware skew and the old piecewise-log differ by
        // 0.0003 - they effectively cross there, so that value ties to the
        // console reading but cannot tell the two curves apart. At Q 0.5 they
        // differ by 0.125. Both assertions are needed; neither replaces the
        // other.
        driver.setChannelEqBand(channel, 3, true, 0, 1000.0, 0.0, 0.5);
        driver.setChannelEqOn(channel, true);
        driver.setChannelDynamics(channel, true, -24.0, 4.0, 10.0, 120.0, /*makeup=*/6.0);
        driver.setChannelHpf(channel, true, 80.0);

        // MUST PRODUCE NO CONSOLE WRITE: ch.gain is disputed (D-010, awaiting
        // an ears test) and comp makeup is uncalibrated. smoke.sh asserts the
        // absence of both at the console.
        driver.setChannelPreamp(channel, 30.0);

        // Scene recall. The bridge is started with SCENE_MAP mapping index 7;
        // index 99 is deliberately unmapped and must be REFUSED, not guessed.
        driver.recallScene(7);
        QTimer::singleShot(600, &app, [&] { driver.recallScene(99); });

        // Deliberately NOT sent: dca.fader. The bridge answers it
        // not_implemented because filtergroup volume has no established dB
        // law, and the driver does not fabricate a frame that is refused every
        // time. smoke.sh asserts no refusal appears in this run.

        // Give the bridge time to write to the console and answer. Any error
        // reply lands on connectionError above and fails the run.
        QTimer::singleShot(2600, &app, [&] {
            // One error is EXPECTED and required: scene index 99 is unmapped
            // and the bridge must refuse it. Anything else is a failure.
            if (!firstError.isEmpty() && !firstError.contains(QLatin1String("scene.recall")))
                exitCode = 4;
            if (firstError.isEmpty()) {
                std::fprintf(stderr, "expected a refusal for the unmapped scene index, got none\n");
                exitCode = 5;
            }
            app.quit();
        });
    });
    poll.start();

    app.exec();

    if (exitCode == 0)
        std::fprintf(stderr, "driver harness done, no errors reported\n");
    return exitCode;
}
