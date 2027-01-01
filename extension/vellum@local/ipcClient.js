import GLib from 'gi://GLib';
import VellumBridge from 'gi://VellumBridge?version=0.1';

export class IpcClient {
    constructor({coglCtx, onConnected, onFrameReady, onDisconnect, fallbackThreshold = 3}) {
        this._coglCtx = coglCtx;
        this._onConnected = onConnected;
        this._onFrameReady = onFrameReady;
        this._onDisconnect = onDisconnect;
        this._fallbackThreshold = fallbackThreshold;
        this._bridge = null;
        this._signals = [];
        this._reconnectSourceId = 0;
        this._enabled = false;
    }

    connect() {
        this._enabled = true;
        return this._tryConnect();
    }

    _tryConnect() {
        this._clearReconnectTimer();
        if (!this._enabled) return false;

        const runtimeDir = GLib.get_user_runtime_dir();
        const sockPath = GLib.build_filenamev([runtimeDir, 'vellum.sock']);

        try {
            this._cleanupBridge();
            this._bridge = VellumBridge.Bridge.new(this._coglCtx);
            this._bridge.set_fallback_threshold(this._fallbackThreshold);

            this._signals.push(
                this._bridge.connect('frame-ready', (_bridge, connector, slotId, generation, content) => {
                    this._onFrameReady?.(connector, slotId, generation, content);
                }),
            );
            this._signals.push(
                this._bridge.connect('disconnected', () => {
                    this._cleanupBridge();
                    this._onDisconnect?.();
                    this._scheduleReconnect();
                }),
            );

            const ok = this._bridge.connect_socket(sockPath);
            if (ok) {
                this._onConnected?.();
                return true;
            }
        } catch (e) {
            this._cleanupBridge();
            this._onDisconnect?.();
            this._scheduleReconnect();
            return false;
        }

        this._cleanupBridge();
        this._scheduleReconnect();
        return false;
    }

    _scheduleReconnect() {
        if (!this._enabled || this._reconnectSourceId !== 0) return;
        this._reconnectSourceId = GLib.timeout_add_seconds(GLib.PRIORITY_DEFAULT, 2, () => {
            this._reconnectSourceId = 0;
            this._tryConnect();
            return GLib.SOURCE_REMOVE;
        });
    }

    _clearReconnectTimer() {
        if (this._reconnectSourceId !== 0) {
            GLib.source_remove(this._reconnectSourceId);
            this._reconnectSourceId = 0;
        }
    }

    _cleanupBridge() {
        if (this._bridge) {
            for (const id of this._signals) {
                this._bridge.disconnect(id);
            }
            this._signals = [];
            this._bridge.disconnect_socket();
            this._bridge = null;
        }
    }

    disconnect() {
        this._enabled = false;
        this._clearReconnectTimer();
        this._cleanupBridge();
    }

    sendPolicy({connector, paused, fpsCap, scalingMode, reasonFlags}) {
        if (!this._bridge?.is_connected()) return;
        try {
            this._bridge.send_policy(connector, paused, fpsCap, scalingMode, reasonFlags);
        } catch (e) {
            logError(e, '[vellum@local] send_policy failed');
            this.disconnect();
            this._onDisconnect?.();
        }
    }

    releaseSlot(connector, slotId, generation) {
        if (!this._bridge?.is_connected()) return;
        try {
            this._bridge.release_slot(connector, slotId, generation);
        } catch (e) {
            logError(e, '[vellum@local] release_slot failed');
        }
    }
}
