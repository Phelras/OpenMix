#include "core/LevelDb.h"
#include "protocol/presonus/PresonusProtocol.h"
#include "protocol/presonus/omb_protocol.generated.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTcpServer>
#include <QTcpSocket>
#include <QtTest/QtTest>

using namespace OpenMix;

// A stub bridge: a QTcpServer that speaks just enough OMB to exercise the
// driver's session layer. It is deliberately NOT built from the driver's own
// code -- a fixture that shares an implementation with the thing it tests
// passes for the same reason the code is wrong. It writes literal JSON, so if
// the driver's framing or field names drift from the schema, this notices.
class StubBridge : public QObject {
    Q_OBJECT

  public:
    explicit StubBridge(QObject* parent = nullptr) : QObject(parent) {
        QObject::connect(&m_server, &QTcpServer::newConnection, this, [this] {
            m_client = m_server.nextPendingConnection();
            QObject::connect(m_client, &QTcpSocket::readyRead, this, &StubBridge::onReadyRead);
            emit clientArrived();
        });
    }

    bool listen() { return m_server.listen(QHostAddress::LocalHost, 0); }
    [[nodiscard]] int port() const { return m_server.serverPort(); }
    [[nodiscard]] QStringList opsSeen() const { return m_opsSeen; }

    // Every frame the driver sent, decoded from the wire by THIS side.
    //
    // Assertions read these, never a driver-side getter. A read-back asserts on
    // the value you just set and passes for free -- the shim caught exactly
    // that on volume, which the console does not echo, so a read-back there was
    // reading stale state and agreeing with itself.
    [[nodiscard]] QVector<QJsonObject> framesOf(const char* op) const {
        QVector<QJsonObject> out;
        for (const QJsonObject& f : m_frames)
            if (f.value(QString::fromLatin1(omb::field::kOp)).toString() == QLatin1String(op))
                out << f;
        return out;
    }
    void clearFrames() {
        m_frames.clear();
        m_opsSeen.clear();
    }
    // When true, every request that arrives is answered `ok`, as the real
    // bridge does. Off by default so existing tests see no extra traffic.
    bool ackRequests = false;
    [[nodiscard]] bool hasClient() const { return m_client != nullptr; }
    [[nodiscard]] bool clientStillOpen() const {
        return m_client && m_client->state() == QAbstractSocket::ConnectedState;
    }

    // The hello this stub answers with. Overridden to a wrong major in the
    // version-mismatch test.
    int helloMajor = OMB_PROTO_MAJOR;
    // When false, the stub never sends ev.console, so the driver must stay
    // Connecting -- that is the two-hop rule under test.
    bool announceConsoleUp = false;

    void sendRaw(const QByteArray& line) {
        if (m_client) {
            m_client->write(line);
            m_client->flush();
        }
    }

    void sendFrame(const QJsonObject& obj) {
        QByteArray line = QJsonDocument(obj).toJson(QJsonDocument::Compact);
        line.append('\n');
        sendRaw(line);
    }

    void sendConsoleUp() {
        QJsonObject f;
        f[QString::fromLatin1(omb::field::kOp)] = QString::fromLatin1(omb::kOpEvConsole);
        f[QString::fromLatin1(omb::field::kState)] =
            QString::fromLatin1(omb::evconsole_state::kUp);
        sendFrame(f);
    }

  signals:
    void clientArrived();
    void helloReceived();

  private slots:
    void onReadyRead() {
        m_rx.append(m_client->readAll());
        int nl;
        while ((nl = m_rx.indexOf('\n')) >= 0) {
            const QByteArray line = m_rx.left(nl);
            m_rx.remove(0, nl + 1);
            const QJsonObject o = QJsonDocument::fromJson(line).object();
            const QString op = o.value(QString::fromLatin1(omb::field::kOp)).toString();
            m_opsSeen << op;
            m_frames << o;

            if (ackRequests && o.contains(QString::fromLatin1(omb::field::kId)) &&
                op != QLatin1String(omb::kOpHello)) {
                QJsonObject ack;
                ack[QString::fromLatin1(omb::field::kOp)] = QString::fromLatin1(omb::kOpOk);
                ack[QString::fromLatin1(omb::field::kId)] =
                    o.value(QString::fromLatin1(omb::field::kId));
                sendFrame(ack);
            }

            if (op == QLatin1String(omb::kOpHello)) {
                QJsonObject reply;
                reply[QString::fromLatin1(omb::field::kOp)] =
                    QString::fromLatin1(omb::kOpHello);
                reply[QString::fromLatin1(omb::field::kProto)] = helloMajor;
                reply[QString::fromLatin1(omb::field::kProtoMinor)] = OMB_PROTO_MINOR;
                reply[QString::fromLatin1(omb::field::kApp)] = QStringLiteral("stub-bridge");
                reply[QString::fromLatin1(omb::field::kAppVersion)] = QStringLiteral("test");
                sendFrame(reply);
                if (announceConsoleUp)
                    sendConsoleUp();
                emit helloReceived();
            }
        }
    }

  private:
    QTcpServer m_server;
    QTcpSocket* m_client = nullptr;
    QByteArray m_rx;
    QStringList m_opsSeen;
    QVector<QJsonObject> m_frames;
};

class TestPresonusProtocol : public QObject {
    Q_OBJECT

  private slots:

    // -----------------------------------------------------------------------
    // Registration
    // -----------------------------------------------------------------------

    // WOULD FAIL IF: the capabilities entry were missing, or dcaCount fell back
    // to the 8 default. 24 is the reason this driver exists -- the 8-DCA ceiling
    // was the X32 protocol's, never OpenMix's, and a silent regression to 8
    // would make 16 of the console's groups unreachable while everything still
    // appeared to work.
    void capabilities_declare24Dcas() {
        const MixerCapabilities caps =
            MixerCapabilities::forProtocolId("studiolive-32sx");
        QCOMPARE(caps.dcaCount, 24);
        QCOMPARE(caps.type, ConsoleType::StudioLive32SX);
        QCOMPARE(caps.manufacturer, Manufacturer::PreSonus);
        QCOMPARE(caps.protocol, ProtocolType::BridgeTcp);
        QCOMPARE(caps.displayName, QStringLiteral("PreSonus StudioLive 32SX (bridge)"));
        QCOMPARE(caps.inputChannels, 32);
        QCOMPARE(caps.mixBuses, 16);
        // the BRIDGE's port. If this ever reads 53000 or 10023, someone has
        // confused the bridge with the console or with the X32 shim.
        QCOMPARE(caps.defaultPort, omb::kDefaultPort);
        QVERIFY(caps.isSupported());
        QCOMPARE(caps.manufacturerName(), QStringLiteral("PreSonus"));
    }

    // WOULD FAIL IF: the driver did not report parameter feedback, or its
    // capabilities() override returned the base class's Unknown default
    // instead of the entry it was constructed with. A driver reporting
    // supportsParameterFeedback()==false is treated by the core as
    // "assumed landed" rather than verified, so cue landing would stop being
    // checked -- silently.
    //
    // NOTE: ProtocolFactory is deliberately NOT linked into this test. It
    // includes every driver header, which pulls in liblo and the whole
    // protocol tree; that would make this target brittle across the upstream
    // rebases this fork depends on. The factory's PreSonus case is covered by
    // the app target compiling, and by the console appearing in the
    // connection panel.
    void driver_reportsItsOwnCapabilities() {
        PresonusProtocol driver(MixerCapabilities::forProtocolId("studiolive-32sx"));
        QCOMPARE(driver.capabilities().dcaCount, 24);
        QVERIFY(driver.supportsParameterFeedback());
        QCOMPARE(driver.connectionState(), ConnectionState::Disconnected);
        QVERIFY(!driver.isConnected());
    }

    // WOULD FAIL IF: the console appeared in allSupported() but not
    // forProtocolId(), or vice versa -- the connection panel builds its list
    // from one and looks up by the other, so a mismatch means an entry that
    // cannot be selected.
    //
    // SCOPE, STATED HONESTLY: this verifies the DATA the combo is built from,
    // not the rendered combo. populateProtocolCombo() also iterates a
    // hard-coded `const Manufacturer order[]`, and a manufacturer missing from
    // that array is dropped however complete its capabilities are (that is a
    // real trap -- DRIVER_SPEC claimed PreSonus would appear automatically and
    // it does not). Constructing a ConnectionPanel here would pull in
    // Application, Show and the discovery service, and re-implementing its
    // loop in the test would only test the copy. So: selectability is verified
    // by construction -- order[] contains PreSonus AND forManufacturer returns
    // a non-empty list -- and by looking at the built app, NOT by a test
    // reading a rendered combo. Do not later assume this slot saw the UI.
    void registration_roundTrips() {
        const QVector<MixerCapabilities> all = MixerCapabilities::allSupported();
        bool found = false;
        for (const MixerCapabilities& c : all)
            if (c.type == ConsoleType::StudioLive32SX)
                found = true;
        QVERIFY(found);
        QCOMPARE(MixerCapabilities::forProtocolId("studiolive-32sx").type,
                 ConsoleType::StudioLive32SX);
        QVERIFY(!MixerCapabilities::forManufacturer(Manufacturer::PreSonus).isEmpty());
    }

    // WOULD FAIL IF: the gate patch regressed to checking ProtocolType. The
    // driver's whole reason for existing is DCA sync on 24 groups, and the old
    // gate refused any protocol that was not OscUdp/Internal -- as a polite
    // dialog, not an error.
    void dcaSync_isEnabledForThisConsole() {
        QVERIFY(MixerCapabilities::forProtocolId("studiolive-32sx").supportsDcaSync);
        // and the flag still preserves the old behaviour elsewhere
        QVERIFY(MixerCapabilities::forProtocolId("x32").supportsDcaSync);
        QVERIFY(!MixerCapabilities::forProtocolId("sq7").supportsDcaSync);
    }

    // -----------------------------------------------------------------------
    // Signature traps. These are compile-time assertions in practice: if the
    // override signatures were wrong the file would not build. The runtime
    // assertion is about the VALUE, which is the part a compiler cannot catch.
    // -----------------------------------------------------------------------

    // WOULD FAIL IF: readChannelDcaMask returned 0 instead of nullopt while the
    // mask is unknown. The caller distinguishes "not yet known" from "member of
    // nothing"; collapsing them reads as "clear every membership", which drops
    // every actor out of their DCA on the next cue and looks like a working
    // sync while doing it.
    void dcaMask_unknownIsNulloptNotZero() {
        PresonusProtocol driver(MixerCapabilities::forProtocolId("studiolive-32sx"));
        const std::optional<quint32> ch = driver.readChannelDcaMask(1);
        const std::optional<quint32> bus = driver.readBusDcaMask(1);
        QVERIFY(!ch.has_value());
        QVERIFY(!bus.has_value());
        QVERIFY(ch != std::optional<quint32>(0u));
    }

    // -----------------------------------------------------------------------
    // Session lifecycle
    // -----------------------------------------------------------------------

    // THE CENTRAL TEST. WOULD FAIL IF: the driver reported Connected as soon as
    // the socket opened or the hello completed, instead of waiting for the
    // bridge to say the CONSOLE is up. That is not a hypothetical: the shim
    // once logged "connected" on receipt of a broadcast scan probe and anchored
    // a multi-hour investigation on a signal that meant nothing.
    void hello_reachesConnectedOnlyAfterConsoleUp() {
        StubBridge bridge;
        QVERIFY(bridge.listen());
        bridge.announceConsoleUp = false; // withheld on purpose

        PresonusProtocol driver(MixerCapabilities::forProtocolId("studiolive-32sx"));
        QSignalSpy connectedSpy(&driver, &MixerProtocol::connected);

        QVERIFY(driver.connect(QStringLiteral("127.0.0.1"), bridge.port()));

        QSignalSpy helloSpy(&bridge, &StubBridge::helloReceived);
        QVERIFY(helloSpy.wait(2000));

        QTRY_VERIFY(bridge.opsSeen().contains(QLatin1String(omb::kOpHello)));

        // Wait for the driver to process the bridge's hello REPLY. helloSpy
        // above fires bridge-side, the moment the stub reads our hello -- the
        // reply has not reached the driver yet, so asserting on driver state
        // here without waiting is a race (it failed exactly that way first
        // time round). The status string is the observable proof that the
        // driver got the reply and landed in the console-down branch.
        QTRY_VERIFY(driver.connectionStatus().contains(QStringLiteral("console down")));

        // Hello is done and the socket is healthy -- and it is STILL not
        // Connected, because the console has not been reported up.
        QCOMPARE(driver.connectionState(), ConnectionState::Connecting);
        QVERIFY(!driver.isConnected());
        QCOMPARE(connectedSpy.count(), 0);

        // Now the console comes up.
        bridge.sendConsoleUp();
        QTRY_COMPARE(driver.connectionState(), ConnectionState::Connected);
        QVERIFY(driver.isConnected());
        QCOMPARE(connectedSpy.count(), 1);
    }

    // WOULD FAIL IF: the driver accepted a peer speaking a different major, or
    // negotiated down. An incompatible peer must not get to send commands at a
    // console; the frames would parse and mean something else.
    void versionMismatch_isRefusedAndSocketCloses() {
        StubBridge bridge;
        QVERIFY(bridge.listen());
        bridge.helloMajor = OMB_PROTO_MAJOR + 1; // incompatible
        bridge.announceConsoleUp = true;         // would connect if not refused

        PresonusProtocol driver(MixerCapabilities::forProtocolId("studiolive-32sx"));
        QSignalSpy errorSpy(&driver, &MixerProtocol::connectionError);

        QVERIFY(driver.connect(QStringLiteral("127.0.0.1"), bridge.port()));

        QTRY_VERIFY(errorSpy.count() > 0);
        QVERIFY(!driver.isConnected());
        QVERIFY(driver.connectionState() != ConnectionState::Connected);
        // the socket must actually close, not merely be flagged bad
        QTRY_VERIFY(!bridge.clientStillOpen());
    }

    // WOULD FAIL IF: the liveness timer never fired, or only ran in one
    // direction. The X32 path's rule was one-directional -- OpenMix watched us
    // and we watched nobody -- so both ends could believe the link was fine
    // while one was already gone. That cost a session.
    //
    // The clock is driven by shortening the intervals, not by sleeping 6 s: the
    // production values come from the generated header and are asserted below,
    // so shortening them here cannot hide a wrong default.
    void silence_raisesConnectionLost() {
        // the contract this test is standing in for
        QCOMPARE(omb::kPingIntervalMs, 2000);
        QCOMPARE(omb::kDeadAfterMs, 6000);

        StubBridge bridge;
        QVERIFY(bridge.listen());
        bridge.announceConsoleUp = true;

        PresonusProtocol driver(MixerCapabilities::forProtocolId("studiolive-32sx"));
        driver.setLivenessIntervals(20, 150); // same ratio, 40x faster

        QSignalSpy lostSpy(&driver, &MixerProtocol::connectionLost);
        QVERIFY(driver.connect(QStringLiteral("127.0.0.1"), bridge.port()));
        QTRY_COMPARE(driver.connectionState(), ConnectionState::Connected);

        // The stub now goes silent: it answers nothing, not even our pings.
        // (It only ever replies to hello, so this needs no extra plumbing.)
        QTRY_VERIFY_WITH_TIMEOUT(lostSpy.count() > 0, 3000);
        QVERIFY(!driver.isConnected());

        // EXACTLY ONCE. This assertion was `> 0` and could not see that the
        // drop was being reported TWICE: abort() emits disconnected()
        // synchronously, and onDeadTimer() also called onDisconnected() by
        // hand, so the core would have seen two connectionLost signals per
        // drop -- and, once reconnect is enabled, two reconnects armed. Let
        // the loop settle first, so this pins the total rather than racing a
        // second emission that has not arrived yet.
        QTest::qWait(200);
        QCOMPARE(lostSpy.count(), 1);
    }

    // WOULD FAIL IF: a malformed line were skipped and parsing resumed. This is
    // loopback TCP -- it does not drop bytes, so corruption means a bug, and a
    // resync heuristic would hide the bug while executing whatever survived it.
    // One malformed packet must close the connection and must NOT crash.
    void malformedLine_closesConnectionWithoutCrashing() {
        StubBridge bridge;
        QVERIFY(bridge.listen());
        bridge.announceConsoleUp = true;

        PresonusProtocol driver(MixerCapabilities::forProtocolId("studiolive-32sx"));
        QVERIFY(driver.connect(QStringLiteral("127.0.0.1"), bridge.port()));
        QTRY_COMPARE(driver.connectionState(), ConnectionState::Connected);

        bridge.sendRaw(QByteArrayLiteral("{this is not json\n"));

        QTRY_VERIFY(!driver.isConnected());
        QVERIFY(driver.connectionState() != ConnectionState::Connected);
    }

    // WOULD FAIL IF: requestParameterAsync silently dropped its callback. The
    // DCA sync loop builds raw /ch/NN/grp/dca strings and dispatches them
    // through this path; a callback that never fires hangs that panel forever,
    // with no error anywhere.
    void requestParameterAsync_alwaysCallsBack() {
        PresonusProtocol driver(MixerCapabilities::forProtocolId("studiolive-32sx"));
        bool called = false;
        bool reportedSuccess = true;
        driver.requestParameterAsync(QStringLiteral("/ch/01/grp/dca"),
                                     [&](const QString&, const QVariant&, bool ok) {
                                         called = true;
                                         reportedSuccess = ok;
                                     });
        QVERIFY(called);
        // and it must report failure, not a fake success with an empty value
        QVERIFY(!reportedSuccess);
    }

    // REGRESSION. WOULD FAIL IF: either destructor guard is removed -- and it
    // would fail as a use-after-free, which is why this needs a sanitizer to
    // see reliably rather than a plain assertion.
    //
    // The bug: destroying a CONNECTED driver runs ~BridgeSession, whose
    // m_socket.abort() emitted disconnected() -> consoleStateChanged() ->
    // PresonusProtocol::updateState(), which read m_status. A session held by
    // value is destroyed AFTER the members declared beneath it, so m_status was
    // already freed. OpenMix deletes the driver on every disconnect, so this
    // was not a shutdown-only curiosity -- it was every disconnect.
    //
    // It presented as an intermittent SIGABRT *after* all 13 tests had printed
    // PASS, i.e. the suite reported success while the process was crashing.
    // Under ASan this slot is a hard failure; without ASan it is at least a
    // deterministic exercise of the path.
    void destroyingConnectedDriver_doesNotTouchFreedState() {
        StubBridge bridge;
        QVERIFY(bridge.listen());
        bridge.announceConsoleUp = true;

        {
            PresonusProtocol driver(MixerCapabilities::forProtocolId("studiolive-32sx"));
            QVERIFY(driver.connect(QStringLiteral("127.0.0.1"), bridge.port()));
            QTRY_COMPARE(driver.connectionState(), ConnectionState::Connected);
            // driver goes out of scope here, connected, exactly as it does when
            // OpenMix tears a driver down on disconnect
        }

        // Spin the loop so any signal the teardown queued would be delivered
        // into freed memory if the guards were gone.
        QTest::qWait(50);
        QVERIFY(true); // reaching here without a crash IS the assertion
    }

    // -----------------------------------------------------------------------
    // Semantic setters -> OMB frames
    // -----------------------------------------------------------------------
    // Every assertion below reads what the STUB decoded off the wire. None of
    // them read anything back off the driver.

    void faderSetter_sendsDbUnconverted() {
        StubBridge bridge;
        QVERIFY(bridge.listen());
        bridge.announceConsoleUp = true;
        bridge.ackRequests = true;

        PresonusProtocol driver(MixerCapabilities::forProtocolId("studiolive-32sx"));
        QVERIFY(driver.connect(QStringLiteral("127.0.0.1"), bridge.port()));
        QTRY_COMPARE(driver.connectionState(), ConnectionState::Connected);
        bridge.clearFrames();

        driver.setChannelFaderDb(9, -6.0);

        // EXACTLY ONE frame, not "at least one". A setter that emitted a frame
        // per property, or retried, would pass a >= check and flood a console.
        QTRY_COMPARE(bridge.framesOf(omb::kOpChFader).size(), 1);
        const QJsonObject f = bridge.framesOf(omb::kOpChFader).first();

        // WOULD FAIL IF: the setter were still the logging stub (zero frames),
        // or sent the op under a hand-typed name that drifted from the header.
        QCOMPARE(f.value(QString::fromLatin1(omb::field::kCh)).toInt(), 9);

        // THE ASSERTION THIS TASK EXISTS FOR. dB crosses UNCONVERTED.
        //
        // WOULD FAIL IF: the driver applied any taper or normalisation. -6 dB
        // as an X32-style 0..1 wire value is ~0.4; through the console's fader
        // table it is ~0.56; either would be a plausible-looking number here
        // and both are wrong. The driver must contain no curve at all, and
        // this is the check that says so.
        QCOMPARE(f.value(QString::fromLatin1(omb::field::kLevelDb)).toDouble(), -6.0);

        // Requests carry an id -- the schema makes ch.fader a request and the
        // bridge answers ok. WOULD FAIL IF: sent as a fire-and-forget frame,
        // in which case the bridge's reply would never be matched to anything
        // and a refusal would be invisible.
        QVERIFY(f.contains(QString::fromLatin1(omb::field::kId)));
    }

    // WOULD FAIL IF: -inf were stringified ("-inf"), clamped to the console's
    // -84 table floor, or dropped. -84 means "nearly out"; the sentinel means
    // silence, and a cue that fades to -inf must land on silence exactly.
    void faderSetter_negInfTravelsAsTheSentinel() {
        StubBridge bridge;
        QVERIFY(bridge.listen());
        bridge.announceConsoleUp = true;
        bridge.ackRequests = true;

        PresonusProtocol driver(MixerCapabilities::forProtocolId("studiolive-32sx"));
        QVERIFY(driver.connect(QStringLiteral("127.0.0.1"), bridge.port()));
        QTRY_COMPARE(driver.connectionState(), ConnectionState::Connected);
        bridge.clearFrames();

        driver.setChannelFaderDb(3, NEG_INF_DB);

        QTRY_COMPARE(bridge.framesOf(omb::kOpChFader).size(), 1);
        const QJsonValue v =
            bridge.framesOf(omb::kOpChFader).first().value(QString::fromLatin1(omb::field::kLevelDb));
        QVERIFY2(v.isDouble(), "levelDb must be a JSON number, never a string sentinel");
        QCOMPARE(v.toDouble(), omb::kNegInfDb);
        QCOMPARE(v.toDouble(), NEG_INF_DB); // header and LevelDb.h agree
    }

    // WOULD FAIL IF: the boolean were inverted (X32's /mix/on is 1 = UNMUTED,
    // and conflating the two mutes on unmute -- the exact latent bug the shim
    // shipped once), or sent as an int/string rather than a JSON bool.
    void muteSetter_sendsBoolNotInverted() {
        StubBridge bridge;
        QVERIFY(bridge.listen());
        bridge.announceConsoleUp = true;
        bridge.ackRequests = true;

        PresonusProtocol driver(MixerCapabilities::forProtocolId("studiolive-32sx"));
        QVERIFY(driver.connect(QStringLiteral("127.0.0.1"), bridge.port()));
        QTRY_COMPARE(driver.connectionState(), ConnectionState::Connected);
        bridge.clearFrames();

        driver.setChannelMute(4, true);
        QTRY_COMPARE(bridge.framesOf(omb::kOpChMute).size(), 1);
        QJsonObject f = bridge.framesOf(omb::kOpChMute).first();
        QCOMPARE(f.value(QString::fromLatin1(omb::field::kCh)).toInt(), 4);
        const QJsonValue muted = f.value(QString::fromLatin1(omb::field::kMuted));
        QVERIFY2(muted.isBool(), "muted must be a JSON bool");
        QCOMPARE(muted.toBool(), true);

        bridge.clearFrames();
        driver.setChannelMute(4, false);
        QTRY_COMPARE(bridge.framesOf(omb::kOpChMute).size(), 1);
        QCOMPARE(bridge.framesOf(omb::kOpChMute)
                     .first()
                     .value(QString::fromLatin1(omb::field::kMuted))
                     .toBool(),
                 false);
    }

    // WOULD FAIL IF: the driver truncated, escaped, or -- worst -- tried to
    // pick a console key. Which key a name lands on (`username`, not `name`)
    // is a PreSonus fact and must not appear on this side at all.
    void nameSetter_sendsStringVerbatim() {
        StubBridge bridge;
        QVERIFY(bridge.listen());
        bridge.announceConsoleUp = true;
        bridge.ackRequests = true;

        PresonusProtocol driver(MixerCapabilities::forProtocolId("studiolive-32sx"));
        QVERIFY(driver.connect(QStringLiteral("127.0.0.1"), bridge.port()));
        QTRY_COMPARE(driver.connectionState(), ConnectionState::Connected);
        bridge.clearFrames();

        driver.setChannelName(12, QStringLiteral("Wayne"));
        QTRY_COMPARE(bridge.framesOf(omb::kOpChName).size(), 1);
        const QJsonObject f = bridge.framesOf(omb::kOpChName).first();
        QCOMPARE(f.value(QString::fromLatin1(omb::field::kCh)).toInt(), 12);
        QCOMPARE(f.value(QString::fromLatin1(omb::field::kName)).toString(),
                 QStringLiteral("Wayne"));
    }

    // WOULD FAIL IF: an unwired setter quietly sent something. Wiring a setter
    // whose server op answers `not_implemented` would be testing a guaranteed
    // error path and calling it success -- so the ones still stubbed must emit
    // NOTHING, and this is what says so.
    void unwiredSetters_sendNothing() {
        StubBridge bridge;
        QVERIFY(bridge.listen());
        bridge.announceConsoleUp = true;
        bridge.ackRequests = true;

        PresonusProtocol driver(MixerCapabilities::forProtocolId("studiolive-32sx"));
        QVERIFY(driver.connect(QStringLiteral("127.0.0.1"), bridge.port()));
        QTRY_COMPARE(driver.connectionState(), ConnectionState::Connected);
        bridge.clearFrames();

        // ch.gain is the DISPUTED one (shim D-010, awaiting an ears test):
        // whether an X32-style trim lands on `digitalgain` or `preampgain` is
        // unsettled, and those are different concepts. Sending nothing is the
        // point.
        driver.setChannelPreamp(1, 30.0);
        driver.setBusDcaMask(1, 0x3);
        QTest::qWait(150);

        QCOMPARE(bridge.framesOf(omb::kOpChGain).size(), 0);
        QCOMPARE(bridge.framesOf(omb::kOpDcaFader).size(), 0);
    }

    // WOULD FAIL IF: the driver resolved scene indices itself. The index ->
    // (project, scene) map is VENUE CONFIG and lives bridge-side; this side
    // sends only the integer. A driver that carried a map would be a second
    // place to configure a show.
    void sceneRecall_sendsBareIndex() {
        StubBridge bridge;
        QVERIFY(bridge.listen());
        bridge.announceConsoleUp = true;
        bridge.ackRequests = true;

        PresonusProtocol driver(MixerCapabilities::forProtocolId("studiolive-32sx"));
        QVERIFY(driver.connect(QStringLiteral("127.0.0.1"), bridge.port()));
        QTRY_COMPARE(driver.connectionState(), ConnectionState::Connected);
        bridge.clearFrames();

        driver.recallScene(4);
        QTRY_COMPARE(bridge.framesOf(omb::kOpSceneRecall).size(), 1);
        QCOMPARE(bridge.framesOf(omb::kOpSceneRecall)
                     .first()
                     .value(QString::fromLatin1(omb::field::kIndex))
                     .toInt(),
                 4);
    }

    // Metering: subscribe on connect, and turn ev.meters into channelMeter.
    //
    // WOULD FAIL IF: the driver never subscribed (no meters at all, and the
    // core's dead-mic detection silently stops working), or if it mis-indexed
    // the array. Index 0 is channel 1; an off-by-one here would attribute every
    // level to the wrong strip, which looks plausible and is wrong everywhere.
    void meters_subscribeOnConnectAndReemit() {
        StubBridge bridge;
        QVERIFY(bridge.listen());
        bridge.announceConsoleUp = true;
        bridge.ackRequests = true;

        PresonusProtocol driver(MixerCapabilities::forProtocolId("studiolive-32sx"));
        QSignalSpy meterSpy(&driver, &MixerProtocol::channelMeter);
        QVERIFY(driver.connect(QStringLiteral("127.0.0.1"), bridge.port()));
        QTRY_COMPARE(driver.connectionState(), ConnectionState::Connected);

        // It subscribes itself - the core never calls a "start meters" method.
        QTRY_COMPARE(bridge.framesOf(omb::kOpMetersSub).size(), 1);
        QCOMPARE(bridge.framesOf(omb::kOpMetersSub)
                     .first()
                     .value(QString::fromLatin1(omb::field::kRateMs))
                     .toInt(),
                 omb::kMeterDefaultRateMs);

        QJsonObject ev;
        ev[QString::fromLatin1(omb::field::kOp)] = QString::fromLatin1(omb::kOpEvMeters);
        ev[QString::fromLatin1(omb::field::kLevels)] = QJsonArray{0.0, 0.25, 0.5};
        bridge.sendFrame(ev);

        QTRY_COMPARE(meterSpy.count(), 3);
        // index 0 -> channel 1, exact values, not "some meters arrived".
        QCOMPARE(meterSpy.at(0).at(0).toInt(), 1);
        QCOMPARE(meterSpy.at(1).at(0).toInt(), 2);
        QCOMPARE(meterSpy.at(1).at(1).toFloat(), 0.25f);
        QCOMPARE(meterSpy.at(2).at(0).toInt(), 3);
        QCOMPARE(meterSpy.at(2).at(1).toFloat(), 0.5f);
    }

    // The four Fat Channel setters, real units on the wire.
    //
    // WOULD FAIL IF: the driver converted anything. -6 dB of EQ gain as a 0..1
    // value is ~0.3; 2500 Hz through the console's log sweep is ~0.68; Q 4.16
    // through the skew is ~0.25. Every one of those is a plausible-looking
    // number here and every one is wrong - the curves belong to the bridge.
    void fatChannelSetters_sendRealUnits() {
        StubBridge bridge;
        QVERIFY(bridge.listen());
        bridge.announceConsoleUp = true;
        bridge.ackRequests = true;

        PresonusProtocol driver(MixerCapabilities::forProtocolId("studiolive-32sx"));
        QVERIFY(driver.connect(QStringLiteral("127.0.0.1"), bridge.port()));
        QTRY_COMPARE(driver.connectionState(), ConnectionState::Connected);
        bridge.clearFrames();

        driver.setChannelEqBand(9, 2, true, 3, 2500.0, -6.0, 4.16);
        QTRY_COMPARE(bridge.framesOf(omb::kOpChEqBand).size(), 1);
        QJsonObject b = bridge.framesOf(omb::kOpChEqBand).first();
        QCOMPARE(b.value(QString::fromLatin1(omb::field::kCh)).toInt(), 9);
        QCOMPARE(b.value(QString::fromLatin1(omb::field::kBand)).toInt(), 2);
        QCOMPARE(b.value(QString::fromLatin1(omb::field::kFreqHz)).toDouble(), 2500.0);
        QCOMPARE(b.value(QString::fromLatin1(omb::field::kGainDb)).toDouble(), -6.0);
        QCOMPARE(b.value(QString::fromLatin1(omb::field::kQ)).toDouble(), 4.16);
        QCOMPARE(b.value(QString::fromLatin1(omb::field::kType)).toInt(), 3);
        // `on` must be CARRIED, not dropped. The bridge refuses on:false rather
        // than applying freq/gain/q around it; dropping it here would silently
        // turn every bypass into a boost.
        QVERIFY(b.value(QString::fromLatin1(omb::field::kOn)).isBool());
        QCOMPARE(b.value(QString::fromLatin1(omb::field::kOn)).toBool(), true);

        bridge.clearFrames();
        driver.setChannelEqOn(9, false);
        QTRY_COMPARE(bridge.framesOf(omb::kOpChEqOn).size(), 1);
        QCOMPARE(bridge.framesOf(omb::kOpChEqOn).first()
                     .value(QString::fromLatin1(omb::field::kOn)).toBool(), false);

        bridge.clearFrames();
        driver.setChannelHpf(9, true, 80.0);
        QTRY_COMPARE(bridge.framesOf(omb::kOpChHpf).size(), 1);
        QJsonObject h = bridge.framesOf(omb::kOpChHpf).first();
        QCOMPARE(h.value(QString::fromLatin1(omb::field::kFreqHz)).toDouble(), 80.0);
        QCOMPARE(h.value(QString::fromLatin1(omb::field::kOn)).toBool(), true);
    }

    // MAKEUP MUST NOT BE ON THE WIRE.
    //
    // The console's makeup domain has never been calibrated - the X32 side maps
    // it onto an ASSUMED 0..24 dB and says so in its own comment. Makeup MOVES
    // LEVEL, so a wrong one is audible on a live channel, unlike a wrong band
    // type which is only a different shape.
    //
    // WOULD FAIL IF: someone "completed" the dyn block by adding makeupDb.
    // The bridge would drop it either way, but a frame carrying a value nobody
    // applies invites the reading that it landed.
    void dynSetter_sendsEverythingExceptMakeup() {
        StubBridge bridge;
        QVERIFY(bridge.listen());
        bridge.announceConsoleUp = true;
        bridge.ackRequests = true;

        PresonusProtocol driver(MixerCapabilities::forProtocolId("studiolive-32sx"));
        QVERIFY(driver.connect(QStringLiteral("127.0.0.1"), bridge.port()));
        QTRY_COMPARE(driver.connectionState(), ConnectionState::Connected);
        bridge.clearFrames();

        driver.setChannelDynamics(9, true, -24.0, 4.0, 10.0, 120.0, /*makeupDb=*/6.0);
        QTRY_COMPARE(bridge.framesOf(omb::kOpChDyn).size(), 1);
        QJsonObject d = bridge.framesOf(omb::kOpChDyn).first();
        QCOMPARE(d.value(QString::fromLatin1(omb::field::kCh)).toInt(), 9);
        QCOMPARE(d.value(QString::fromLatin1(omb::field::kOn)).toBool(), true);
        QCOMPARE(d.value(QString::fromLatin1(omb::field::kThresholdDb)).toDouble(), -24.0);
        QCOMPARE(d.value(QString::fromLatin1(omb::field::kRatio)).toDouble(), 4.0);
        QCOMPARE(d.value(QString::fromLatin1(omb::field::kAttackMs)).toDouble(), 10.0);
        QCOMPARE(d.value(QString::fromLatin1(omb::field::kReleaseMs)).toDouble(), 120.0);

        // The whole point of this slot.
        QVERIFY2(!d.contains(QString::fromLatin1(omb::field::kMakeupDb)),
                 "makeupDb must not be sent - the console's makeup domain is uncalibrated");
    }



    // dca.fader IS THE ONE DCA OP THAT MUST STAY SILENT, and this is the
    // assertion that keeps it that way.
    //
    // filtergroup volume has no established dB law -- the console's `volume`
    // param appears three times with different ranges and the line-channel
    // fader table does not transfer to a group. The bridge answers dca.fader
    // with not_implemented, so a frame here would be refused on EVERY call.
    //
    // WOULD FAIL IF: someone "completed" the DCA surface by wiring the fader
    // alongside mask/mute/name. That would fill the log with routine refusals,
    // make a REAL refusal indistinguishable from the background noise, and
    // dress an open question up as a working feature -- which is how the gain
    // trap got in twice.
    void dcaFader_sendsNothingWhileTheLawIsUnknown() {
        StubBridge bridge;
        QVERIFY(bridge.listen());
        bridge.announceConsoleUp = true;
        bridge.ackRequests = true;

        PresonusProtocol driver(MixerCapabilities::forProtocolId("studiolive-32sx"));
        QVERIFY(driver.connect(QStringLiteral("127.0.0.1"), bridge.port()));
        QTRY_COMPARE(driver.connectionState(), ConnectionState::Connected);
        bridge.clearFrames();

        driver.setDcaFaderDb(1, 0.0);
        driver.setDcaFaderDb(20, -6.0);
        QTest::qWait(150);
        QCOMPARE(bridge.framesOf(omb::kOpDcaFader).size(), 0);
    }

    // THE 24-GROUP PROOF, at the frame level. DCA 20 is unreachable by any X32
    // client -- 8 DCAs, bit 19 does not exist in that protocol -- so this is
    // the single thing the native driver does that the shim cannot.
    //
    // WOULD FAIL IF: the mask were truncated to 8 bits anywhere on this side,
    // or sent as a signed value that mangled the high bits. Both would look
    // like "member of a different set of groups", which is silent and wrong.
    void dcaMask_carriesAllTwentyFourBits() {
        StubBridge bridge;
        QVERIFY(bridge.listen());
        bridge.announceConsoleUp = true;
        bridge.ackRequests = true;

        PresonusProtocol driver(MixerCapabilities::forProtocolId("studiolive-32sx"));
        QVERIFY(driver.connect(QStringLiteral("127.0.0.1"), bridge.port()));
        QTRY_COMPARE(driver.connectionState(), ConnectionState::Connected);
        bridge.clearFrames();

        // bit 19 = DCA 20. Nothing in the X32 protocol can express this.
        driver.setChannelDcaMask(7, 1u << 19);
        QTRY_COMPARE(bridge.framesOf(omb::kOpDcaMask).size(), 1);
        QJsonObject f = bridge.framesOf(omb::kOpDcaMask).first();
        QCOMPARE(f.value(QString::fromLatin1(omb::field::kCh)).toInt(), 7);
        QCOMPARE(static_cast<quint32>(
                     f.value(QString::fromLatin1(omb::field::kMask)).toDouble()),
                 1u << 19);

        // And the full 24-bit width survives, top bit included.
        bridge.clearFrames();
        driver.setChannelDcaMask(7, 0xFFFFFFu);
        QTRY_COMPARE(bridge.framesOf(omb::kOpDcaMask).size(), 1);
        QCOMPARE(static_cast<quint32>(bridge.framesOf(omb::kOpDcaMask)
                                          .first()
                                          .value(QString::fromLatin1(omb::field::kMask))
                                          .toDouble()),
                 0xFFFFFFu);
    }

    // WOULD FAIL IF: the setDca* overrides were dropped and the base class
    // fired instead -- its defaults emit X32-flavoured /dca/N/... RAW paths
    // (MixerProtocol.cpp:23-31), which this bridge does not map, so the DCA
    // would silently never move.
    void dcaMuteAndName_sendTheirOwnOps() {
        StubBridge bridge;
        QVERIFY(bridge.listen());
        bridge.announceConsoleUp = true;
        bridge.ackRequests = true;

        PresonusProtocol driver(MixerCapabilities::forProtocolId("studiolive-32sx"));
        QVERIFY(driver.connect(QStringLiteral("127.0.0.1"), bridge.port()));
        QTRY_COMPARE(driver.connectionState(), ConnectionState::Connected);
        bridge.clearFrames();

        driver.setDcaMute(20, true);
        QTRY_COMPARE(bridge.framesOf(omb::kOpDcaMute).size(), 1);
        QJsonObject m = bridge.framesOf(omb::kOpDcaMute).first();
        QCOMPARE(m.value(QString::fromLatin1(omb::field::kDca)).toInt(), 20);
        QVERIFY(m.value(QString::fromLatin1(omb::field::kMuted)).isBool());
        QCOMPARE(m.value(QString::fromLatin1(omb::field::kMuted)).toBool(), true);

        bridge.clearFrames();
        driver.setDcaName(20, QStringLiteral("Ensemble"));
        QTRY_COMPARE(bridge.framesOf(omb::kOpDcaName).size(), 1);
        QJsonObject n = bridge.framesOf(omb::kOpDcaName).first();
        QCOMPARE(n.value(QString::fromLatin1(omb::field::kDca)).toInt(), 20);
        QCOMPARE(n.value(QString::fromLatin1(omb::field::kName)).toString(),
                 QStringLiteral("Ensemble"));

        // No raw /dca/... path escaped alongside them.
        QCOMPARE(bridge.framesOf(omb::kOpRawSet).size(), 0);
    }

    // readChannelDcaMask must say UNKNOWN until something tells it otherwise,
    // and the sync path must actually populate it.
    //
    // WOULD FAIL IF: nullopt were collapsed to 0. The caller distinguishes
    // "not yet known" from "member of nothing"; conflating them reads as
    // "clear every membership" and drops every actor out of their DCA.
    void dcaMaskRead_isNulloptUntilAnswered() {
        StubBridge bridge;
        QVERIFY(bridge.listen());
        bridge.announceConsoleUp = true;

        PresonusProtocol driver(MixerCapabilities::forProtocolId("studiolive-32sx"));
        QVERIFY(driver.connect(QStringLiteral("127.0.0.1"), bridge.port()));
        QTRY_COMPARE(driver.connectionState(), ConnectionState::Connected);

        const std::optional<quint32> before = driver.readChannelDcaMask(7);
        QVERIFY(!before.has_value());
        QVERIFY(before != std::optional<quint32>(0u));

        // The panel's real path: a raw /ch/NN/grp/dca GET through
        // requestParameterAsync, answered with a `value` frame.
        bridge.clearFrames();
        bool called = false;
        QVariant got;
        driver.requestParameterAsync(QStringLiteral("/ch/07/grp/dca"),
                                     [&](const QString&, const QVariant& v, bool okFlag) {
                                         called = true;
                                         if (okFlag)
                                             got = v;
                                     });
        QTRY_COMPARE(bridge.framesOf(omb::kOpStateGet).size(), 1);
        const int reqId = bridge.framesOf(omb::kOpStateGet)
                              .first()
                              .value(QString::fromLatin1(omb::field::kId))
                              .toInt();

        QJsonObject val;
        val[QString::fromLatin1(omb::field::kOp)] = QString::fromLatin1(omb::kOpValue);
        val[QString::fromLatin1(omb::field::kId)] = reqId;
        val[QString::fromLatin1(omb::field::kPath)] = QStringLiteral("/ch/07/grp/dca");
        val[QString::fromLatin1(omb::field::kValue)] = static_cast<qint64>(1u << 19);
        bridge.sendFrame(val);

        QTRY_VERIFY(called);
        QCOMPARE(got.toUInt(), 1u << 19);

        const std::optional<quint32> after = driver.readChannelDcaMask(7);
        QVERIFY(after.has_value());
        QCOMPARE(*after, 1u << 19); // DCA 20, read back through the panel's path
    }



    // A SETTER BEFORE CONNECT. Documented decision: reject and log, never
    // queue -- a queued fader move replayed at an arbitrary later moment moves
    // a live fader when nobody asked.
    //
    // WOULD FAIL IF: the setter dereferenced a socket that does not exist
    // (abort), or silently buffered (the frame would appear after connect,
    // which the second half of this test rules out).
    //
    // RUN THIS UNDER ASan. The last session shipped a teardown use-after-free
    // that printed PASS on every test and then aborted; a setter on an
    // unconnected driver is exactly the lifetime-touching path that hides one.
    void setterBeforeConnect_isRejectedNotQueued() {
        PresonusProtocol driver(MixerCapabilities::forProtocolId("studiolive-32sx"));
        QCOMPARE(driver.connectionState(), ConnectionState::Disconnected);

        // Must not crash, must not hang.
        driver.setChannelFaderDb(9, -6.0);
        driver.setChannelMute(9, true);
        driver.setChannelName(9, QStringLiteral("Ghost"));
        QCOMPARE(driver.connectionState(), ConnectionState::Disconnected);

        // Now connect, and prove nothing was held back and replayed.
        StubBridge bridge;
        QVERIFY(bridge.listen());
        bridge.announceConsoleUp = true;
        bridge.ackRequests = true;
        QVERIFY(driver.connect(QStringLiteral("127.0.0.1"), bridge.port()));
        QTRY_COMPARE(driver.connectionState(), ConnectionState::Connected);
        QTest::qWait(200);

        QCOMPARE(bridge.framesOf(omb::kOpChFader).size(), 0);
        QCOMPARE(bridge.framesOf(omb::kOpChMute).size(), 0);
        QCOMPARE(bridge.framesOf(omb::kOpChName).size(), 0);
    }

    // A refused request must reach the application, not vanish into stderr.
    //
    // WOULD FAIL IF: the driver ignored `error` replies -- which it did until
    // this task. That is invisible in every other test: a driver that fires
    // and forgets looks identical to one that works, until the console refuses
    // something and nobody hears.
    void refusedRequest_surfacesToTheApplication() {
        StubBridge bridge;
        QVERIFY(bridge.listen());
        bridge.announceConsoleUp = true;
        bridge.ackRequests = false; // we answer by hand, with an error

        PresonusProtocol driver(MixerCapabilities::forProtocolId("studiolive-32sx"));
        QSignalSpy errSpy(&driver, &MixerProtocol::connectionError);
        QVERIFY(driver.connect(QStringLiteral("127.0.0.1"), bridge.port()));
        QTRY_COMPARE(driver.connectionState(), ConnectionState::Connected);
        bridge.clearFrames();

        driver.setChannelFaderDb(99, 0.0); // out of range for a 32-channel desk
        QTRY_COMPARE(bridge.framesOf(omb::kOpChFader).size(), 1);
        const int id = bridge.framesOf(omb::kOpChFader)
                           .first()
                           .value(QString::fromLatin1(omb::field::kId))
                           .toInt();

        QJsonObject err;
        err[QString::fromLatin1(omb::field::kOp)] = QString::fromLatin1(omb::kOpError);
        err[QString::fromLatin1(omb::field::kId)] = id;
        err[QString::fromLatin1(omb::field::kCode)] =
            QString::fromLatin1(omb::kErrOutOfRange);
        err[QString::fromLatin1(omb::field::kMsg)] = QStringLiteral("ch.fader.ch 99 outside 1..32");
        bridge.sendFrame(err);

        QTRY_COMPARE(errSpy.count(), 1);
        const QString text = errSpy.first().first().toString();
        QVERIFY2(text.contains(QLatin1String(omb::kOpChFader)),
                 "the surfaced error must name the op that was refused");
        QVERIFY2(text.contains(QLatin1String(omb::kErrOutOfRange)),
                 "the surfaced error must carry the OMB error code");
    }

    // -----------------------------------------------------------------------
    // NEGATIVE CONTROL
    // -----------------------------------------------------------------------
    // Everything above asserts the code is right. This one asserts the SUITE
    // can tell -- it pins the exact values that make the other tests
    // meaningful. Revert the driver's two-hop rule (report Connected on hello)
    // and hello_reachesConnectedOnlyAfterConsoleUp fails; revert the caps entry
    // to a default dcaCount and capabilities_declare24Dcas fails; point the
    // driver at a hand-typed port and capabilities_declare24Dcas fails here.
    //
    // The generated header is vendored from the bridge repo and must not be
    // edited locally. If someone does edit it, these constants move and this
    // test says so -- which is the whole reason the version rides in the hello
    // frame as well.
    void generatedHeader_isTheSingleSourceOfConstants() {
        QCOMPARE(OMB_PROTO_MAJOR, 1);
        QCOMPARE(QString::fromLatin1(OMB_SCHEMA_VERSION), QStringLiteral("1.2"));
        QCOMPARE(omb::kDefaultPort, 10099);
        QCOMPARE(omb::kDcaGroups, 24);
        QCOMPARE(omb::kInputChannels, 32);
        // -inf is a NUMBER, not the string "-inf": JSON cannot carry an
        // infinity, and a string sentinel would put an encoding decision back
        // inside this driver, which is the one thing it must not hold.
        QCOMPARE(omb::kNegInfDb, -999.0);
        QVERIFY(omb::isNegInfDb(omb::kNegInfDb));
        QVERIFY(omb::isNegInfDb(omb::kMinDb));
        QVERIFY(!omb::isNegInfDb(0.0));
        // the capabilities entry must agree with the header, not restate it
        QCOMPARE(MixerCapabilities::forProtocolId("studiolive-32sx").dcaCount, omb::kDcaGroups);
        QCOMPARE(MixerCapabilities::forProtocolId("studiolive-32sx").inputChannels,
                 omb::kInputChannels);
    }
};

QTEST_MAIN(TestPresonusProtocol)
#include "test_presonus_protocol.moc"
