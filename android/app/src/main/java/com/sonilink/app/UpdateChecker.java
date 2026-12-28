package com.sonilink.app;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.BufferedReader;
import java.io.InputStreamReader;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;

public class UpdateChecker {

    private static final String GITHUB_API_LATEST =
            "https://api.github.com/repos/Troy-music/sonilink/releases/latest";
    private static final String GITHUB_RELEASES_PAGE =
            "https://github.com/Troy-music/sonilink/releases/latest";

    public static class Result {
        public final boolean success;
        public final boolean updateAvailable;
        public final String currentVersion;
        public final String latestVersion;
        public final String downloadUrl;
        public final String errorMessage;

        public Result(boolean success, boolean updateAvailable, String currentVersion,
                      String latestVersion, String downloadUrl, String errorMessage) {
            this.success = success;
            this.updateAvailable = updateAvailable;
            this.currentVersion = currentVersion;
            this.latestVersion = latestVersion;
            this.downloadUrl = downloadUrl;
            this.errorMessage = errorMessage;
        }
    }

    public interface Callback {
        void onResult(Result result);
    }

    public static void checkAsync(String currentVersion, Callback callback) {
        new Thread(() -> {
            String cur = normalizeVersion(currentVersion);
            HttpURLConnection conn = null;
            try {
                URL url = new URL(GITHUB_API_LATEST);
                conn = (HttpURLConnection) url.openConnection();
                conn.setRequestMethod("GET");
                conn.setConnectTimeout(6000);
                conn.setReadTimeout(8000);
                conn.setRequestProperty("Accept", "application/vnd.github+json");
                conn.setRequestProperty("User-Agent", "Sonilink-Android-Updater/" + cur);

                int code = conn.getResponseCode();
                if (code != 200) {
                    callback.onResult(new Result(false, false, cur, "", GITHUB_RELEASES_PAGE,
                            "Update check failed (HTTP " + code + ")."));
                    return;
                }

                BufferedReader reader = new BufferedReader(
                        new InputStreamReader(conn.getInputStream(), StandardCharsets.UTF_8));
                StringBuilder sb = new StringBuilder();
                String line;
                while ((line = reader.readLine()) != null) {
                    sb.append(line);
                }
                reader.close();

                JSONObject obj = new JSONObject(sb.toString());
                String latest = normalizeVersion(obj.optString("tag_name", ""));
                if (latest.isEmpty()) {
                    callback.onResult(new Result(false, false, cur, "", GITHUB_RELEASES_PAGE,
                            "Could not read latest version from GitHub."));
                    return;
                }

                String downloadUrl = obj.optString("html_url", GITHUB_RELEASES_PAGE);
                JSONArray assets = obj.optJSONArray("assets");
                if (assets != null) {
                    for (int i = 0; i < assets.length(); i++) {
                        JSONObject asset = assets.getJSONObject(i);
                        String name = asset.optString("name", "").toLowerCase();
                        if (name.endsWith(".apk") && name.contains("sonilink")) {
                            String assetUrl = asset.optString("browser_download_url", "");
                            if (!assetUrl.isEmpty()) {
                                downloadUrl = assetUrl;
                                break;
                            }
                        }
                    }
                }

                boolean newer = isNewerVersion(latest, cur);
                callback.onResult(new Result(true, newer, cur, latest, downloadUrl, ""));
            } catch (Exception e) {
                callback.onResult(new Result(false, false, cur, "", GITHUB_RELEASES_PAGE,
                        "Could not check for updates. Check your internet connection."));
            } finally {
                if (conn != null) conn.disconnect();
            }
        }, "Sonilink-UpdateCheck").start();
    }

    public static String normalizeVersion(String v) {
        if (v == null) return "0.0.0";
        String s = v.trim();
        while (s.startsWith("v") || s.startsWith("V")) {
            s = s.substring(1);
        }
        return s;
    }

    public static boolean isNewerVersion(String candidate, String current) {
        int[] a = parseParts(candidate);
        int[] b = parseParts(current);
        for (int i = 0; i < 3; i++) {
            if (a[i] != b[i]) return a[i] > b[i];
        }
        return false;
    }

    private static int[] parseParts(String ver) {
        int[] out = new int[]{0, 0, 0};
        String[] segs = normalizeVersion(ver).split("\\.");
        for (int i = 0; i < Math.min(3, segs.length); i++) {
            try {
                out[i] = Integer.parseInt(segs[i].replaceAll("[^0-9].*", ""));
            } catch (NumberFormatException ignored) {
                out[i] = 0;
            }
        }
        return out;
    }
}
