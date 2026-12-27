// SPDX-License-Identifier: Apache-2.0
package org.w737.boottiles;

import android.app.Activity;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.io.BufferedReader;
import java.io.IOException;
import java.io.InputStreamReader;

/** One button for the GPS test outdoors. The work is done by /vendor/bin/hw/w737-gps-probe, which also keeps the file. */
public class GpsActivity extends Activity {
    private final Handler handler = new Handler(Looper.getMainLooper());
    private final Runnable tick = this::refresh;
    private Button button;
    private TextView text;
    private boolean running;
    private int waiting;  // seconds since the button, until the program answers

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        final int space = (int) TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, 32, getResources().getDisplayMetrics());
        final LinearLayout layout = new LinearLayout(this);
        layout.setOrientation(LinearLayout.VERTICAL);
        layout.setGravity(Gravity.CENTER);
        layout.setPadding(space, space, space, space);
        text = new TextView(this);
        text.setTextSize(26);
        text.setGravity(Gravity.CENTER);
        text.setPadding(0, 0, 0, space);
        button = new Button(this);
        button.setTextSize(30);
        button.setPadding(space * 2, space, space * 2, space);
        button.setOnClickListener(view -> {
            final boolean start = !running;
            if (start) set("vendor.w737.gps_test", "0");  // init only sees a change
            set("vendor.w737.gps_test", start ? "1" : "0");
            waiting = start ? 5 : 0;
            refresh();
        });
        layout.addView(text);
        layout.addView(button, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT));
        setContentView(layout);
    }

    @Override
    protected void onResume() {
        super.onResume();
        refresh();
    }

    @Override
    protected void onPause() {
        super.onPause();
        handler.removeCallbacks(tick);
    }

    private void refresh() {
        handler.removeCallbacks(tick);
        final String[] f = get("vendor.w737.gps_status").split("\\|");
        final boolean asked = "1".equals(get("vendor.w737.gps_test"));
        running = asked && (f[0].equals("run") || f[0].equals("start") || waiting > 0);
        if (waiting > 0) --waiting;
        if (asked && f[0].equals("run") && f.length >= 9) {
            final int seconds = number(f[1]);
            final int fix = number(f[6]);
            text.setText(getString(R.string.gps_run, seconds / 60, seconds % 60, number(f[3]), number(f[2]), number(f[5]))
                    + "\n" + (fix >= 0 ? getString(R.string.gps_fix, fix, number(f[7])) : getString(R.string.gps_no_fix)));
        } else if (f[0].equals("error")) {
            text.setText(getString(R.string.gps_error, f.length > 1 ? f[1] : "?"));
            running = false;
        } else if (running) {
            text.setText(R.string.gps_starting);
        } else if (f[0].equals("done") && f.length >= 5) {
            final int fix = number(f[3]);
            text.setText(getString(fix >= 0 ? R.string.gps_done_fix : R.string.gps_done_none, number(f[2]), fix, number(f[4])));
        } else {
            text.setText(R.string.gps_hint);
        }
        button.setText(running ? R.string.gps_stop : R.string.gps_start);
        handler.postDelayed(tick, 1000);
    }

    private static int number(String value) {
        try {
            return Integer.parseInt(value);
        } catch (NumberFormatException e) {
            return -1;
        }
    }

    private static void set(String property, String value) {
        try {
            new ProcessBuilder("/system/bin/setprop", property, value).start().waitFor();
        } catch (IOException | InterruptedException e) {
            Log.e("w737_gps", "setprop", e);
        }
    }

    private static String get(String property) {
        try {
            final Process process = new ProcessBuilder("/system/bin/getprop", property).start();
            try (BufferedReader reader = new BufferedReader(new InputStreamReader(process.getInputStream()))) {
                final String line = reader.readLine();
                return line == null ? "" : line;
            }
        } catch (IOException e) {
            Log.e("w737_gps", "getprop", e);
            return "";
        }
    }
}
