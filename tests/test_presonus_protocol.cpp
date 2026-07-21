#include "protocol/presonus/PresonusProtocol.h"
#include "protocol/presonus/omb_protocol.generated.h"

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
        QCOMPARE(QString::fromLatin1(OMB_SCHEMA_VERSION), QStringLiteral("1.0"));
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
