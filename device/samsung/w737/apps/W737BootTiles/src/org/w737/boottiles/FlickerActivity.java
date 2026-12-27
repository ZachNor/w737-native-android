// SPDX-License-Identifier: Apache-2.0
package org.w737.boottiles;

import android.app.Activity;
import android.os.Bundle;
import android.util.TypedValue;
import android.view.Gravity;
import android.widget.LinearLayout;
import android.widget.SeekBar;
import android.widget.Switch;
import android.widget.TextView;

/** The floor of the backlight, to find the lowest one without flicker. Counts from the next frame on. */
public class FlickerActivity extends Activity {
    private static final String SWITCH = "persist.vendor.w737.anti_flicker";
    private static final String FLOOR = "persist.vendor.w737.flicker_floor";
    private static final int LOWEST = 40;
    private static final int STEPS = 400;  // of the backlight
    private TextView label;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        final int space = (int) TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, 32, getResources().getDisplayMetrics());
        final LinearLayout layout = new LinearLayout(this);
        layout.setOrientation(LinearLayout.VERTICAL);
        layout.setGravity(Gravity.CENTER);
        layout.setPadding(space, space, space, space);

        final Switch guard = new Switch(this);
        guard.setText(R.string.flicker);
        guard.setTextSize(24);
        guard.setChecked("1".equals(Properties.get(SWITCH)));
        guard.setOnCheckedChangeListener((view, on) -> Properties.set(SWITCH, on ? "1" : "0"));
        layout.addView(guard);

        label = new TextView(this);
        label.setTextSize(24);
        label.setGravity(Gravity.CENTER);
        label.setPadding(0, space, 0, space / 2);
        layout.addView(label);

        final SeekBar bar = new SeekBar(this);
        bar.setMax(100 - LOWEST);
        final int floor = Math.max(LOWEST, Math.min(100, Properties.number(Properties.get(FLOOR), 60)));
        bar.setProgress(floor - LOWEST);
        show(floor);
        bar.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override
            public void onProgressChanged(SeekBar view, int progress, boolean fromUser) {
                show(LOWEST + progress);
                if (fromUser) Properties.set(FLOOR, Integer.toString(LOWEST + progress));
            }

            @Override
            public void onStartTrackingTouch(SeekBar view) {}

            @Override
            public void onStopTrackingTouch(SeekBar view) {}
        });
        layout.addView(bar, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));

        final TextView hint = new TextView(this);
        hint.setText(R.string.flicker_hint);
        hint.setTextSize(18);
        hint.setPadding(0, space, 0, 0);
        layout.addView(hint);
        setContentView(layout);
    }

    private void show(int floor) {
        label.setText(getString(R.string.flicker_floor, floor, floor * STEPS / 100, STEPS));
    }
}
