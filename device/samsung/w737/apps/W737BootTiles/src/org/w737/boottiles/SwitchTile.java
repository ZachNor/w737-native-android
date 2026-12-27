// SPDX-License-Identifier: Apache-2.0
package org.w737.boottiles;

import android.service.quicksettings.Tile;
import android.service.quicksettings.TileService;
import android.util.Log;

import java.io.BufferedReader;
import java.io.IOException;
import java.io.InputStreamReader;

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
        show(isOn());
    }

    @Override
    public void onClick() {
        final boolean next = !isOn();
        try {
            new ProcessBuilder("/system/bin/setprop", property, next ? "1" : "0").start().waitFor();
        } catch (IOException | InterruptedException e) {
            Log.e("w737_tiles", "setprop", e);
        }
        show(isOn());
    }

    private void show(boolean active) {
        final Tile tile = getQsTile();
        if (tile == null) return;
        tile.setState(active ? Tile.STATE_ACTIVE : Tile.STATE_INACTIVE);
        tile.setSubtitle(getString(active ? on : off));
        tile.updateTile();
    }

    private boolean isOn() {
        try {
            final Process process = new ProcessBuilder("/system/bin/getprop", property).start();
            try (BufferedReader reader = new BufferedReader(new InputStreamReader(process.getInputStream()))) {
                return "1".equals(reader.readLine());
            }
        } catch (IOException e) {
            Log.e("w737_tiles", "getprop", e);
            return false;
        }
    }
}
