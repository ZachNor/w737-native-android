// SPDX-License-Identifier: Apache-2.0
package org.w737.boottiles;

import android.app.AlertDialog;
import android.service.quicksettings.Tile;
import android.service.quicksettings.TileService;
import android.util.Log;

import java.io.IOException;

/** Asks, then hands the choice to init (etc/init/w737-boot-choice.rc), which stores it for GRUB and restarts. */
abstract class BootTile extends TileService {
    private final String choice;
    private final int name;

    BootTile(String choice, int name) {
        this.choice = choice;
        this.name = name;
    }

    @Override
    public void onStartListening() {
        final Tile tile = getQsTile();
        if (tile == null) return;
        tile.setState(Tile.STATE_INACTIVE);
        tile.setSubtitle(getString(R.string.restart));
        tile.updateTile();
    }

    @Override
    public void onClick() {
        unlockAndRun(() -> showDialog(new AlertDialog.Builder(this)
                .setTitle(getString(R.string.question, getString(name)))
                .setMessage(R.string.explain)
                .setPositiveButton(R.string.restart, (dialog, which) -> restart())
                .setNegativeButton(R.string.cancel, null)
                .create()));
    }

    private void restart() {
        try {
            new ProcessBuilder("/system/bin/setprop", "vendor.w737.boot_choice", choice).start();
        } catch (IOException e) {
            Log.e("w737_boot", "setprop", e);
        }
    }
}
