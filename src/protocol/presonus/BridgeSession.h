#pragma once

#include "omb_protocol.generated.h"

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QTcpSocket>
#include <QTimer>

namespace OpenMix {

// The OMB transport: one TCP socket to the bridge, newline-delimited JSON on
// it, the hello exchange, and symmetric liveness.
//
// This class knows the OMB protocol and NOTHING about PreSonus. No curves, no
// key names, no endianness, no wire normalisation. Values crossing it are real
// units (dB/Hz/ms) or booleans, named for their unit by the schema. If you ever
// need a PreSonus fact to finish a method here, that is a design error - the
// fact belongs in the bridge, and the protocol should carry whatever makes the
// fact unnecessary on this side.
//
// Every protocol constant comes from omb_protocol.generated.h, which is
// generated from the bridge repo's schema and vendored here. Do not edit it and
// do not restate its values: a literal 10099 or "hello" written by hand is a
// second copy of a fact with one owner, which is the failure mode the generator
// exists to prevent.
//
// Threading: none. This lives on the main Qt event loop, like every other
// driver - member QTimers and socket signals only.
class BridgeSession : public QObject {
    Q_OBJECT

  public:
    explicit BridgeSession(QObject* parent = nullptr);
    ~BridgeSession() override;

    // Opens the socket and starts the hello exchange. `host`/`port` address the
    // BRIDGE (normally 127.0.0.1:10099), never the console.
    void open(const QString& host, int port);
    void close();

    [[nodiscard]] bool isSocketConnected() const;

    // True once both sides have exchanged a compatible hello. A socket can be
    // connected while this is false.
    [[nodiscard]] bool helloComplete() const noexcept { return m_helloComplete; }

    // The bridge's view of the bridge<->console link, from ev.console. Starts
    // false and only becomes true on an explicit "up" - never inferred from our
    // own socket, which says nothing about the console.
    [[nodiscard]] bool consoleUp() const noexcept { return m_consoleUp; }

    [[nodiscard]] QString lastError() const { return m_lastError; }

    // Sends a frame, stamping in an id and returning it. Returns 0 if the
    // session is not ready, in which case NOTHING WAS SENT and the caller must
    // treat it as a drop -- see PresonusProtocol::sendSemantic.
    //
    // `detail` is remembered only so a later error naming this id can say what
    // it was about; it never goes on the wire.
    int sendRequest(const QString& op, QJsonObject fields = {}, const QString& detail = {});

    // Sends a frame with no id (events, ping/pong, hello).
    bool sendFrame(const QString& op, QJsonObject fields = {});

    void setAppIdentity(const QString& app, const QString& version);

    // Test seam. Defaults are omb::kPingIntervalMs / omb::kDeadAfterMs; a test
    // shortens them so the 6 s silence rule can be exercised without a test
    // suite that takes 6 s to run. Production code should never call this.
    void setLivenessIntervals(int pingMs, int deadMs);

    // Reconnect backoff, capped at omb::kReconnectMaxBackoffMs. Disabled by
    // default so a test does not race a reconnect against its own assertions.
    void setReconnectEnabled(bool enabled);

  signals:
    // A request this side sent was acknowledged. `op` is the op that was sent.
    void requestOk(int id, const QString& op);
    // A request this side sent was refused. `code` is an OMB error code.
    // NOT emitted for framing failures, which are not tied to a request.
    void requestFailed(int id, const QString& op, const QString& code, const QString& msg);

    // Both sides exchanged a compatible hello.
    void helloCompleted();
    // The peer's proto major differs from ours. The socket is already closing.
    void versionMismatch(int theirMajor, int ourMajor);
    // ev.console said the bridge<->console link changed.
    void consoleStateChanged(bool up);
    // Any frame that is not part of the session layer's own business.
    void frameReceived(const QJsonObject& frame);
    // The socket dropped, or DEAD_AFTER_MS elapsed with no traffic at all.
    void sessionLost(const QString& reason);
    void socketError(const QString& error);

  private slots:
    void onConnected();
    void onDisconnected();
    void onReadyRead();
    void onPingTimer();
    void onDeadTimer();
    void onReconnectTimer();

  private:
    void handleLine(const QByteArray& line);
    void handleFrame(const QJsonObject& frame);
    void sendHello();
    void failFatal(const char* code, const QString& detail);
    void noteTraffic();
    void resetSessionState();

    QTcpSocket m_socket;
    QByteArray m_rx;

    QString m_host;
    int m_port = omb::kDefaultPort;
    QString m_app = QStringLiteral("openmix-driver");
    QString m_appVersion = QStringLiteral(OMB_SCHEMA_VERSION);

    bool m_helloComplete = false;
    bool m_consoleUp = false;
    bool m_helloSent = false;
    QString m_lastError;

    // Requests awaiting ok/error, so a refusal can name what it refused.
    //
    // The schema makes ch.fader / ch.mute / ch.name REQUESTS: they carry an id
    // and the bridge answers ok or error. A driver that fires them and ignores
    // the reply looks identical to one that works, right up until the console
    // refuses something and nobody hears -- a cue that reports success and
    // moves nothing. Bounded below, because a bridge that stops replying must
    // not grow this without limit.
    struct Pending {
        QString op;
        QString detail;
    };
    QHash<int, Pending> m_pending;
    // Set by whoever initiates a teardown so onDisconnected() can report WHY,
    // rather than the generic "socket closed" it would otherwise fall back to.
    QString m_lossReason;
    // onDisconnected() runs at most once per connection - see its comment.
    bool m_disconnectHandled = true;
    int m_nextId = 1;

    QTimer m_pingTimer;
    QTimer m_deadTimer;
    int m_pingIntervalMs = omb::kPingIntervalMs;
    int m_deadAfterMs = omb::kDeadAfterMs;

    QTimer m_reconnectTimer;
    bool m_reconnectEnabled = false;
    int m_reconnectDelayMs = 1000;
};

} // namespace OpenMix
