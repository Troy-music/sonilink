package com.sonilink.app;

import android.content.Intent;
import android.net.Uri;
import android.os.Bundle;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.EditText;
import android.widget.ListView;
import android.widget.TextView;

import androidx.appcompat.app.AlertDialog;
import androidx.appcompat.app.AppCompatActivity;

import java.util.ArrayList;
import java.util.List;

public class MainActivity extends AppCompatActivity implements SonilinkClient.Callback {

    private TextView txtStatus;
    private Button btnDiscover;
    private ListView listServers;
    private EditText editHost;
    private EditText editCode;
    private Button btnConnect;
    private Button btnCheckUpdates;

    private static final String APP_VERSION = "1.2.0";

    private SonilinkClient client;
    private ArrayAdapter<SonilinkClient.DiscoveredServer> adapter;
    private final List<SonilinkClient.DiscoveredServer> servers = new ArrayList<>();
    private String lastAnnounced = "";
    private int selectedPort = SonilinkClient.CONTROL_PORT;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        setContentView(R.layout.activity_main);

        txtStatus   = findViewById(R.id.txtStatus);
        btnDiscover = findViewById(R.id.btnDiscover);
        listServers = findViewById(R.id.listServers);
        editHost    = findViewById(R.id.editHost);
        editCode        = findViewById(R.id.editCode);
        btnConnect      = findViewById(R.id.btnConnect);
        btnCheckUpdates = findViewById(R.id.btnCheckUpdates);

        btnCheckUpdates.setOnClickListener(v -> {
            btnCheckUpdates.setEnabled(false);
            announce("Checking for updates...");
            UpdateChecker.checkAsync(APP_VERSION, result -> runOnUiThread(() -> {
                btnCheckUpdates.setEnabled(true);
                if (!result.success) {
                    announce(result.errorMessage);
                } else if (result.updateAvailable) {
                    String msg = "Sonilink update available: version " + result.latestVersion
                            + " (you have " + result.currentVersion + ").";
                    announce(msg);
                    new AlertDialog.Builder(MainActivity.this)
                            .setTitle("Update Available")
                            .setMessage(msg + "\n\nWould you like to download the new version?")
                            .setPositiveButton("Download", (d, w) -> {
                                Intent intent = new Intent(Intent.ACTION_VIEW, Uri.parse(result.downloadUrl));
                                startActivity(intent);
                            })
                            .setNegativeButton("Later", null)
                            .show();
                } else {
                    announce("Sonilink is up to date (version " + result.currentVersion + ").");
                }
            }));
        });

        adapter = new ArrayAdapter<>(this, android.R.layout.simple_list_item_1, servers);
        listServers.setAdapter(adapter);

        client = new SonilinkClient(getApplicationContext(), this);

        listServers.setOnItemClickListener((parent, view, position, id) -> {
            SonilinkClient.DiscoveredServer s = servers.get(position);
            editHost.setText(s.ip);
            selectedPort = s.tcpPort;
            announce("Selected " + s.name + ". Enter the 6-digit pairing code and press Connect.");
            editCode.requestFocus();
        });

        btnDiscover.setOnClickListener(v -> {
            announce("Scanning local Wi-Fi network for Sonilink studios.");
            btnDiscover.setEnabled(false);
            client.discoverServersAsync();
        });

        btnConnect.setOnClickListener(v -> {
            if (client.isConnected()) {
                client.disconnect();
                return;
            }
            String host = editHost.getText().toString().trim();
            String code = editCode.getText().toString().trim();

            if (host.isEmpty()) {
                announce("Please select a discovered studio or enter its IP address.");
                editHost.requestFocus();
                return;
            }
            if (code.length() != 6) {
                announce("Please enter the 6-digit pairing code shown in REAPER.");
                editCode.requestFocus();
                return;
            }

            btnConnect.setEnabled(false);
            client.connectAsync(host, selectedPort, code);
        });

        // Automatically scan on launch for effortless TalkBack UX
        client.discoverServersAsync();
    }

    private void announce(String msg) {
        if (msg == null || msg.isEmpty() || msg.equals(lastAnnounced)) return;
        lastAnnounced = msg;
        txtStatus.setText(msg);
        txtStatus.announceForAccessibility(msg);
    }

    @Override
    public void onStatus(String message) {
        runOnUiThread(() -> announce(message));
    }

    @Override
    public void onServersFound(List<SonilinkClient.DiscoveredServer> found) {
        runOnUiThread(() -> {
            btnDiscover.setEnabled(true);
            servers.clear();
            servers.addAll(found);
            adapter.notifyDataSetChanged();

            if (found.isEmpty()) {
                announce("No studios found automatically. Ensure Wi-Fi is connected and streaming is started, or type the studio IP address.");
            } else {
                announce("Found " + found.size() + " Sonilink studio" + (found.size() == 1 ? "" : "s") + ". Select one from the list.");
            }
        });
    }

    @Override
    public void onConnected(String serverName, int sampleRate, int channels) {
        runOnUiThread(() -> {
            btnConnect.setEnabled(true);
            btnConnect.setText(R.string.btn_disconnect);
            btnDiscover.setEnabled(false);
            editHost.setEnabled(false);
            editCode.setEnabled(false);
            String mode = (channels == 1) ? "mono" : "stereo";
            announce("Connected to " + serverName + ". Receiving " + (sampleRate / 1000) + " kilohertz " + mode + " audio.");
        });
    }

    @Override
    public void onDisconnected(String reason) {
        runOnUiThread(() -> {
            btnConnect.setEnabled(true);
            btnConnect.setText(R.string.btn_connect);
            btnDiscover.setEnabled(true);
            editHost.setEnabled(true);
            editCode.setEnabled(true);
            announce(reason);
        });
    }

    @Override
    protected void onDestroy() {
        super.onDestroy();
        if (client != null && client.isConnected()) {
            client.disconnect();
        }
    }
}
