// SPDX-License-Identifier: Apache-2.0
package org.w737.boottiles;

import android.util.Log;

import java.io.BufferedReader;
import java.io.IOException;
import java.io.InputStreamReader;

/** The switches of this image are system properties; applications have no API for them. */
final class Properties {
    private Properties() {}

    static void set(String property, String value) {
        try {
            new ProcessBuilder("/system/bin/setprop", property, value).start().waitFor();
        } catch (IOException | InterruptedException e) {
            Log.e("w737_tiles", "setprop", e);
        }
    }

    static String get(String property) {
        try {
            final Process process = new ProcessBuilder("/system/bin/getprop", property).start();
            try (BufferedReader reader = new BufferedReader(new InputStreamReader(process.getInputStream()))) {
                final String line = reader.readLine();
                return line == null ? "" : line;
            }
        } catch (IOException e) {
            Log.e("w737_tiles", "getprop", e);
            return "";
        }
    }

    static int number(String value, int otherwise) {
        try {
            return Integer.parseInt(value);
        } catch (NumberFormatException e) {
            return otherwise;
        }
    }
}
