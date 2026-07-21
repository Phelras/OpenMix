#include "BridgeSession.h"

#include <QJsonDocument>
#include <QJsonValue>
#include <QtGlobal>

namespace OpenMix {

BridgeSession::BridgeSession(QObject* parent) : QObject(parent) {
    m_pingTimer.setInterval(m_pingIntervalMs);
    m_deadTimer.setInterval(m_deadAfterMs);
    m_deadTimer.setSingleShot(true);
    m_reconnectTimer.setSingleShot(true);

    QObject::connect(&m_socket, &QTcpSocket::connected, this, &BridgeSession::onConnected);
    QObject::connect(&m_socket, &QTcpSocket::disconnected, this, &BridgeSession::onDisconnected);
    QObject::connect(&m_socket, &QTcpSocket::readyRead, this, &BridgeSession::onReadyRead);
    QObject::connect(&m_socket, &QTcpSocket::errorOccurred, this,
                     [this](QAbstractSocket::SocketError) {
                         m_lastError = m_socket.errorString();
                         emit socketError(m_lastError);
                     });

    QObject::connect(&m_pingTimer, &QTimer::timeout, this, &BridgeSession::onPingTimer);
    QObject::connect(&m_deadTimer, &QTimer::timeout, this, &BridgeSession::onDeadTimer);
    QObject::connect(&m_reconnectTimer, &QTimer::timeout, this, &BridgeSession::onReconnectTimer);
}

BridgeSession::~BridgeSession() {
    // DESTRUCTION MUST NOT EMIT. Sever the socket's signals before touching it.
    //
    // Without this, abort() below emits disconnected() -> onDisconnected() ->
    // consoleStateChanged() -> the owner's slot -> PresonusProtocol::
    // updateState(), which reads members that are ALREADY DESTROYED: a session
    // held by value is destroyed after the members declared beneath it, so the
    // driver's m_status string is gone by the time this runs. Found by
    // AddressSanitizer as a heap-use-after-free; it presented as an
    // intermittent SIGABRT after every test had already reported PASS, which is
    // the worst way for it to present.
    //
    // OpenMix deletes the driver on disconnect, so this path runs on every
    // single disconnect, not only at shutdown.
    QObject::disconnect(&m_socket, nullptr, this, nullptr);
    m_pingTimer.stop();
    m_deadTimer.stop();
    m_reconnectTimer.stop();
    if (m_socket.state() != QAbstractSocket::UnconnectedState)
        m_socket.abort();
}

void BridgeSession::setAppIdentity(const QString& app, const QString& version) {
    m_app = app;
    m_appVersion = version;
}

void BridgeSession::setLivenessIntervals(int pingMs, int deadMs) {
    m_pingIntervalMs = pingMs;
    m_deadAfterMs = deadMs;
    m_pingTimer.setInterval(pingMs);
    m_deadTimer.setInterval(deadMs);
}

void BridgeSession::setReconnectEnabled(bool enabled) {
    m_reconnectEnabled = enabled;
    if (!enabled)
        m_reconnectTimer.stop();
}

void BridgeSession::open(const QString& host, int port) {
    m_host = host;
    m_port = port;
    resetSessionState();
    m_socket.abort();
    m_socket.connectToHost(host, static_cast<quint16>(port));
}

void BridgeSession::close() {
    m_reconnectEnabled = false;
    m_reconnectTimer.stop();
    m_pingTimer.stop();
    m_deadTimer.stop();
    resetSessionState();
    if (m_socket.state() != QAbstractSocket::UnconnectedState)
        m_socket.disconnectFromHost();
}

bool BridgeSession::isSocketConnected() const {
    return m_socket.state() == QAbstractSocket::ConnectedState;
}

void BridgeSession::resetSessionState() {
    m_rx.clear();
    // Requests in flight across a disconnect will never be answered. Dropping
    // them here means a later reconnect cannot match a stale id to a new
    // request and report the wrong thing as refused.
    m_pending.clear();
    m_helloComplete = false;
    m_helloSent = false;
    // Deliberately reset to false: a reconnect tells us nothing about the
    // console, and carrying the old value forward would report Connected off a
    // stale signal.
    m_consoleUp = false;
}

void BridgeSession::onConnected() {
    m_disconnectHandled = false;
    m_lossReason.clear();
    m_reconnectDelayMs = 1000;
    sendHello();
    noteTraffic();
    m_pingTimer.start();
}

void BridgeSession::sendHello() {
    if (m_helloSent)
        return;
    m_helloSent = true;
    QJsonObject fields;
    fields[QString::fromLatin1(omb::field::kProto)] = OMB_PROTO_MAJOR;
    fields[QString::fromLatin1(omb::field::kProtoMinor)] = OMB_PROTO_MINOR;
    fields[QString::fromLatin1(omb::field::kApp)] = m_app;
    fields[QString::fromLatin1(omb::field::kAppVersion)] = m_appVersion;
    sendFrame(QString::fromLatin1(omb::kOpHello), fields);
}

void BridgeSession::onDisconnected() {
    // EXACTLY ONCE PER CONNECTION. Both QTcpSocket::abort() and
    // disconnectFromHost() can emit disconnected() synchronously, and the dead
    // timer and failFatal() also call this explicitly as a fallback for the
    // case where the socket was already unconnected and emits nothing.
    //
    // What the double-entry cost, before m_lossReason moved the emission here:
    // the driver saw sessionLost -> connectionLost TWICE per drop. That is what
    // silence_raisesConnectionLost pins with QCOMPARE(count, 1), and reverting
    // the m_lossReason change reproduces it (verified: Actual 2, Expected 1).
    //
    // This flag is defence in depth BEYOND that, and no test currently fails
    // without it: resetSessionState() clears m_helloComplete, so a second pass
    // already skips the sessionLost emission on its own. What the flag still
    // prevents is the second consoleStateChanged(false) and - once reconnect is
    // enabled - a second armed reconnect with a doubled backoff. Said plainly
    // because a guard nobody has watched fail is a guard nobody should trust.
    if (m_disconnectHandled)
        return;
    m_disconnectHandled = true;

    m_pingTimer.stop();
    m_deadTimer.stop();
    const bool wasUp = m_helloComplete;
    // Whoever initiated the teardown left the useful reason here; "socket
    // closed" is only the fallback for a drop we did not initiate.
    const QString reason =
        m_lossReason.isEmpty() ? QStringLiteral("socket closed") : m_lossReason;
    m_lossReason.clear();
    resetSessionState();
    emit consoleStateChanged(false);
    if (wasUp)
        emit sessionLost(reason);
    if (m_reconnectEnabled) {
        m_reconnectTimer.start(m_reconnectDelayMs);
        // Exponential, capped by the schema's constant.
        m_reconnectDelayMs = qMin(m_reconnectDelayMs * 2, omb::kReconnectMaxBackoffMs);
    }
}

void BridgeSession::onReconnectTimer() {
    if (!m_host.isEmpty())
        open(m_host, m_port);
}

void BridgeSession::noteTraffic() {
    // ANY frame counts as traffic, per the schema's DEAD_AFTER_MS note - meter
    // and fader events included. A busy link never needs a ping.
    m_deadTimer.start(m_deadAfterMs);
}

void BridgeSession::onPingTimer() {
    if (isSocketConnected())
        sendFrame(QString::fromLatin1(omb::kOpPing));
}

void BridgeSession::onDeadTimer() {
    // Symmetric liveness: we judge the peer dead on total silence, and it does
    // the same to us. Deliberately unlike the X32 path's one-directional rule,
    // where only one side was ever watched and both could believe they were
    // fine while one was already gone.
    m_lastError = QStringLiteral("no traffic from bridge for %1 ms").arg(m_deadAfterMs);
    m_lossReason = m_lastError;
    m_socket.abort();
    // Fallback: abort() normally emits disconnected() synchronously, but emits
    // nothing if the socket was already unconnected. onDisconnected() is
    // guarded, so calling it here cannot double-report.
    onDisconnected();
}

void BridgeSession::onReadyRead() {
    m_rx.append(m_socket.readAll());

    // NDJSON: one object per line. A line that fails to parse closes the
    // connection - no resync heuristics. This is loopback TCP; it does not drop
    // bytes, so corruption means a bug, and skipping to the next newline would
    // hide the bug while executing whatever survived it.
    int nl;
    while ((nl = m_rx.indexOf('\n')) >= 0) {
        const QByteArray line = m_rx.left(nl);
        m_rx.remove(0, nl + 1);
        if (line.trimmed().isEmpty())
            continue;
        handleLine(line);
        if (!isSocketConnected())
            return; // a fatal frame closed us mid-buffer
    }
}

void BridgeSession::handleLine(const QByteArray& line) {
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(line, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        failFatal(omb::kErrParse, err.errorString());
        return;
    }
    const QJsonObject frame = doc.object();
    if (!frame.value(QString::fromLatin1(omb::field::kOp)).isString()) {
        failFatal(omb::kErrParse, QStringLiteral("frame has no string 'op'"));
        return;
    }
    noteTraffic();
    handleFrame(frame);
}

void BridgeSession::failFatal(const char* code, const QString& detail) {
    m_lastError = QStringLiteral("%1: %2").arg(QString::fromLatin1(code), detail);
    qWarning("OMB: %s", qPrintable(m_lastError));

    QJsonObject fields;
    fields[QString::fromLatin1(omb::field::kCode)] = QString::fromLatin1(code);
    fields[QString::fromLatin1(omb::field::kMsg)] = detail;
    sendFrame(QString::fromLatin1(omb::kOpError), fields);
    m_socket.flush();

    m_lossReason = m_lastError;
    m_socket.disconnectFromHost();
    onDisconnected(); // guarded; covers a socket that closed without a signal
}

void BridgeSession::handleFrame(const QJsonObject& frame) {
    const QString op = frame.value(QString::fromLatin1(omb::field::kOp)).toString();

    if (op == QLatin1String(omb::kOpHello)) {
        const int theirMajor =
            frame.value(QString::fromLatin1(omb::field::kProto)).toInt(-1);
        if (theirMajor != OMB_PROTO_MAJOR) {
            // Refuse, do not negotiate down. An incompatible peer must not get
            // to send commands at a console.
            QJsonObject fields;
            fields[QString::fromLatin1(omb::field::kCode)] =
                QString::fromLatin1(omb::kErrVersion);
            fields[QString::fromLatin1(omb::field::kMsg)] =
                QStringLiteral("proto major %1, expected %2")
                    .arg(theirMajor)
                    .arg(OMB_PROTO_MAJOR);
            sendFrame(QString::fromLatin1(omb::kOpError), fields);
            m_socket.flush();
            m_lastError = QStringLiteral("OMB proto major mismatch: peer %1, ours %2")
                              .arg(theirMajor)
                              .arg(OMB_PROTO_MAJOR);
            qWarning("OMB: %s", qPrintable(m_lastError));
            emit versionMismatch(theirMajor, OMB_PROTO_MAJOR);
            m_lossReason = m_lastError;
            m_socket.disconnectFromHost();
            onDisconnected();
            return;
        }
        m_helloComplete = true;
        emit helloCompleted();
        return;
    }

    if (op == QLatin1String(omb::kOpPing)) {
        sendFrame(QString::fromLatin1(omb::kOpPong));
        return;
    }
    if (op == QLatin1String(omb::kOpPong))
        return; // liveness already noted by noteTraffic()

    if (op == QLatin1String(omb::kOpOk)) {
        const int id = frame.value(QString::fromLatin1(omb::field::kId)).toInt(-1);
        const auto it = m_pending.constFind(id);
        const QString what = it != m_pending.constEnd() ? it->op : QStringLiteral("(unknown id)");
        m_pending.remove(id);
        emit requestOk(id, what);
        return;
    }

    if (op == QLatin1String(omb::kOpEvConsole)) {
        const QString state =
            frame.value(QString::fromLatin1(omb::field::kState)).toString();
        const bool up = (state == QLatin1String(omb::evconsole_state::kUp));
        if (up != m_consoleUp) {
            m_consoleUp = up;
            emit consoleStateChanged(up);
        }
        return;
    }

    if (op == QLatin1String(omb::kOpError)) {
        const QString code = frame.value(QString::fromLatin1(omb::field::kCode)).toString();
        const QString msg = frame.value(QString::fromLatin1(omb::field::kMsg)).toString();
        m_lastError = QStringLiteral("%1: %2").arg(code, msg);

        // An error carrying an id is a REFUSED REQUEST, and the caller is
        // entitled to know which one. `error` is id-optional in the schema
        // precisely because `parse` cannot read one.
        const QJsonValue idVal = frame.value(QString::fromLatin1(omb::field::kId));
        if (idVal.isDouble()) {
            const int id = idVal.toInt();
            const auto it = m_pending.constFind(id);
            const QString what = it != m_pending.constEnd() ? it->op : QStringLiteral("(unknown id)");
            const QString detail = it != m_pending.constEnd() ? it->detail : QString();
            m_pending.remove(id);
            qWarning("OMB request refused: %s%s -> %s (%s)", qPrintable(what),
                     detail.isEmpty() ? "" : qPrintable(QStringLiteral(" [%1]").arg(detail)),
                     qPrintable(code), qPrintable(msg));
            emit requestFailed(id, what, code, msg);
        } else {
            qWarning("OMB error from bridge: %s", qPrintable(m_lastError));
        }

        if (code == QLatin1String(omb::kErrVersion)) {
            emit versionMismatch(-1, OMB_PROTO_MAJOR);
            m_lossReason = m_lastError;
            m_socket.disconnectFromHost();
            onDisconnected();
            return;
        }
    }

    emit frameReceived(frame);
}

bool BridgeSession::sendFrame(const QString& op, QJsonObject fields) {
    if (m_socket.state() != QAbstractSocket::ConnectedState)
        return false;
    fields[QString::fromLatin1(omb::field::kOp)] = op;
    QByteArray line = QJsonDocument(fields).toJson(QJsonDocument::Compact);
    line.append('\n');
    return m_socket.write(line) == line.size();
}

int BridgeSession::sendRequest(const QString& op, QJsonObject fields, const QString& detail) {
    if (!m_helloComplete || !isSocketConnected())
        return 0;
    const int id = m_nextId++;
    fields[QString::fromLatin1(omb::field::kId)] = id;
    if (!sendFrame(op, fields))
        return 0;

    // A bridge that stops answering must not grow this without bound. 1024 is
    // far above any real burst (a cue touches tens of channels, not thousands)
    // and the drop is logged rather than silent.
    constexpr int kMaxPending = 1024;
    if (m_pending.size() >= kMaxPending) {
        qWarning("OMB: %d requests awaiting a reply; dropping the oldest tracking entry. "
                 "The bridge is not acknowledging.",
                 m_pending.size());
        m_pending.erase(m_pending.begin());
    }
    m_pending.insert(id, Pending{op, detail});
    return id;
}

} // namespace OpenMix
