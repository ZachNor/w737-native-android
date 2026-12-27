// SPDX-License-Identifier: Apache-2.0
package org.w737.boottiles;

import android.service.quicksettings.Tile;
import android.service.quicksettings.TileService;

/** On or off: a persistent property that init and the services of this image act on. */
abstract class SwitchTile extends TileService {
    private final String property;
    private final int on;
    private final int off;

    SwitchTile(String property, int on, int off) {
        this.property = property;
        this.on = on;
        this.off = off;
    }

    @Override
    public void onStartListening() {
        show();
    }

    @Override
    public void onClick() {
        Properties.set(property, isOn() ? "0" : "1");
        show();
    }

    private boolean isOn() {
        return "1".equals(Properties.get(property));
    }

    private void show() {
        final Tile tile = getQsTile();
        if (tile == null) return;
        final boolean active = isOn();
        tile.setState(active ? Tile.STATE_ACTIVE : Tile.STATE_INACTIVE);
        tile.setSubtitle(getString(active ? on : off));
        tile.updateTile();
    }
}
