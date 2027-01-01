import * as Main from 'resource:///org/gnome/shell/ui/main.js';

export class MonitorSync {
    constructor({onTopologyChanged, onPolicyChanged}) {
        this._onTopologyChanged = onTopologyChanged;
        this._onPolicyChanged = onPolicyChanged;
        this._signals = [];
        this._monitors = [];
    }

    enable() {
        this._signals.push([
            Main.layoutManager,
            Main.layoutManager.connect('monitors-changed', () => {
                this._emitTopology();
                this._emitPolicies();
            }),
        ]);
        this._signals.push([
            global.display,
            global.display.connect('in-fullscreen-changed', () => this._emitPolicies()),
        ]);
        if (Main.screenShield) {
            this._signals.push([
                Main.screenShield,
                Main.screenShield.connect('locked-changed', () => this._emitPolicies()),
            ]);
        }

        const monitorManager = global.backend?.get_monitor_manager?.();
        if (monitorManager) {
            this._signals.push([
                monitorManager,
                monitorManager.connect('power-save-mode-changed', () => this._emitPolicies()),
            ]);
        }

        this.sync();
    }

    sync() {
        this._emitTopology();
        this._emitPolicies();
    }

    disable() {
        for (const [obj, id] of this._signals) {
            obj.disconnect(id);
        }
        this._signals = [];
        this._monitors = [];
    }

    _emitTopology() {
        const raw = Main.layoutManager.monitors;
        let minX = Infinity;
        let minY = Infinity;
        let maxX = -Infinity;
        let maxY = -Infinity;

        for (const m of raw) {
            minX = Math.min(minX, m.x);
            minY = Math.min(minY, m.y);
            maxX = Math.max(maxX, m.x + m.width);
            maxY = Math.max(maxY, m.y + m.height);
        }
        const spanWidth = Number.isFinite(maxX - minX) ? maxX - minX : 0;
        const spanHeight = Number.isFinite(maxY - minY) ? maxY - minY : 0;

        this._monitors = raw.map((mon, idx) => ({
            index: idx,
            connector: `monitor-${idx}`,
            x: mon.x,
            y: mon.y,
            width: mon.width,
            height: mon.height,
            inFullscreen: mon.inFullscreen,
            spanX: mon.x - (Number.isFinite(minX) ? minX : 0),
            spanY: mon.y - (Number.isFinite(minY) ? minY : 0),
            spanWidth,
            spanHeight,
        }));

        this._onTopologyChanged(this._monitors);
    }

    _emitPolicies() {
        const locked = Boolean(Main.screenShield?.locked);
        const monitorManager = global.backend?.get_monitor_manager?.();
        const dpmsOff = monitorManager?.get_power_save_mode
            ? monitorManager.get_power_save_mode() > 0
            : false;

        // Global session/power policy (screen lock or DPMS off pauses all outputs).
        this._onPolicyChanged({
            connector: '*',
            paused: locked || dpmsOff,
            fpsCap: 0,
            scalingMode: 1,
            reasonFlags: (locked ? 2 : 0) | (dpmsOff ? 4 : 0),
        });

        // Per-output fullscreen auto-pause policy.
        for (const mon of Main.layoutManager.monitors) {
            const idx = mon.index;
            const entry = this._monitors[idx];
            if (!entry) continue;
            this._onPolicyChanged({
                connector: entry.connector,
                paused: Boolean(mon.inFullscreen),
                fpsCap: 0,
                scalingMode: 1,
                reasonFlags: mon.inFullscreen ? 1 : 0,
            });
        }
    }
}
