#include "PresonusProtocol.h"

#include <QtGlobal>

namespace OpenMix {

PresonusProtocol::PresonusProtocol(const MixerCapabilities& caps, QObject* parent)
    : MixerProtocol(parent), m_capabilities(caps), m_session(this) {

    QObject::connect(&m_session, &BridgeSession::helloCompleted, this,
                     [this] { updateState(); });
    QObject::connect(&m_session, &BridgeSession::consoleStateChanged, this,
                     [this](bool) { updateState(); });
    QObject::connect(&m_session, &BridgeSession::versionMismatch, this,
                     [this](int theirMajor, int ourMajor) {
                         emit connectionError(tr("Bridge speaks OMB protocol %1; this driver "
                                                 "requires %2. Update whichever is older.")
                                                  .arg(theirMajor)
                                                  .arg(ourMajor));
                     });
    QObject::connect(&m_session, &BridgeSession::sessionLost, this, [this](const QString& why) {
        const bool wasConnected = (m_state == ConnectionState::Connected);
        updateState();
        emit connectionLost();
        if (wasConnected)
            emit disconnected();
        qWarning("PreSonus: OMB session lost (%s)", qPrintable(why));
    });
    QObject::connect(&m_session, &BridgeSession::socketError, this,
                     [this](const QString& e) { emit connectionError(e); });

    // A refused request is HANDLED, not discarded. ch.fader / ch.mute /
    // ch.name are requests in the schema: the bridge answers ok or error, and
    // a driver that fires them and never reads the reply looks exactly like
    // one that works until the console refuses something and nobody hears.
    // Surfaced through connectionError so it reaches the UI's log, not only
    // stderr.
    QObject::connect(&m_session, &BridgeSession::requestFailed, this,
                     [this](int, const QString& op, const QString& code, const QString& msg) {
                         emit connectionError(
                             tr("Bridge refused %1: %2 (%3)").arg(op, code, msg));
                     });
    // Successful acks are deliberately NOT surfaced: one log line per fader
    // step during a fade would bury everything else.
    //
    // This lambda is a TRUE no-op, and says so rather than implying otherwise:
    // BridgeSession removes the pending entry itself before emitting, so the
    // table drains whether or not anything is connected here. The connection
    // exists to mark where per-request completion attaches when something
    // needs it -- cue-landing verification is the obvious caller, since
    // supportsParameterFeedback() is true and the core will eventually want to
    // know a write landed rather than assuming it.
    QObject::connect(&m_session, &BridgeSession::requestOk, this, [](int, const QString&) {});
}

PresonusProtocol::~PresonusProtocol() {
    // Belt and braces with the same guard in ~BridgeSession. By the time the
    // session is destroyed, this object's own members below it (m_state,
    // m_status, m_cache) are already gone, so any session signal arriving now
    // would read freed memory. Cut the connections while everything is still
    // alive rather than relying on the session never emitting.
    QObject::disconnect(&m_session, nullptr, this, nullptr);
}

QString PresonusProtocol::protocolName() const {
    return m_capabilities.displayName;
}

QString PresonusProtocol::protocolDescription() const {
    return tr("PreSonus StudioLive via the TheatricalPresonus bridge (OMB %1 over TCP). "
              "Connect to the bridge, not the console.")
        .arg(QStringLiteral(OMB_SCHEMA_VERSION));
}

bool PresonusProtocol::connect(const QString& host, int port) {
    const QString h = host.isEmpty() ? QString::fromLatin1(omb::kBindAddress) : host;
    const int p = port > 0 ? port : m_capabilities.defaultPort;

    m_session.setAppIdentity(QStringLiteral("openmix-driver"),
                             QStringLiteral(OMB_SCHEMA_VERSION));
    m_session.open(h, p);
    m_state = ConnectionState::Connecting;
    m_status = tr("Connecting to bridge %1:%2...").arg(h).arg(p);
    emit connectionStateChanged(m_state);
    emit connectionStatusChanged(m_status);
    return true;
}

void PresonusProtocol::disconnect() {
    m_session.close();
    m_cache.clear();
    updateState();
}

bool PresonusProtocol::isConnected() const {
    return m_state == ConnectionState::Connected;
}

QString PresonusProtocol::connectionStatus() const {
    return m_status;
}

ConnectionState PresonusProtocol::connectionState() const {
    return m_state;
}

// The two-hop rule. Connected requires BOTH the OMB socket up and the bridge
// explicitly reporting the console link up. A live socket to a bridge that has
// lost the console is "bridge up, console down" and stays Connecting.
//
// Never report Connected off a proxy signal. The shim once logged
// "state -> connected" on receipt of a broadcast scan probe - not a connection
// at all - and that one fake success anchored a multi-hour investigation on
// "the handshake works, so it must be the network". It was not the network.
void PresonusProtocol::updateState() {
    const ConnectionState before = m_state;
    const QString beforeStatus = m_status;

    if (!m_session.isSocketConnected()) {
        m_state = ConnectionState::Disconnected;
        m_status = tr("Disconnected");
    } else if (!m_session.helloComplete()) {
        m_state = ConnectionState::Connecting;
        m_status = tr("Bridge reached, negotiating OMB protocol...");
    } else if (!m_session.consoleUp()) {
        m_state = ConnectionState::Connecting;
        m_status = tr("Bridge up, console down - the bridge is running but is not "
                      "talking to the console.");
    } else {
        m_state = ConnectionState::Connected;
        m_status = tr("Connected via bridge");
    }

    if (m_status != beforeStatus)
        emit connectionStatusChanged(m_status);
    if (m_state != before) {
        emit connectionStateChanged(m_state);
        if (m_state == ConnectionState::Connected)
            emit connected();
    }
}

void PresonusProtocol::setLivenessIntervals(int pingMs, int deadMs) {
    m_session.setLivenessIntervals(pingMs, deadMs);
}

const MixerCapabilities& PresonusProtocol::capabilities() const {
    return m_capabilities;
}

int PresonusProtocol::latencyMs() const {
    // Not measured yet. 0 is the honest answer for "no round-trip has been
    // timed"; inventing a plausible number would be worse.
    return 0;
}

// ---------------------------------------------------------------------------
// Stubs.
//
// Everything below logs and does nothing. That is the whole point of this
// stage: the OMB ops for these exist and their field shapes are frozen in
// omb_protocol.generated.h, but wiring them up means deciding things this task
// has no evidence for. A stub that says "not implemented" is honest; a setter
// that sends a guessed value to a desk someone does a show on is not.
// ---------------------------------------------------------------------------

int PresonusProtocol::sendSemantic(const char* op, const QJsonObject& fields,
                                   const QString& detail) {
    const int id = m_session.sendRequest(QString::fromLatin1(op), fields, detail);
    if (id == 0) {
        // REJECTED, and said out loud. See the header for why this is not a
        // queue. The console keeps whatever it already had.
        qWarning("PreSonus: %s dropped - bridge link not ready (%s)", op, qPrintable(detail));
    }
    return id;
}

void PresonusProtocol::logStub(const char* what, const QString& detail) const {
    qDebug("PreSonus driver: %s not implemented yet (%s)", what, qPrintable(detail));
}

void PresonusProtocol::sendParameter(const QString& path, const QVariant& value) {
    logStub("sendParameter", QStringLiteral("%1 = %2").arg(path, value.toString()));
}

QVariant PresonusProtocol::getParameter(const QString& path) {
    // Cache only; nothing populates it yet, so this is always invalid.
    return m_cache.value(path);
}

void PresonusProtocol::requestParameter(const QString& path) {
    logStub("requestParameter", path);
}

void PresonusProtocol::requestParameterAsync(const QString& path, ParameterCallback callback) {
    // Must report failure rather than silently never calling back: the DCA
    // sync loop builds raw /ch/NN/grp/dca strings and dispatches them through
    // here, and a callback that never fires would hang that panel forever.
    logStub("requestParameterAsync", path);
    if (callback)
        callback(path, QVariant(), false);
}

void PresonusProtocol::recallSnapshot(const Cue&) {
    logStub("recallSnapshot", QStringLiteral("cue"));
}

void PresonusProtocol::recallScene(int sceneNumber) {
    logStub("recallScene", QString::number(sceneNumber));
}

void PresonusProtocol::setChannelFaderDb(int channel, double level) {
    // dB CROSSES UNCONVERTED. No taper, no 0..1, no table - the bridge owns
    // the firmware fader curve and this side owns none of it. If this function
    // ever needs a PreSonus fact to do its job, the protocol is wrong, not
    // this call site.
    //
    // NEG_INF_DB (-999.0) passes straight through as the sentinel the schema
    // declares. Not the string "-inf", and not -84: -84 is the bottom point of
    // the console's fader table and means "nearly out", where the sentinel
    // means silence.
    QJsonObject f;
    f[QString::fromLatin1(omb::field::kCh)] = channel;
    f[QString::fromLatin1(omb::field::kLevelDb)] = level;
    sendSemantic(omb::kOpChFader, f,
                 QStringLiteral("ch %1 = %2 dB").arg(channel).arg(level));
}

void PresonusProtocol::setChannelMute(int channel, bool muted) {
    // `muted: true` means SILENT. Stated because the X32 wire is inverted
    // (/mix/on 1 = unmuted) and conflating the two mutes on unmute - a latent
    // bug that already bit the shim once on this exact parameter.
    QJsonObject f;
    f[QString::fromLatin1(omb::field::kCh)] = channel;
    f[QString::fromLatin1(omb::field::kMuted)] = muted;
    sendSemantic(omb::kOpChMute, f,
                 QStringLiteral("ch %1 muted=%2").arg(channel).arg(muted));
}

void PresonusProtocol::setChannelPreamp(int channel, double gainDb) {
    logStub("setChannelPreamp", QStringLiteral("ch %1 = %2 dB").arg(channel).arg(gainDb));
}

void PresonusProtocol::setChannelHpf(int channel, bool on, double freqHz) {
    logStub("setChannelHpf",
            QStringLiteral("ch %1 on=%2 %3 Hz").arg(channel).arg(on).arg(freqHz));
}

void PresonusProtocol::setChannelEqOn(int channel, bool on) {
    logStub("setChannelEqOn", QStringLiteral("ch %1 on=%2").arg(channel).arg(on));
}

void PresonusProtocol::setChannelEqBand(int channel, int band, bool on, int type, double freqHz,
                                        double gainDb, double q) {
    logStub("setChannelEqBand", QStringLiteral("ch %1 band %2 on=%3 type=%4 %5 Hz %6 dB Q%7")
                                    .arg(channel)
                                    .arg(band)
                                    .arg(on)
                                    .arg(type)
                                    .arg(freqHz)
                                    .arg(gainDb)
                                    .arg(q));
}

void PresonusProtocol::setChannelDynamics(int channel, bool on, double thresholdDb, double ratio,
                                          double attackMs, double releaseMs, double makeupDb) {
    logStub("setChannelDynamics",
            QStringLiteral("ch %1 on=%2 thr=%3 dB ratio=%4 att=%5 ms rel=%6 ms makeup=%7 dB")
                .arg(channel)
                .arg(on)
                .arg(thresholdDb)
                .arg(ratio)
                .arg(attackMs)
                .arg(releaseMs)
                .arg(makeupDb));
}

void PresonusProtocol::setChannelName(int channel, const QString& name) {
    // Sent verbatim. WHICH console key a name lands on (`username`, not
    // `name`) is a PreSonus fact and lives bridge-side; this side knows only
    // that a channel has a name.
    QJsonObject f;
    f[QString::fromLatin1(omb::field::kCh)] = channel;
    f[QString::fromLatin1(omb::field::kName)] = name;
    sendSemantic(omb::kOpChName, f, QStringLiteral("ch %1 = '%2'").arg(channel).arg(name));
}

void PresonusProtocol::setChannelColor(int channel, int color) {
    // `color` is a palette INDEX. Do not map it to hex here - that table is
    // PreSonus knowledge and belongs to the bridge.
    logStub("setChannelColor", QStringLiteral("ch %1 palette index %2").arg(channel).arg(color));
}

void PresonusProtocol::setDcaMute(int dca, bool muted) {
    logStub("setDcaMute", QStringLiteral("dca %1 muted=%2").arg(dca).arg(muted));
}

void PresonusProtocol::setDcaFaderDb(int dca, double level) {
    logStub("setDcaFaderDb", QStringLiteral("dca %1 = %2 dB").arg(dca).arg(level));
}

void PresonusProtocol::setDcaName(int dca, const QString& name) {
    logStub("setDcaName", QStringLiteral("dca %1 = '%2'").arg(dca).arg(name));
}

void PresonusProtocol::setChannelDcaMask(int channel, quint32 mask) {
    logStub("setChannelDcaMask",
            QStringLiteral("ch %1 mask 0x%2").arg(channel).arg(mask, 0, 16));
}

void PresonusProtocol::setBusDcaMask(int bus, quint32 mask) {
    logStub("setBusDcaMask", QStringLiteral("bus %1 mask 0x%2").arg(bus).arg(mask, 0, 16));
}

std::optional<quint32> PresonusProtocol::readChannelDcaMask(int) {
    return std::nullopt;
}

std::optional<quint32> PresonusProtocol::readBusDcaMask(int) {
    return std::nullopt;
}

void PresonusProtocol::refresh() {
    logStub("refresh", QStringLiteral("state.snapshot"));
}

} // namespace OpenMix
