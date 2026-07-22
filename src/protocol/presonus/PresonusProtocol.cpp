#include "PresonusProtocol.h"

#include <QJsonArray>
#include <QRegularExpression>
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
                     [this](int id, const QString& op, const QString& code, const QString& msg) {
                         // A refused READ must still call its callback, or the
                         // DCA panel waits forever on an answer that already
                         // came back as an error.
                         const auto cb = m_pendingReads.take(id);
                         if (cb)
                             cb(QString(), QVariant(), false);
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

    // `value` replies to state.get. This is where the DCA sync panel's answer
    // arrives, and where the mask cache behind readChannelDcaMask is filled.
    QObject::connect(&m_session, &BridgeSession::frameReceived, this,
                     [this](const QJsonObject& frame) {
                         if (frame.value(QString::fromLatin1(omb::field::kOp)).toString() !=
                             QLatin1String(omb::kOpValue))
                             return;
                         const int id = frame.value(QString::fromLatin1(omb::field::kId)).toInt(-1);
                         const QString path =
                             frame.value(QString::fromLatin1(omb::field::kPath)).toString();
                         const QJsonValue v = frame.value(QString::fromLatin1(omb::field::kValue));

                         // Cache a grp/dca answer so readChannelDcaMask can stop
                         // saying "unknown" for that channel.
                         static const QRegularExpression re(
                             QStringLiteral("^/ch/(\\d{1,2})/grp/dca$"));
                         const auto m = re.match(path);
                         if (m.hasMatch() && v.isDouble()) {
                             m_dcaMask.insert(m.captured(1).toInt(),
                                              static_cast<quint32>(v.toDouble()));
                         }

                         const auto cb = m_pendingReads.take(id);
                         if (cb)
                             cb(path, v.toVariant(), true);
                     });

    // ev.meters -> channelMeter, which the core's ChannelMonitor consumes for
    // dead-mic detection. DISPLAY-ONLY by nature: these values reach a UI and a
    // monitor and cannot move a fader. The bridge's full-scale and slot mapping
    // are both still provisional (#18) and it logs that at startup; nothing on
    // this side compensates for either, because guessing a correction would
    // make the eventual calibration harder to interpret, not easier.
    QObject::connect(&m_session, &BridgeSession::frameReceived, this,
                     [this](const QJsonObject& frame) {
                         if (frame.value(QString::fromLatin1(omb::field::kOp)).toString() !=
                             QLatin1String(omb::kOpEvMeters))
                             return;
                         const QJsonArray levels =
                             frame.value(QString::fromLatin1(omb::field::kLevels)).toArray();
                         for (int i = 0; i < levels.size(); ++i) {
                             // index 0 = channel 1, matching the bridge's
                             // (assumed) slot mapping. One place to change if
                             // calibration says otherwise - and it is the
                             // bridge, not here.
                             emit channelMeter(i + 1, static_cast<float>(levels.at(i).toDouble()));
                         }
                     });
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
        if (m_state == ConnectionState::Connected) {
            // Subscribe once the console link is genuinely up. Re-sent on every
            // reconnect, because the bridge holds no per-client state across
            // one.
            QJsonObject sub;
            sub[QString::fromLatin1(omb::field::kRateMs)] = omb::kMeterDefaultRateMs;
            m_session.sendRequest(QString::fromLatin1(omb::kOpMetersSub), sub,
                                  QStringLiteral("meters.sub"));
            emit connected();
        }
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
    // THIS IS THE PATH "Sync from Mixer" ACTUALLY USES.
    //
    // /bus/NN/grp/dca is answered by the bridge with unsupported_path, so this
    // calls back with success=false for buses. VERIFIED SAFE by reading
    // DCAMappingPanel rather than assuming: it invokes processCompletedSync()
    // UNCONDITIONALLY, outside its `if (success)`, so a failed read still
    // decrements the pending counter and the sync finishes - a bus simply
    // contributes no mask, which is the honest answer while bus membership has
    // no confirmed PreSonus field. It does NOT abort the whole sync. DCAMappingPanel builds
    // raw zero-padded OSC strings itself and dispatches them here; it does NOT
    // call readChannelDcaMask. Answering only that accessor would leave the
    // button reading the console's live layout as nothing, past the gate patch.
    const int id = m_session.sendRequest(QString::fromLatin1(omb::kOpStateGet),
                                         [&path] {
                                             QJsonObject f;
                                             f[QString::fromLatin1(omb::field::kPath)] = path;
                                             return f;
                                         }(),
                                         path);
    if (id == 0) {
        // Never leave a caller waiting on a callback that will not come - that
        // hangs the panel with no error anywhere.
        if (callback)
            callback(path, QVariant(), false);
        return;
    }
    if (callback)
        m_pendingReads.insert(id, callback);
}

void PresonusProtocol::recallSnapshot(const Cue&) {
    logStub("recallSnapshot", QStringLiteral("cue"));
}

void PresonusProtocol::recallScene(int sceneNumber) {
    // The index -> (project, scene) map is VENUE CONFIG and lives bridge-side.
    // This side sends only the index; if the bridge has no mapping it answers
    // with an error naming the index rather than guessing a scene, and that
    // refusal surfaces through connectionError. Recall is a routing action - a
    // wrong scene re-patches a live desk - so a refusal is the right outcome
    // and a silent no-op would be the worst one.
    QJsonObject f;
    f[QString::fromLatin1(omb::field::kIndex)] = sceneNumber;
    sendSemantic(omb::kOpSceneRecall, f, QStringLiteral("scene %1").arg(sceneNumber));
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
    // DELIBERATELY NOT SENT. ch.gain is not_implemented server-side: whether an
    // X32-style trim should land on the console's `digitalgain` or its
    // `preampgain` is DISPUTED and reopened (shim D-010), waiting on an ears
    // test. Those are different concepts - one is a +/-20 dB digital trim, the
    // other the 0..60 dB analog mic preamp - and choosing wrong is how "+10.1 dB
    // of trim" became 60 dB of gain on four live microphones.
    //
    // Sending a frame the server rejects on every call would fill the log with
    // routine refusals and make a real one indistinguishable. Same reasoning as
    // setDcaFaderDb.
    logStub("setChannelPreamp (ch.gain disputed - D-010, awaiting an ears test)",
            QStringLiteral("ch %1 = %2 dB").arg(channel).arg(gainDb));
}

void PresonusProtocol::setChannelHpf(int channel, bool on, double freqHz) {
    // Hz crosses unconverted; the bridge owns the log taper. `on:false` is
    // carried as a flag rather than a magic frequency - the console models
    // "off" as the bottom of the sweep, but that is a PreSonus fact and stays
    // on the far side.
    QJsonObject f;
    f[QString::fromLatin1(omb::field::kCh)] = channel;
    f[QString::fromLatin1(omb::field::kOn)] = on;
    f[QString::fromLatin1(omb::field::kFreqHz)] = freqHz;
    sendSemantic(omb::kOpChHpf, f,
                 QStringLiteral("ch %1 on=%2 %3 Hz").arg(channel).arg(on).arg(freqHz));
}

void PresonusProtocol::setChannelEqOn(int channel, bool on) {
    QJsonObject f;
    f[QString::fromLatin1(omb::field::kCh)] = channel;
    f[QString::fromLatin1(omb::field::kOn)] = on;
    sendSemantic(omb::kOpChEqOn, f, QStringLiteral("ch %1 eq on=%2").arg(channel).arg(on));
}

void PresonusProtocol::setChannelEqBand(int channel, int band, bool on, int type, double freqHz,
                                        double gainDb, double q) {
    // Hz, dB and Q cross UNCONVERTED. The bridge owns the firmware curves -
    // the log freq sweep, the linear gain, and the skewed Q whose shape was
    // confirmed against the surface. This side holds none of them.
    QJsonObject f;
    f[QString::fromLatin1(omb::field::kCh)] = channel;
    f[QString::fromLatin1(omb::field::kBand)] = band;
    f[QString::fromLatin1(omb::field::kOn)] = on;
    f[QString::fromLatin1(omb::field::kType)] = type;
    f[QString::fromLatin1(omb::field::kFreqHz)] = freqHz;
    f[QString::fromLatin1(omb::field::kGainDb)] = gainDb;
    f[QString::fromLatin1(omb::field::kQ)] = q;
    // `on` IS sent, even though no confirmed PreSonus per-band bypass key
    // exists. The bridge refuses `on:false` rather than applying the other
    // fields around it, because ignoring a bypass would leave the band ACTIVE
    // with the cue's settings. Passing it through is what lets the bridge make
    // that call; dropping it here would silently turn every bypass into a
    // boost.
    sendSemantic(omb::kOpChEqBand, f,
                 QStringLiteral("ch %1 band %2 on=%3 %4 Hz %5 dB Q%6")
                     .arg(channel).arg(band).arg(on).arg(freqHz).arg(gainDb).arg(q));
}

void PresonusProtocol::setChannelDynamics(int channel, bool on, double thresholdDb, double ratio,
                                          double attackMs, double releaseMs, double makeupDb) {
    // dB, ratio and ms cross unconverted; the bridge owns the skew curves.
    QJsonObject f;
    f[QString::fromLatin1(omb::field::kCh)] = channel;
    f[QString::fromLatin1(omb::field::kOn)] = on;
    f[QString::fromLatin1(omb::field::kThresholdDb)] = thresholdDb;
    f[QString::fromLatin1(omb::field::kRatio)] = ratio;
    f[QString::fromLatin1(omb::field::kAttackMs)] = attackMs;
    f[QString::fromLatin1(omb::field::kReleaseMs)] = releaseMs;

    // makeupDb IS DELIBERATELY OMITTED - it is optional as of schema 1.2.
    //
    // The console's makeup domain has never been calibrated: the X32 front-end
    // maps it onto an ASSUMED 0..24 dB and says so in its own comment. Makeup
    // MOVES LEVEL, so a wrong one is audible on a live channel - unlike a wrong
    // band type, which is only a different shape.
    //
    // Omitting it beats sending it: the bridge would drop it either way, but a
    // frame that carries a value nobody applies invites the reading that it
    // landed. The rest of the block is firmware-confirmed and applies on its
    // own, which is why the compressor is still worth sending.
    if (makeupDb != 0.0) {
        static bool warned = false;
        if (!warned) {
            warned = true;
            qWarning("PreSonus: ch.dyn makeup (%.1f dB) not sent - the console's makeup domain "
                     "is uncalibrated (shim claims:line/chN/comp/gain, open). Threshold, ratio, "
                     "attack and release were applied.",
                     makeupDb);
        }
    }

    sendSemantic(omb::kOpChDyn, f,
                 QStringLiteral("ch %1 on=%2 thr=%3 dB ratio=%4 att=%5 ms rel=%6 ms")
                     .arg(channel).arg(on).arg(thresholdDb).arg(ratio).arg(attackMs).arg(releaseMs));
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
    // `muted: true` means silent. The base class would otherwise emit an
    // X32-flavoured /dca/N/mute raw path (MixerProtocol.cpp:23-31), which means
    // nothing to this bridge - all three setDca* are overridden for that reason.
    QJsonObject f;
    f[QString::fromLatin1(omb::field::kDca)] = dca;
    f[QString::fromLatin1(omb::field::kMuted)] = muted;
    sendSemantic(omb::kOpDcaMute, f, QStringLiteral("dca %1 muted=%2").arg(dca).arg(muted));
}

void PresonusProtocol::setDcaFaderDb(int dca, double level) {
    // DELIBERATELY NOT SENT. The bridge answers dca.fader with
    // not_implemented, because filtergroup volume has no established dB law -
    // the console's `volume` param appears three times with different ranges
    // and the line-channel fader table does not transfer to a group.
    //
    // Fabricating a frame the server rejects on EVERY call would be worse than
    // this: it would fill the log with refusals, make a real refusal
    // indistinguishable from the routine one, and dress an open question up as
    // a working feature. The base-class default is also overridden here so
    // nothing falls through to an X32 /dca/N/fader path.
    //
    // Unblocked by: parking a DCA fader at printed marks and reading the
    // surface - the FADER_CURVE method, applied to filtergroup volume.
    logStub("setDcaFaderDb (no dB law for filtergroup volume - open)",
            QStringLiteral("dca %1 = %2 dB").arg(dca).arg(level));
}

void PresonusProtocol::setDcaName(int dca, const QString& name) {
    // Which console key this lands on (`name`, never `username` - the opposite
    // of a channel) is a PreSonus fact and stays bridge-side.
    QJsonObject f;
    f[QString::fromLatin1(omb::field::kDca)] = dca;
    f[QString::fromLatin1(omb::field::kName)] = name;
    sendSemantic(omb::kOpDcaName, f, QStringLiteral("dca %1 = '%2'").arg(dca).arg(name));
}

void PresonusProtocol::setChannelDcaMask(int channel, quint32 mask) {
    // THE 24-GROUP PATH. Bit d-1 set means member of DCA d, and this carries
    // all 24 bits - an X32 client can express only 8, and groups 9-24 are
    // unreachable to it entirely. That gap is the reason this driver exists.
    //
    // ABSOLUTE membership, not a delta. The bridge diffs against a
    // write-through shadow and emits only the changed slots, so re-pushing an
    // unchanged layout every cue costs nothing on the wire.
    //
    // quint32 -> double via qint64 so the JSON number is exact: masks above
    // 2^31 would otherwise risk a signed round-trip, and a mangled mask reads
    // as "member of a different set of groups", which is silent and wrong.
    QJsonObject f;
    f[QString::fromLatin1(omb::field::kCh)] = channel;
    f[QString::fromLatin1(omb::field::kMask)] = static_cast<qint64>(mask);
    sendSemantic(omb::kOpDcaMask, f,
                 QStringLiteral("ch %1 mask 0x%2").arg(channel).arg(mask, 0, 16));
}

void PresonusProtocol::setBusDcaMask(int bus, quint32 mask) {
    logStub("setBusDcaMask", QStringLiteral("bus %1 mask 0x%2").arg(bus).arg(mask, 0, 16));
}

std::optional<quint32> PresonusProtocol::readChannelDcaMask(int channel) {
    // NULLOPT WHEN UNKNOWN, NEVER 0. The caller distinguishes "not yet known"
    // from "member of nothing", and collapsing them reads as "clear every
    // membership" - which is how a cue silently drops every actor out of their
    // DCA. Populated by the state.get replies below; empty until one lands.
    const auto it = m_dcaMask.constFind(channel);
    if (it == m_dcaMask.constEnd())
        return std::nullopt;
    return *it;
}

std::optional<quint32> PresonusProtocol::readBusDcaMask(int) {
    return std::nullopt;
}

void PresonusProtocol::refresh() {
    logStub("refresh", QStringLiteral("state.snapshot"));
}

} // namespace OpenMix
