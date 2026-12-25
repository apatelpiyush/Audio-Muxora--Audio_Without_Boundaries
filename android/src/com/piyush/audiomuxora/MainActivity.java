package com.piyush.audiomuxora;

import android.Manifest;
import android.annotation.SuppressLint;
import android.app.Activity;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.media.projection.MediaProjectionManager;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.webkit.JavascriptInterface;
import android.webkit.WebSettings;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.Toast;

import java.util.ArrayList;
import java.util.List;

/**
 * Main Activity hosting the Audio-Muxora studio-rack WebView UI and native AndroidBridge.
 */
public final class MainActivity extends Activity {
    private static final int REQ_PERMISSIONS = 2001;
    private static final int REQ_MEDIA_PROJECTION = 2002;

    public static final String UPI_ID = "apatelpiyush-2@oksbi";
    public static final String PAYEE_NAME = "Piyush A Patel";
    public static final String UPI_URI = "upi://pay?pa=apatelpiyush-2@oksbi&pn=Piyush%20A%20Patel&tn=Audio-Muxora%20Coffee&cu=INR";

    private WebView webView;
    private MuxEngine engine;

    @SuppressLint({"SetJavaScriptEnabled", "AddJavascriptInterface"})
    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        engine = MuxEngine.getInstance(this);

        requestNeededPermissions();

        webView = new WebView(this);
        webView.setBackgroundColor(0xFF101113);
        WebSettings settings = webView.getSettings();
        settings.setJavaScriptEnabled(true);
        settings.setDomStorageEnabled(true);
        settings.setAllowFileAccess(true);
        settings.setUseWideViewPort(true);
        settings.setLoadWithOverviewMode(true);
        settings.setTextZoom(100);

        webView.setWebViewClient(new WebViewClient());
        webView.addJavascriptInterface(new AndroidBridge(), "AndroidBridge");
        setContentView(webView);
        webView.loadUrl("file:///android_asset/index.html");
    }

    private void requestNeededPermissions() {
        List<String> needed = new ArrayList<>();
        if (checkSelfPermission(Manifest.permission.RECORD_AUDIO) != PackageManager.PERMISSION_GRANTED) {
            needed.add(Manifest.permission.RECORD_AUDIO);
        }
        if (Build.VERSION.SDK_INT >= 31 &&
                checkSelfPermission(Manifest.permission.BLUETOOTH_CONNECT) != PackageManager.PERMISSION_GRANTED) {
            needed.add(Manifest.permission.BLUETOOTH_CONNECT);
        }
        if (Build.VERSION.SDK_INT >= 33 &&
                checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED) {
            needed.add(Manifest.permission.POST_NOTIFICATIONS);
        }
        if (!needed.isEmpty()) {
            requestPermissions(needed.toArray(new String[0]), REQ_PERMISSIONS);
        }
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        if (requestCode == REQ_PERMISSIONS) {
            engine.refreshDevices();
        }
    }

    private void launchMediaProjectionPrompt() {
        if (checkSelfPermission(Manifest.permission.RECORD_AUDIO) != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(new String[]{Manifest.permission.RECORD_AUDIO}, REQ_PERMISSIONS);
            Toast.makeText(this, "Grant Audio permission first, then tap Start Muxing.", Toast.LENGTH_LONG).show();
            return;
        }
        MediaProjectionManager mpm = (MediaProjectionManager) getSystemService(Context.MEDIA_PROJECTION_SERVICE);
        if (mpm == null) {
            Toast.makeText(this, "MediaProjection not available on this device.", Toast.LENGTH_LONG).show();
            return;
        }
        startActivityForResult(mpm.createScreenCaptureIntent(), REQ_MEDIA_PROJECTION);
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode == REQ_MEDIA_PROJECTION) {
            if (resultCode == RESULT_OK && data != null) {
                Intent svc = new Intent(this, MuxService.class)
                        .setAction(MuxService.ACTION_START)
                        .putExtra(MuxService.EXTRA_RESULT_CODE, resultCode)
                        .putExtra(MuxService.EXTRA_RESULT_DATA, data);
                if (Build.VERSION.SDK_INT >= 26) {
                    startForegroundService(svc);
                } else {
                    startService(svc);
                }
            } else {
                Toast.makeText(this, "Audio capture permission cancelled.", Toast.LENGTH_SHORT).show();
            }
        }
    }

    @Override
    public void onBackPressed() {
        if (webView != null) {
            webView.evaluateJavascript("window.__handleAndroidBack && window.__handleAndroidBack()", value -> {
                if (!"true".equals(value)) {
                    super.onBackPressed();
                }
            });
            return;
        }
        super.onBackPressed();
    }

    private final class AndroidBridge {
        @JavascriptInterface
        public String getState() {
            return engine.stateJson();
        }

        @JavascriptInterface
        public String refreshDevices() {
            engine.refreshDevices();
            return engine.stateJson();
        }

        @JavascriptInterface
        public void startMuxing() {
            runOnUiThread(() -> launchMediaProjectionPrompt());
        }

        @JavascriptInterface
        public void stopMuxing() {
            Intent svc = new Intent(MainActivity.this, MuxService.class).setAction(MuxService.ACTION_STOP);
            stopService(svc);
            engine.stopMuxing();
        }

        @JavascriptInterface
        public String setDeviceEnabled(String key, boolean enabled) {
            engine.setDeviceEnabled(key, enabled);
            return engine.stateJson();
        }

        @JavascriptInterface
        public void setDeviceDelay(String key, int delayMs) {
            engine.setDeviceDelay(key, delayMs);
        }

        @JavascriptInterface
        public void setDeviceVolume(String key, float volume) {
            engine.setDeviceVolume(key, volume);
        }

        @JavascriptInterface
        public void setDeviceMute(String key, boolean muted) {
            engine.setDeviceMute(key, muted);
        }

        @JavascriptInterface
        public String setPreset(String key) {
            engine.setPreset(key);
            return engine.stateJson();
        }

        @JavascriptInterface
        public String selectAll() {
            engine.selectAll();
            return engine.stateJson();
        }

        @JavascriptInterface
        public String autoAlign() {
            return engine.autoAlignEnabled().toString();
        }

        @JavascriptInterface
        public void playSyncPing() {
            engine.triggerSyncPing();
        }

        @JavascriptInterface
        public void copyUpiId() {
            runOnUiThread(() -> {
                ClipboardManager cm = (ClipboardManager) getSystemService(Context.CLIPBOARD_SERVICE);
                if (cm != null) {
                    cm.setPrimaryClip(ClipData.newPlainText("UPI ID", UPI_ID));
                    Toast.makeText(MainActivity.this, "Copied: " + UPI_ID, Toast.LENGTH_SHORT).show();
                }
            });
        }

        @JavascriptInterface
        public void openUpiPay() {
            runOnUiThread(() -> {
                try {
                    Intent intent = new Intent(Intent.ACTION_VIEW, Uri.parse(UPI_URI));
                    Intent chooser = Intent.createChooser(intent, "Pay with UPI App");
                    startActivity(chooser);
                } catch (Throwable t) {
                    Toast.makeText(MainActivity.this, "No UPI app found. Copy ID: " + UPI_ID, Toast.LENGTH_LONG).show();
                }
            });
        }

        @JavascriptInterface
        public void openBluetoothSettings() {
            runOnUiThread(() -> {
                try {
                    startActivity(new Intent(android.provider.Settings.ACTION_BLUETOOTH_SETTINGS));
                } catch (Throwable t) {
                    Toast.makeText(MainActivity.this, "Could not open Bluetooth settings", Toast.LENGTH_SHORT).show();
                }
            });
        }

        @JavascriptInterface
        public void openAudioSharingSettings() {
            runOnUiThread(() -> {
                String[] actions = new String[]{
                        "android.settings.BLUETOOTH_LE_AUDIO_BROADCAST",
                        "android.settings.AUDIO_SHARING_SETTINGS",
                        android.provider.Settings.ACTION_BLUETOOTH_SETTINGS
                };
                for (String action : actions) {
                    try {
                        startActivity(new Intent(action));
                        return;
                    } catch (Throwable ignored) {
                    }
                }
                Toast.makeText(MainActivity.this, "Audio Sharing settings not available on this phone", Toast.LENGTH_SHORT).show();
            });
        }

        @JavascriptInterface
        public void exitApp() {
            runOnUiThread(() -> {
                stopMuxing();
                finishAffinity();
                System.exit(0);
            });
        }
    }
}
