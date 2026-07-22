#pragma once

#include "../MixerCapabilities.h"
#include "../MixerProtocol.h"
#include "BridgeSession.h"

#include <QHash>
#include <QJsonObject>
#include <QString>
#include <QVariant>

namespace OpenMix {

// PreSonus StudioLive driver, fronting the TheatricalPresonus bridge over OMB.
//
// SCOPE OF THIS CLASS AS IT STANDS: connect, hello, liveness, connection state.
// Every semantic setter is a logging stub. They are deliberately NOT guessed at
// - a setter that writes a plausible-looking wrong value to a live console is
// worse than one that does nothing and says so.
//
// The driver holds no PreSonus knowledge. Curves, key names, endianness and
// gain staging all live in the bridge; `MixerProtocol` is real units end to end
// ("Levels are dB everywhere", src/core/LevelDb.h), and OMB carries real units,
// so nothing on this side ever needs to know how the console encodes anything.
//
// Upgrade path: if a native UCNET backend ever replaces the bridge, this class's
// public face is unchanged and only BridgeSession is swapped.
class PresonusProtocol : public MixerProtocol {
    Q_OBJECT

  public:
    explicit PresonusProtocol(const MixerCapabilities& caps, QObject* parent = nullptr);
    ~PresonusProtocol() override;

    // --- identification ----------------------------------------------------
    [[nodiscard]] QString protocolName() const override;
    [[nodiscard]] QString protocolDescription() const override;

    // --- connection --------------------------------------------------------
    // host/port address the BRIDGE (normally 127.0.0.1:10099), not the console.
    bool connect(const QString& host, int port) override;
    void disconnect() override;
    [[nodiscard]] bool isConnected() const override;
    [[nodiscard]] QString connectionStatus() const override;
    [[nodiscard]] ConnectionState connectionState() const override;

    // --- raw parameter access (escape hatch) -------------------------------
    void sendParameter(const QString& path, const QVariant& value) override;
    QVariant getParameter(const QString& path) override;
    void requestParameter(const QString& path) override;
    void requestParameterAsync(const QString& path, ParameterCallback callback) override;

    void recallSnapshot(const Cue& cue) override;
    void recallScene(int sceneNumber) override;

    // --- semantic setters, all real units, all stubs for now ---------------
    void setChannelFaderDb(int channel, double level) override;
    void setChannelMute(int channel, bool muted) override;
    void setChannelPreamp(int channel, double gainDb) override;
    void setChannelHpf(int channel, bool on, double freqHz) override;
    void setChannelEqOn(int channel, bool on) override;
    void setChannelEqBand(int channel, int band, bool on, int type, double freqHz,
                          double gainDb, double q) override;
    void setChannelDynamics(int channel, bool on, double thresholdDb, double ratio,
                            double attackMs, double releaseMs, double makeupDb) override;
    void setChannelName(int channel, const QString& name) override;
    // `color` is a driver-defined palette INDEX, not hex. The index->colour map
    // is the bridge's, so this passes the index through untouched.
    void setChannelColor(int channel, int color) override;

    // All three overridden: the base-class defaults emit X32-flavoured
    // /dca/N/... paths (MixerProtocol.cpp:23-31), which mean nothing here and
    // would be silently sent as raw parameters if left to fall through.
    void setDcaMute(int dca, bool muted) override;
    void setDcaFaderDb(int dca, double level) override;
    void setDcaName(int dca, const QString& name) override;

    void setChannelDcaMask(int channel, quint32 mask) override;
    void setBusDcaMask(int bus, quint32 mask) override;

    // Return nullopt while unknown, NEVER 0. The caller distinguishes "not yet
    // known" from "member of nothing", and collapsing the two reads as "clear
    // every membership" - which is how a cue silently drops every actor out of
    // their DCA. Nothing populates the cache yet, so this is always nullopt.
    [[nodiscard]] std::optional<quint32> readChannelDcaMask(int channel) override;
    [[nodiscard]] std::optional<quint32> readBusDcaMask(int bus) override;

    void refresh() override;
    [[nodiscard]] int latencyMs() const override;
    [[nodiscard]] const MixerCapabilities& capabilities() const override;
    [[nodiscard]] bool supportsParameterFeedback() const override { return true; }

    // Test seam, forwarded to the session. Production code should not call it.
    void setLivenessIntervals(int pingMs, int deadMs);

  private:
    void updateState();
    void logStub(const char* what, const QString& detail) const;

    /**
     * Send one semantic setter as an OMB request.
     *
     * WHAT HAPPENS WHEN THE LINK IS DOWN -- the decision, made once, here:
     * REJECT AND LOG. We do not queue.
     *
     * OpenMix can push state before the link is up, so this path is real. The
     * tempting alternative is to buffer and flush on connect, and it is wrong
     * for a cue system: a queued fader move replayed at an arbitrary later
     * moment moves a live fader at a moment nobody asked for, and the operator
     * has no way to know it was pending. Dropping loudly leaves the console
     * where it is and puts a line in the log naming exactly what was lost.
     * Recovery is the core's job -- it re-applies cue state after a
     * reconnect, which is a deliberate act with a known time.
     *
     * Returns the request id, or 0 if nothing was sent.
     */
    int sendSemantic(const char* op, const QJsonObject& fields, const QString& detail);

    MixerCapabilities m_capabilities;
    BridgeSession m_session;
    ConnectionState m_state = ConnectionState::Disconnected;
    QString m_status = QStringLiteral("Disconnected");
    QHash<QString, QVariant> m_cache;

    // Channel -> DCA membership bitmask, populated by state.get replies.
    // ABSENT means unknown; readChannelDcaMask returns nullopt for a channel
    // that is not in here, never 0.
    QHash<int, quint32> m_dcaMask;

    // In-flight requestParameterAsync callbacks, keyed by OMB request id, so a
    // `value` reply can be handed to the caller that asked for it. The DCA
    // sync panel dispatches through this path and waits on the callback.
    QHash<int, ParameterCallback> m_pendingReads;
};

} // namespace OpenMix
