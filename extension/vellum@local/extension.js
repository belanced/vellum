import Clutter from 'gi://Clutter';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';

import {MonitorSync} from './monitorSync.js';
import {IpcClient} from './ipcClient.js';

export default class VellumExtension extends Extension {
    enable() {
        this._actors = new Map();
        this._heldSlots = new Map();

        const coglCtx = Clutter.get_default_backend().get_cogl_context();
        this._ipc = new IpcClient({
            coglCtx,
            onConnected: () => this._monitorSync?.sync(),
            onFrameReady: (connector, slotId, generation, content) =>
                this._onFrameReady(connector, slotId, generation, content),
            onDisconnect: () => this._teardownActors(),
        });
        this._monitorSync = new MonitorSync({
            onTopologyChanged: monitors => this._syncActors(monitors),
            onPolicyChanged: policy => this._ipc.sendPolicy(policy),
        });

        this._monitorSync.enable();
        this._ipc.connect();
    }

    disable() {
        this._monitorSync?.disable();
        this._monitorSync = null;

        this._releaseAllHeldSlots();
        this._ipc?.disconnect();
        this._ipc = null;

        this._teardownActors();
    }

    _onFrameReady(connector, slotId, generation, content) {
        if (connector === 'panoramic' || connector === '*') {
            if (this._actors.size === 0) {
                this._ipc?.releaseSlot(connector, slotId, generation);
                return;
            }
            const prev = this._heldSlots.get(connector);
            for (const actor of this._actors.values()) {
                actor.set_content(content);
            }
            this._heldSlots.set(connector, {slotId, generation});
            if (prev) {
                this._ipc?.releaseSlot(connector, prev.slotId, prev.generation);
            }
            return;
        }

        const actor = this._actors.get(connector) ?? this._actors.values().next().value;
        if (!actor) {
            this._ipc?.releaseSlot(connector, slotId, generation);
            return;
        }

        const prev = this._heldSlots.get(connector);
        actor.set_content(content);
        this._heldSlots.set(connector, {slotId, generation});

        if (prev) {
            this._ipc?.releaseSlot(connector, prev.slotId, prev.generation);
        }
    }

    _syncActors(monitors) {
        this._releaseAllHeldSlots();
        this._teardownActors();
        for (const mon of monitors) {
            const actor = new Clutter.Actor({
                name: `vellum-bg-${mon.connector}`,
                x: mon.x,
                y: mon.y,
                width: mon.width,
                height: mon.height,
                reactive: false,
            });
            Main.layoutManager._backgroundGroup.add_child(actor);
            this._actors.set(mon.connector, actor);
        }
    }

    _releaseAllHeldSlots() {
        if (!this._heldSlots) return;
        for (const [connector, held] of this._heldSlots.entries()) {
            this._ipc?.releaseSlot(connector, held.slotId, held.generation);
        }
        this._heldSlots.clear();
    }

    _teardownActors() {
        if (!this._actors) return;
        for (const actor of this._actors.values()) {
            actor.destroy();
        }
        this._actors.clear();
    }
}
