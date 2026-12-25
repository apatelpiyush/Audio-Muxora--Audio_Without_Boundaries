package com.piyush.audiomuxora;

import android.annotation.SuppressLint;
import android.bluetooth.BluetoothAdapter;
import android.bluetooth.BluetoothDevice;
import android.bluetooth.BluetoothManager;
import android.bluetooth.BluetoothProfile;
import android.bluetooth.BluetoothStatusCodes;
import android.content.Context;
import android.media.AudioAttributes;
import android.media.AudioDeviceCallback;
import android.media.AudioDeviceInfo;
import android.media.AudioFormat;
import android.media.AudioManager;
import android.media.AudioPlaybackCaptureConfiguration;
import android.media.AudioRecord;
import android.media.AudioTrack;
import android.media.projection.MediaProjection;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.os.Process;

import org.json.JSONArray;
import org.json.JSONObject;

import java.util.ArrayList;
import java.util.Collections;
import java.util.Comparator;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicLong;

/**
 * Real-time Android multi-output audio engine mirroring Audio-Muxora's C++20 DSP core:
 *  - Discovers connected output devices via AudioManager.getDevices(GET_DEVICES_OUTPUTS)
 *  - Captures system playback audio via AudioPlaybackCaptureConfiguration (MediaProjection)
 *  - Routes through per-device circular delay lines (0-1000 ms, 10 ms click-free crossfade),
 *    smoothed volume/mute ramps (~8 ms), tanh soft-clip limiter, and 3-pulse Sync Ping mixer
 *  - Pins one AudioTrack per enabled output via setPreferredDevice(AudioDeviceInfo)
 */
public final class MuxEngine {
    public static final int SAMPLE_RATE = 48000;
    public static final int CHANNELS = 2;
    public static final int MAX_DELAY_MS = 1000;

    private static volatile MuxEngine instance;

    public static synchronized MuxEngine getInstance(Context ctx) {
        if (instance == null) {
            instance = new MuxEngine(ctx.getApplicationContext());
        }
        return instance;
    }

    private static final class Preset {
        final String key;
        final String label;
        final String description;
        final int blockFrames;

        Preset(String key, String label, String description, int blockFrames) {
            this.key = key;
            this.label = label;
            this.description = description;
            this.blockFrames = blockFrames;
        }
    }

    private static final Preset[] PRESETS = new Preset[]{
            new Preset("ultra", "Ultra-Low", "~10 ms buffer — fastest for wired/USB", 256),
            new Preset("low", "Low", "~20 ms buffer — great default for mixed setups", 512),
            new Preset("balanced", "Balanced", "~40 ms buffer — smoother for Bluetooth", 1024),
            new Preset("auto", "Auto", "Android chooses the safest buffer size", 512),
    };

    private static final class DeviceState {
        final String key;
        final int deviceId;
        final int type;
        final String kind;
        final String badge;
        final String description;
        final int estimatedLatencyMs;
        final boolean isClassicA2dp;
        AudioDeviceInfo info;

        boolean enabled;
        int delayMs;
        float volume = 1.0f;
        boolean muted;

        DeviceState(String key, AudioDeviceInfo info, String kind, String badge, String desc, int estMs, boolean isClassicA2dp) {
            this.key = key;
            this.deviceId = info != null ? info.getId() : -1;
            this.type = info != null ? info.getType() : AudioDeviceInfo.TYPE_BLUETOOTH_A2DP;
            this.kind = kind;
            this.badge = badge;
            this.description = desc;
            this.estimatedLatencyMs = estMs;
            this.isClassicA2dp = isClassicA2dp;
            this.info = info;
        }

        boolean isStandbyOnly() {
            return info == null;
        }
    }

    private static final class ChannelProcessor {
        private final int maxDelayFrames = SAMPLE_RATE * MAX_DELAY_MS / 1000 + 256;
        private final float[] ring = new float[maxDelayFrames * 2];
        private int writeFrame = 0;

        private final AtomicInteger targetDelayFrames = new AtomicInteger(0);
        private int activeDelayFrames = 0;
        private int oldDelayFrames = 0;
        private final int crossfadeLen = Math.max(64, SAMPLE_RATE / 100); // 10 ms
        private int crossfadePos = crossfadeLen;

        private volatile float targetVolume = 1.0f;
        private volatile boolean muted = false;
        private float currentGain = 1.0f;
        private final float gainCoeff = (float) (1.0 - Math.exp(-1.0 / (SAMPLE_RATE * 0.008)));

        void setDelayMs(int ms) {
            int clamped = Math.max(0, Math.min(MAX_DELAY_MS, ms));
            int frames = Math.min(maxDelayFrames - 1, Math.round(clamped * (SAMPLE_RATE / 1000.0f)));
            targetDelayFrames.set(frames);
        }

        void setVolume(float vol) {
            targetVolume = Math.max(0.0f, Math.min(1.5f, vol));
        }

        void setMuted(boolean m) {
            muted = m;
        }

        void reset() {
            java.util.Arrays.fill(ring, 0.0f);
            writeFrame = 0;
            activeDelayFrames = targetDelayFrames.get();
            oldDelayFrames = activeDelayFrames;
            crossfadePos = crossfadeLen;
            currentGain = muted ? 0.0f : targetVolume;
        }

        void processStereo(float[] in, float[] out, int frames) {
            int desiredDelay = targetDelayFrames.get();
            float desiredGain = muted ? 0.0f : targetVolume;

            if (desiredDelay != activeDelayFrames && crossfadePos >= crossfadeLen) {
                oldDelayFrames = activeDelayFrames;
                activeDelayFrames = desiredDelay;
                crossfadePos = 0;
            }

            for (int f = 0; f < frames; f++) {
                float inL = in[f * 2];
                float inR = in[f * 2 + 1];

                int wIdx = writeFrame * 2;
                ring[wIdx] = inL;
                ring[wIdx + 1] = inR;

                int rIdx = ((writeFrame + maxDelayFrames - activeDelayFrames) % maxDelayFrames) * 2;
                float dryL = ring[rIdx];
                float dryR = ring[rIdx + 1];

                if (crossfadePos < crossfadeLen) {
                    int oIdx = ((writeFrame + maxDelayFrames - oldDelayFrames) % maxDelayFrames) * 2;
                    float alpha = (float) crossfadePos / (float) crossfadeLen;
                    dryL = ring[oIdx] * (1.0f - alpha) + dryL * alpha;
                    dryR = ring[oIdx + 1] * (1.0f - alpha) + dryR * alpha;
                    crossfadePos++;
                }

                currentGain += (desiredGain - currentGain) * gainCoeff;
                if (Math.abs(currentGain - desiredGain) < 1e-5f) {
                    currentGain = desiredGain;
                }

                out[f * 2] = softLimit(dryL * currentGain);
                out[f * 2 + 1] = softLimit(dryR * currentGain);
                writeFrame = (writeFrame + 1) % maxDelayFrames;
            }
        }
    }

    private static final class OutputBranch {
        final String key;
        final AudioDeviceInfo deviceInfo;
        final AudioTrack track;
        final ChannelProcessor dsp = new ChannelProcessor();
        final float[] scratch;
        final AtomicLong droppedBlocks = new AtomicLong(0);

        OutputBranch(String key, AudioDeviceInfo deviceInfo, AudioTrack track, int maxFrames) {
            this.key = key;
            this.deviceInfo = deviceInfo;
            this.track = track;
            this.scratch = new float[maxFrames * 2];
        }

        void release() {
            try {
                track.pause();
                track.flush();
                track.release();
            } catch (Throwable ignored) {
            }
        }
    }

    private static final class SyncPingGenerator {
        private final int pulseLen = SAMPLE_RATE * 35 / 1000;
        private final int intervalLen = SAMPLE_RATE * 520 / 1000;
        private final int pulseCount = 3;
        private final AtomicBoolean pending = new AtomicBoolean(false);
        private boolean active = false;
        private int cursor = 0;

        void trigger() {
            pending.set(true);
        }

        boolean isPlaying() {
            return active || pending.get();
        }

        void mixIntoStereo(float[] buf, int frames) {
            if (pending.getAndSet(false)) {
                active = true;
                cursor = 0;
            }
            if (!active) return;
            int totalLen = intervalLen * pulseCount;
            for (int f = 0; f < frames; f++) {
                if (cursor >= totalLen) {
                    active = false;
                    break;
                }
                int pulseIdx = cursor / intervalLen;
                int local = cursor % intervalLen;
                if (local < pulseLen) {
                    double t = (double) local / SAMPLE_RATE;
                    double freq = (pulseIdx == 0) ? 1480.0 : 1046.5;
                    double attack = Math.min(1.0, (double) local / Math.max(1.0, SAMPLE_RATE * 0.0005));
                    double env = attack * Math.exp(-t * 140.0);
                    float s = (float) ((0.72 * Math.sin(2.0 * Math.PI * freq * t)
                            + 0.28 * Math.sin(4.0 * Math.PI * freq * t)) * env * 0.65);
                    buf[f * 2] = softLimit(buf[f * 2] + s);
                    buf[f * 2 + 1] = softLimit(buf[f * 2 + 1] + s);
                }
                cursor++;
            }
        }
    }

    private static float softLimit(float x) {
        final float thresh = 0.92f;
        float ax = Math.abs(x);
        if (ax <= thresh) return x;
        float sign = x >= 0.0f ? 1.0f : -1.0f;
        float headroom = 1.0f - thresh;
        return sign * (thresh + headroom * (float) Math.tanh((ax - thresh) / headroom));
    }

    private final Context context;
    private final AudioManager audioManager;
    private final Object lock = new Object();
    private final List<DeviceState> devices = new ArrayList<>();
    private final Map<String, DeviceState> savedPrefs = new HashMap<>();
    private final Map<String, OutputBranch> branches = new HashMap<>();
    private final SyncPingGenerator pingGen = new SyncPingGenerator();

    private final AtomicBoolean active = new AtomicBoolean(false);
    private final AtomicBoolean stopRequested = new AtomicBoolean(false);
    private final AtomicLong framesProcessed = new AtomicLong(0);
    private final AtomicLong underruns = new AtomicLong(0);
    private final AtomicLong droppedBlocks = new AtomicLong(0);

    private volatile float rmsL = 0.0f;
    private volatile float rmsR = 0.0f;
    private volatile float peakL = 0.0f;
    private volatile float peakR = 0.0f;
    private volatile String presetKey = "low";
    private volatile String statusMessage = "Ready";
    private volatile int primaryMediaDeviceId = -1;
    private volatile List<String> connectedA2dpNames = new ArrayList<>();
    private BluetoothProfile a2dpProxy;

    private MediaProjection mediaProjection;
    private AudioRecord audioRecord;
    private Thread dspThread;
    private Thread standalonePingThread;

    private final AudioDeviceCallback deviceCallback = new AudioDeviceCallback() {
        @Override
        public void onAudioDevicesAdded(AudioDeviceInfo[] addedDevices) {
            refreshDevices();
        }

        @Override
        public void onAudioDevicesRemoved(AudioDeviceInfo[] removedDevices) {
            refreshDevices();
        }
    };

    private MuxEngine(Context context) {
        this.context = context;
        this.audioManager = (AudioManager) context.getSystemService(Context.AUDIO_SERVICE);
        if (audioManager != null) {
            audioManager.registerAudioDeviceCallback(deviceCallback, new Handler(Looper.getMainLooper()));
        }
        initA2dpProxy();
        refreshDevices();
    }

    @SuppressLint("MissingPermission")
    private void initA2dpProxy() {
        try {
            BluetoothManager bm = (BluetoothManager) context.getSystemService(Context.BLUETOOTH_SERVICE);
            BluetoothAdapter adapter = bm != null ? bm.getAdapter() : null;
            if (adapter == null) return;
            adapter.getProfileProxy(context, new BluetoothProfile.ServiceListener() {
                @Override
                public void onServiceConnected(int profile, BluetoothProfile proxy) {
                    if (profile == BluetoothProfile.A2DP) {
                        a2dpProxy = proxy;
                        refreshDevices();
                    }
                }

                @Override
                public void onServiceDisconnected(int profile) {
                    if (profile == BluetoothProfile.A2DP) {
                        a2dpProxy = null;
                        connectedA2dpNames = new ArrayList<>();
                        refreshDevices();
                    }
                }
            }, BluetoothProfile.A2DP);
        } catch (Throwable ignored) {
        }
    }

    @SuppressLint("MissingPermission")
    private List<String> queryConnectedA2dpNames() {
        List<String> names = new ArrayList<>();
        BluetoothProfile proxy = a2dpProxy;
        if (proxy == null) return names;
        try {
            List<BluetoothDevice> list = proxy.getConnectedDevices();
            if (list != null) {
                for (BluetoothDevice bd : list) {
                    String n = null;
                    try { n = bd.getName(); } catch (Throwable ignored) {}
                    if (n == null || n.trim().isEmpty()) n = "Bluetooth Audio";
                    names.add(n.trim());
                }
            }
        } catch (Throwable ignored) {
        }
        return names;
    }

    private Preset currentPreset() {
        for (Preset p : PRESETS) {
            if (p.key.equals(presetKey)) return p;
        }
        return PRESETS[1];
    }

    private static int kindRank(String kind) {
        switch (kind) {
            case "bluetooth": return 0;
            case "usb": return 1;
            case "wired": return 2;
            case "hdmi": return 3;
            case "speaker": return 4;
            default: return 5;
        }
    }

    public void refreshDevices() {
        if (audioManager == null) return;
        AudioDeviceInfo[] outs = audioManager.getDevices(AudioManager.GET_DEVICES_OUTPUTS);
        List<DeviceState> next = new ArrayList<>();
        Set<String> seenKeys = new HashSet<>();

        for (AudioDeviceInfo info : outs) {
            int type = info.getType();
            String kind;
            String badge;
            String fallbackName;
            int estMs;
            boolean classicA2dp = false;

            if (type == AudioDeviceInfo.TYPE_BLUETOOTH_A2DP) {
                kind = "bluetooth";
                badge = "Bluetooth · A2DP";
                fallbackName = "Bluetooth Headphones";
                estMs = 160;
                classicA2dp = true;
            } else if (Build.VERSION.SDK_INT >= 31 && (type == AudioDeviceInfo.TYPE_BLE_HEADSET
                    || type == AudioDeviceInfo.TYPE_BLE_SPEAKER)) {
                kind = "bluetooth";
                badge = "Bluetooth · LE";
                fallbackName = "LE Audio Device";
                estMs = 40;
            } else if (Build.VERSION.SDK_INT >= 33 && type == AudioDeviceInfo.TYPE_BLE_BROADCAST) {
                kind = "bluetooth";
                badge = "Auracast";
                fallbackName = "LE Broadcast";
                estMs = 40;
            } else if (type == AudioDeviceInfo.TYPE_HEARING_AID) {
                kind = "bluetooth";
                badge = "Hearing Aid";
                fallbackName = "Hearing Aid";
                estMs = 60;
            } else if (type == AudioDeviceInfo.TYPE_USB_HEADSET || type == AudioDeviceInfo.TYPE_USB_DEVICE
                    || type == AudioDeviceInfo.TYPE_USB_ACCESSORY) {
                kind = "usb";
                badge = "USB";
                fallbackName = "USB Audio";
                estMs = 15;
            } else if (type == AudioDeviceInfo.TYPE_WIRED_HEADSET || type == AudioDeviceInfo.TYPE_WIRED_HEADPHONES
                    || type == AudioDeviceInfo.TYPE_LINE_ANALOG) {
                kind = "wired";
                badge = "Wired";
                fallbackName = "Wired Headphones";
                estMs = 10;
            } else if (type == AudioDeviceInfo.TYPE_HDMI || type == AudioDeviceInfo.TYPE_HDMI_ARC
                    || (Build.VERSION.SDK_INT >= 31 && type == AudioDeviceInfo.TYPE_HDMI_EARC)) {
                kind = "hdmi";
                badge = "HDMI";
                fallbackName = "HDMI Display";
                estMs = 40;
            } else if (type == AudioDeviceInfo.TYPE_BUILTIN_SPEAKER) {
                kind = "speaker";
                badge = "Speaker";
                fallbackName = "Phone Speaker";
                estMs = 12;
            } else {
                continue;
            }

            CharSequence prod = info.getProductName();
            String name = (prod != null && prod.toString().trim().length() > 0)
                    ? prod.toString().trim()
                    : fallbackName;
            // Friendly label for built-in speaker and Linux kernel "h2w" wired jack name.
            if (type == AudioDeviceInfo.TYPE_BUILTIN_SPEAKER) {
                name = "Phone Speaker";
            } else if ("h2w".equalsIgnoreCase(name)) {
                name = "Wired Headphones (3.5mm)";
            }

            String addr = "";
            if (Build.VERSION.SDK_INT >= 28) {
                try {
                    addr = info.getAddress();
                } catch (Throwable ignored) {
                }
            }
            String safeAddr = (addr != null && !addr.isEmpty()
                    && !"02:00:00:00:00:00".equals(addr)
                    && !"00:00:00:00:00:00".equals(addr))
                    ? addr
                    : ("id_" + info.getId());
            String key = kind + ":" + type + ":" + safeAddr + ":" + info.getId();
            if (seenKeys.contains(key)) continue;
            seenKeys.add(key);

            DeviceState ds = new DeviceState(key, info, kind, badge, name, estMs, classicA2dp);
            synchronized (lock) {
                DeviceState prev = savedPrefs.get(key);
                if (prev != null) {
                    ds.enabled = prev.enabled;
                    ds.delayMs = prev.delayMs;
                    ds.volume = prev.volume;
                    ds.muted = prev.muted;
                } else {
                    // Sensible default: don't pre-enable anything silently except if only 1 output exists.
                    ds.enabled = false;
                }
                savedPrefs.put(key, ds);
            }
            next.add(ds);
        }

        // Also surface any connected A2DP Bluetooth device that Android hides from
        // AudioManager.getDevices() because Classic BT allows only 1 active audio route.
        List<String> a2dpNames = queryConnectedA2dpNames();
        connectedA2dpNames = a2dpNames;
        Set<String> activeBtLower = new HashSet<>();
        for (DeviceState ds : next) {
            if (ds.isClassicA2dp) activeBtLower.add(ds.description.toLowerCase());
        }
        for (String btName : a2dpNames) {
            if (activeBtLower.contains(btName.toLowerCase())) continue;
            String key = "bt_standby:" + btName.toLowerCase();
            if (seenKeys.contains(key)) continue;
            seenKeys.add(key);
            DeviceState standby = new DeviceState(
                    key, null, "bluetooth", "Bluetooth · Standby", btName, 160, true);
            next.add(standby);
        }

        Collections.sort(next, new Comparator<DeviceState>() {
            @Override
            public int compare(DeviceState a, DeviceState b) {
                int r = Integer.compare(kindRank(a.kind), kindRank(b.kind));
                if (r != 0) return r;
                return a.description.compareToIgnoreCase(b.description);
            }
        });

        synchronized (lock) {
            devices.clear();
            devices.addAll(next);
            // Clean up branches for removed devices
            if (active.get()) {
                List<String> toRemove = new ArrayList<>();
                for (String key : branches.keySet()) {
                    if (!seenKeys.contains(key)) toRemove.add(key);
                }
                for (String key : toRemove) {
                    OutputBranch br = branches.remove(key);
                    if (br != null) br.release();
                }
            }
            updateStatusMessageLocked();
        }
    }

    private void updateStatusMessageLocked() {
        int a2dpEnabled = 0;
        for (DeviceState d : devices) {
            if (d.enabled && d.isClassicA2dp) a2dpEnabled++;
        }
        if (a2dpEnabled >= 2) {
            statusMessage = "Note: Android limits Classic Bluetooth A2DP to 1 active link unless your phone supports Dual Audio or LE Audio.";
        } else if (active.get() && branches.isEmpty()) {
            statusMessage = "Note: Echo prevented on the primary output. Non-rooted Android blocks a virtual loopback sink — only secondary outputs can receive a copied stream.";
        } else if (active.get()) {
            statusMessage = "Muxing active across " + branches.size() + " secondary output(s) (primary skipped to prevent echo)";
        } else {
            statusMessage = "Ready";
        }
    }

    /**
     * Pick the primary hardware device Android is ALREADY sending USAGE_MEDIA audio to
     * (Bluetooth A2DP > Wired/USB > HDMI > Phone Speaker). Re-playing AudioPlaybackCapture
     * onto that exact same device causes double sound / echo because Android cannot silence
     * the original app without a system-level virtual sink.
     */
    private int detectPrimaryMediaDeviceIdLocked() {
        int bestRank = Integer.MAX_VALUE;
        int bestId = -1;
        for (DeviceState ds : devices) {
            int r;
            switch (ds.type) {
                case AudioDeviceInfo.TYPE_BLUETOOTH_A2DP: r = 0; break;
                case AudioDeviceInfo.TYPE_BLE_HEADSET:
                case AudioDeviceInfo.TYPE_BLE_SPEAKER:
                case AudioDeviceInfo.TYPE_BLE_BROADCAST: r = 1; break;
                case AudioDeviceInfo.TYPE_USB_HEADSET:
                case AudioDeviceInfo.TYPE_USB_DEVICE:
                case AudioDeviceInfo.TYPE_USB_ACCESSORY: r = 2; break;
                case AudioDeviceInfo.TYPE_WIRED_HEADSET:
                case AudioDeviceInfo.TYPE_WIRED_HEADPHONES:
                case AudioDeviceInfo.TYPE_LINE_ANALOG: r = 3; break;
                case AudioDeviceInfo.TYPE_HDMI:
                case AudioDeviceInfo.TYPE_HDMI_ARC: r = 4; break;
                case AudioDeviceInfo.TYPE_BUILTIN_SPEAKER: r = 5; break;
                default: r = 6; break;
            }
            if (r < bestRank) {
                bestRank = r;
                bestId = ds.deviceId;
            }
        }
        return bestId;
    }

    @SuppressLint("MissingPermission")
    public synchronized String startMuxing(MediaProjection projection) {
        if (active.get()) return null;
        if (projection == null) {
            return "Screen/audio capture permission was not granted.";
        }
        this.mediaProjection = projection;

        Preset preset = currentPreset();
        int channelMask = AudioFormat.CHANNEL_IN_STEREO;
        int minRecBuf = AudioRecord.getMinBufferSize(SAMPLE_RATE, channelMask, AudioFormat.ENCODING_PCM_FLOAT);
        int recBufBytes = Math.max(minRecBuf, preset.blockFrames * CHANNELS * 4 * 4);

        try {
            AudioPlaybackCaptureConfiguration config = new AudioPlaybackCaptureConfiguration.Builder(projection)
                    .addMatchingUsage(AudioAttributes.USAGE_MEDIA)
                    .addMatchingUsage(AudioAttributes.USAGE_GAME)
                    .addMatchingUsage(AudioAttributes.USAGE_UNKNOWN)
                    .excludeUid(Process.myUid())
                    .build();

            AudioFormat format = new AudioFormat.Builder()
                    .setEncoding(AudioFormat.ENCODING_PCM_FLOAT)
                    .setSampleRate(SAMPLE_RATE)
                    .setChannelMask(channelMask)
                    .build();

            audioRecord = new AudioRecord.Builder()
                    .setAudioFormat(format)
                    .setBufferSizeInBytes(recBufBytes)
                    .setAudioPlaybackCaptureConfig(config)
                    .build();

            if (audioRecord.getState() != AudioRecord.STATE_INITIALIZED) {
                audioRecord.release();
                audioRecord = null;
                return "Failed to initialize system audio capture.";
            }
            audioRecord.startRecording();
        } catch (Throwable t) {
            if (audioRecord != null) {
                try { audioRecord.release(); } catch (Throwable ignored) {}
                audioRecord = null;
            }
            return "Capture error: " + t.getMessage();
        }

        framesProcessed.set(0);
        underruns.set(0);
        droppedBlocks.set(0);
        stopRequested.set(false);
        active.set(true);

        synchronized (lock) {
            primaryMediaDeviceId = detectPrimaryMediaDeviceIdLocked();
            for (DeviceState ds : devices) {
                if (ds.enabled && ds.deviceId != primaryMediaDeviceId) {
                    spawnBranchLocked(ds);
                }
            }
            updateStatusMessageLocked();
        }

        dspThread = new Thread(this::dspLoop, "AudioMuxora-DSP");
        dspThread.setPriority(Thread.MAX_PRIORITY);
        dspThread.start();
        return null;
    }

    public synchronized void stopMuxing() {
        stopRequested.set(true);
        active.set(false);

        if (dspThread != null) {
            try { dspThread.join(1000); } catch (InterruptedException ignored) {}
            dspThread = null;
        }
        if (audioRecord != null) {
            try { audioRecord.stop(); } catch (Throwable ignored) {}
            try { audioRecord.release(); } catch (Throwable ignored) {}
            audioRecord = null;
        }
        if (mediaProjection != null) {
            try { mediaProjection.stop(); } catch (Throwable ignored) {}
            mediaProjection = null;
        }
        synchronized (lock) {
            primaryMediaDeviceId = -1;
            for (OutputBranch br : branches.values()) br.release();
            branches.clear();
            updateStatusMessageLocked();
        }
        rmsL = 0; rmsR = 0; peakL = 0; peakR = 0;
    }

    private void spawnBranchLocked(DeviceState ds) {
        if (branches.containsKey(ds.key) || ds.info == null) return;
        // Prevent double-sound echo on the device already receiving direct app audio.
        if (primaryMediaDeviceId != -1 && ds.deviceId == primaryMediaDeviceId) return;
        Preset preset = currentPreset();
        int minOut = AudioTrack.getMinBufferSize(
                SAMPLE_RATE, AudioFormat.CHANNEL_OUT_STEREO, AudioFormat.ENCODING_PCM_FLOAT);
        int bufBytes = Math.max(minOut, preset.blockFrames * CHANNELS * 4 * 4);

        try {
            // Use USAGE_ALARM + CONTENT_TYPE_SONIFICATION (without fast/low-latency flag)
            // for the built-in Phone Speaker when another primary output is active, so
            // Android's AudioPolicyManager uses the speaker+headset dual path instead of
            // folding the track onto the wired/BT fast mixer.
            boolean useAlarmForSpeaker = (ds.type == AudioDeviceInfo.TYPE_BUILTIN_SPEAKER
                    && primaryMediaDeviceId != -1
                    && ds.deviceId != primaryMediaDeviceId);
            AudioAttributes.Builder attrBuilder = new AudioAttributes.Builder()
                    .setUsage(useAlarmForSpeaker ? AudioAttributes.USAGE_ALARM : AudioAttributes.USAGE_MEDIA)
                    .setContentType(useAlarmForSpeaker
                            ? AudioAttributes.CONTENT_TYPE_SONIFICATION
                            : AudioAttributes.CONTENT_TYPE_MUSIC);
            if (Build.VERSION.SDK_INT >= 29) {
                attrBuilder.setAllowedCapturePolicy(AudioAttributes.ALLOW_CAPTURE_BY_NONE);
            }
            AudioTrack.Builder builder = new AudioTrack.Builder()
                    .setAudioAttributes(attrBuilder.build())
                    .setAudioFormat(new AudioFormat.Builder()
                            .setEncoding(AudioFormat.ENCODING_PCM_FLOAT)
                            .setSampleRate(SAMPLE_RATE)
                            .setChannelMask(AudioFormat.CHANNEL_OUT_STEREO)
                            .build())
                    .setBufferSizeInBytes(bufBytes)
                    .setTransferMode(AudioTrack.MODE_STREAM);

            if (!useAlarmForSpeaker && !"auto".equals(preset.key) && Build.VERSION.SDK_INT >= 26) {
                builder.setPerformanceMode(AudioTrack.PERFORMANCE_MODE_LOW_LATENCY);
            }

            AudioTrack track = builder.build();
            track.setPreferredDevice(ds.info);
            track.play();

            OutputBranch br = new OutputBranch(ds.key, ds.info, track, 2048);
            br.dsp.setDelayMs(ds.delayMs);
            br.dsp.setVolume(ds.volume);
            br.dsp.setMuted(ds.muted);
            br.dsp.reset();
            branches.put(ds.key, br);
        } catch (Throwable ignored) {
        }
    }

    private void dspLoop() {
        Preset preset = currentPreset();
        int blockFrames = preset.blockFrames;
        float[] buf = new float[blockFrames * 2];

        while (!stopRequested.get()) {
            AudioRecord rec = audioRecord;
            if (rec == null) break;

            int readSamples = rec.read(buf, 0, buf.length, AudioRecord.READ_BLOCKING);
            int frames = 0;
            if (readSamples > 0) {
                frames = readSamples / 2;
                if (frames < blockFrames) {
                    java.util.Arrays.fill(buf, frames * 2, buf.length, 0.0f);
                }
            } else if (pingGen.isPlaying()) {
                java.util.Arrays.fill(buf, 0.0f);
                frames = blockFrames;
            } else {
                rmsL *= 0.85f; rmsR *= 0.85f; peakL *= 0.85f; peakR *= 0.85f;
                try { Thread.sleep(4); } catch (InterruptedException ignored) {}
                continue;
            }

            pingGen.mixIntoStereo(buf, frames);

            double sumSqL = 0, sumSqR = 0;
            float pkL = 0, pkR = 0;
            for (int f = 0; f < frames; f++) {
                float l = buf[f * 2];
                float r = buf[f * 2 + 1];
                sumSqL += l * l;
                sumSqR += r * r;
                pkL = Math.max(pkL, Math.abs(l));
                pkR = Math.max(pkR, Math.abs(r));
            }
            rmsL = (float) Math.sqrt(sumSqL / Math.max(1, frames));
            rmsR = (float) Math.sqrt(sumSqR / Math.max(1, frames));
            peakL = pkL;
            peakR = pkR;

            List<OutputBranch> activeList;
            synchronized (lock) {
                activeList = new ArrayList<>(branches.values());
            }
            for (OutputBranch br : activeList) {
                br.dsp.processStereo(buf, br.scratch, frames);
                int written = br.track.write(br.scratch, 0, frames * 2, AudioTrack.WRITE_NON_BLOCKING);
                if (written < frames * 2) {
                    br.droppedBlocks.incrementAndGet();
                    droppedBlocks.incrementAndGet();
                }
            }
            framesProcessed.addAndGet(frames);
        }
    }

    public void setDeviceEnabled(String key, boolean enabled) {
        synchronized (lock) {
            DeviceState ds = savedPrefs.get(key);
            if (ds == null || ds.isStandbyOnly()) return;
            ds.enabled = enabled;
            if (active.get()) {
                if (enabled) {
                    spawnBranchLocked(ds);
                } else {
                    OutputBranch br = branches.remove(key);
                    if (br != null) br.release();
                }
            }
            updateStatusMessageLocked();
        }
    }

    public void setDeviceDelay(String key, int delayMs) {
        int clamped = Math.max(0, Math.min(MAX_DELAY_MS, delayMs));
        synchronized (lock) {
            DeviceState ds = savedPrefs.get(key);
            if (ds != null) ds.delayMs = clamped;
            OutputBranch br = branches.get(key);
            if (br != null) br.dsp.setDelayMs(clamped);
        }
    }

    public void setDeviceVolume(String key, float volume) {
        float clamped = Math.max(0.0f, Math.min(1.5f, volume));
        synchronized (lock) {
            DeviceState ds = savedPrefs.get(key);
            if (ds != null) ds.volume = clamped;
            OutputBranch br = branches.get(key);
            if (br != null) br.dsp.setVolume(clamped);
        }
    }

    public void setDeviceMute(String key, boolean muted) {
        synchronized (lock) {
            DeviceState ds = savedPrefs.get(key);
            if (ds != null) ds.muted = muted;
            OutputBranch br = branches.get(key);
            if (br != null) br.dsp.setMuted(muted);
        }
    }

    public void setPreset(String key) {
        for (Preset p : PRESETS) {
            if (p.key.equals(key)) {
                presetKey = p.key;
                return;
            }
        }
    }

    public void selectAll() {
        synchronized (lock) {
            for (DeviceState ds : devices) {
                if (ds.isStandbyOnly()) continue;
                ds.enabled = true;
                if (active.get()) spawnBranchLocked(ds);
            }
            updateStatusMessageLocked();
        }
    }

    public JSONObject autoAlignEnabled() {
        JSONObject delays = new JSONObject();
        synchronized (lock) {
            List<DeviceState> enabled = new ArrayList<>();
            int slowest = 0;
            for (DeviceState ds : devices) {
                if (ds.enabled) {
                    enabled.add(ds);
                    slowest = Math.max(slowest, ds.estimatedLatencyMs);
                }
            }
            for (DeviceState ds : enabled) {
                int delay = Math.max(0, slowest - ds.estimatedLatencyMs);
                ds.delayMs = delay;
                OutputBranch br = branches.get(ds.key);
                if (br != null) br.dsp.setDelayMs(delay);
                try {
                    delays.put(ds.key, delay);
                } catch (Throwable ignored) {
                }
            }
        }
        return delays;
    }

    public void triggerSyncPing() {
        pingGen.trigger();
        if (!active.get()) {
            // Allow hearing the sync ping directly on enabled devices even before starting capture.
            synchronized (lock) {
                if (standalonePingThread != null && standalonePingThread.isAlive()) return;
                List<DeviceState> targets = new ArrayList<>();
                for (DeviceState ds : devices) {
                    if (ds.enabled && ds.info != null) targets.add(ds);
                }
                if (targets.isEmpty()) return;
                standalonePingThread = new Thread(() -> runStandalonePing(targets), "AudioMuxora-Ping");
                standalonePingThread.start();
            }
        }
    }

    private void runStandalonePing(List<DeviceState> targets) {
        List<OutputBranch> temp = new ArrayList<>();
        try {
            int blockFrames = 512;
            int bufBytes = Math.max(
                    AudioTrack.getMinBufferSize(SAMPLE_RATE, AudioFormat.CHANNEL_OUT_STEREO, AudioFormat.ENCODING_PCM_FLOAT),
                    blockFrames * CHANNELS * 4 * 4);
            for (DeviceState ds : targets) {
                boolean useAlarm = (ds.type == AudioDeviceInfo.TYPE_BUILTIN_SPEAKER && targets.size() >= 2);
                AudioAttributes.Builder attrBuilder = new AudioAttributes.Builder()
                        .setUsage(useAlarm ? AudioAttributes.USAGE_ALARM : AudioAttributes.USAGE_MEDIA)
                        .setContentType(useAlarm
                                ? AudioAttributes.CONTENT_TYPE_SONIFICATION
                                : AudioAttributes.CONTENT_TYPE_MUSIC);
                if (Build.VERSION.SDK_INT >= 29) {
                    attrBuilder.setAllowedCapturePolicy(AudioAttributes.ALLOW_CAPTURE_BY_NONE);
                }
                AudioTrack track = new AudioTrack.Builder()
                        .setAudioAttributes(attrBuilder.build())
                        .setAudioFormat(new AudioFormat.Builder()
                                .setEncoding(AudioFormat.ENCODING_PCM_FLOAT)
                                .setSampleRate(SAMPLE_RATE)
                                .setChannelMask(AudioFormat.CHANNEL_OUT_STEREO)
                                .build())
                        .setBufferSizeInBytes(bufBytes)
                        .setTransferMode(AudioTrack.MODE_STREAM)
                        .build();
                track.setPreferredDevice(ds.info);
                track.play();
                OutputBranch br = new OutputBranch(ds.key, ds.info, track, blockFrames);
                br.dsp.setDelayMs(ds.delayMs);
                br.dsp.setVolume(ds.volume);
                br.dsp.setMuted(ds.muted);
                br.dsp.reset();
                temp.add(br);
            }

            float[] buf = new float[blockFrames * 2];
            int totalBlocks = (int) Math.ceil((SAMPLE_RATE * 2.0) / blockFrames);
            for (int i = 0; i < totalBlocks && !active.get(); i++) {
                java.util.Arrays.fill(buf, 0.0f);
                pingGen.mixIntoStereo(buf, blockFrames);
                double sumL = 0, sumR = 0;
                float pkL = 0, pkR = 0;
                for (int f = 0; f < blockFrames; f++) {
                    float l = buf[f * 2];
                    float r = buf[f * 2 + 1];
                    sumL += l * l; sumR += r * r;
                    pkL = Math.max(pkL, Math.abs(l)); pkR = Math.max(pkR, Math.abs(r));
                }
                rmsL = (float) Math.sqrt(sumL / blockFrames);
                rmsR = (float) Math.sqrt(sumR / blockFrames);
                peakL = pkL; peakR = pkR;
                for (OutputBranch br : temp) {
                    br.dsp.processStereo(buf, br.scratch, blockFrames);
                    br.track.write(br.scratch, 0, blockFrames * 2, AudioTrack.WRITE_BLOCKING);
                }
            }
        } catch (Throwable ignored) {
        } finally {
            for (OutputBranch br : temp) br.release();
            if (!active.get()) { rmsL = 0; rmsR = 0; peakL = 0; peakR = 0; }
        }
    }

    public boolean isLeAudioSupported() {
        if (Build.VERSION.SDK_INT < 33) return false;
        try {
            BluetoothManager bm = (BluetoothManager) context.getSystemService(Context.BLUETOOTH_SERVICE);
            BluetoothAdapter adapter = bm != null ? bm.getAdapter() : null;
            return adapter != null && adapter.isLeAudioSupported() == BluetoothStatusCodes.FEATURE_SUPPORTED;
        } catch (Throwable ignored) {
            return false;
        }
    }

    public boolean isAuracastSupported() {
        if (Build.VERSION.SDK_INT < 33) return false;
        try {
            BluetoothManager bm = (BluetoothManager) context.getSystemService(Context.BLUETOOTH_SERVICE);
            BluetoothAdapter adapter = bm != null ? bm.getAdapter() : null;
            return adapter != null && adapter.isLeAudioBroadcastSourceSupported() == BluetoothStatusCodes.FEATURE_SUPPORTED;
        } catch (Throwable ignored) {
            return false;
        }
    }

    public boolean isActive() {
        return active.get();
    }

    public String stateJson() {
        try {
            JSONObject root = new JSONObject();
            Preset p = currentPreset();
            synchronized (lock) {
                root.put("available", audioManager != null);
                root.put("active", active.get());
                root.put("message", statusMessage);
                root.put("preset", p.key);

                JSONObject caps = new JSONObject();
                caps.put("le_audio", isLeAudioSupported());
                caps.put("auracast", isAuracastSupported());
                caps.put("android_api", Build.VERSION.SDK_INT);
                root.put("capabilities", caps);

                JSONObject tel = new JSONObject();
                tel.put("sample_rate", SAMPLE_RATE);
                tel.put("block_frames", p.blockFrames);
                tel.put("frames_processed", framesProcessed.get());
                tel.put("underruns", underruns.get());
                tel.put("dropped_blocks", droppedBlocks.get());
                tel.put("rms_l", rmsL);
                tel.put("rms_r", rmsR);
                tel.put("peak_l", peakL);
                tel.put("peak_r", peakR);
                root.put("telemetry", tel);

                JSONArray presetsArr = new JSONArray();
                for (Preset pr : PRESETS) {
                    JSONObject po = new JSONObject();
                    po.put("key", pr.key);
                    po.put("label", pr.label);
                    po.put("description", pr.description);
                    presetsArr.put(po);
                }
                root.put("presets", presetsArr);

                JSONArray devArr = new JSONArray();
                Set<Integer> redirectedNames = new HashSet<>();
                for (DeviceState ds : devices) {
                    JSONObject d = new JSONObject();
                    d.put("name", ds.key);
                    d.put("description", ds.description);
                    d.put("kind", ds.kind);
                    d.put("badge", ds.badge);
                    d.put("estimated_latency_ms", ds.estimatedLatencyMs);
                    d.put("enabled", ds.enabled);
                    OutputBranch br = branches.get(ds.key);
                    boolean isStreaming = br != null;
                    boolean directPrimary = active.get() && ds.enabled && primaryMediaDeviceId != -1 && ds.deviceId == primaryMediaDeviceId;
                    boolean redirected = false;
                    String routedTo = "";
                    if (br != null) {
                        AudioDeviceInfo routed = br.track.getRoutedDevice();
                        if (routed != null) {
                            redirected = (routed.getId() != ds.deviceId);
                            if (redirected) {
                                redirectedNames.add(ds.deviceId);
                                CharSequence rp = routed.getProductName();
                                routedTo = (rp != null && rp.toString().trim().length() > 0)
                                        ? rp.toString().trim()
                                        : "other output";
                                if ("h2w".equalsIgnoreCase(routedTo)) routedTo = "Wired";
                            }
                        }
                    }
                    d.put("streaming", isStreaming);
                    d.put("direct_primary", directPrimary);
                    d.put("standby", ds.isStandbyOnly());
                    d.put("redirected", redirected);
                    d.put("routed_to", routedTo);
                    d.put("delay_ms", ds.delayMs);
                    d.put("volume", ds.volume);
                    d.put("muted", ds.muted);
                    d.put("dropped_blocks", br != null ? br.droppedBlocks.get() : 0);
                    devArr.put(d);
                }
                if (active.get() && !redirectedNames.isEmpty()) {
                    root.put("message", "Note: Android OS redirected " + redirectedNames.size() + " output(s) to another device. Alarm-route is active for Phone Speaker (uses Alarm volume).");
                }
                root.put("devices", devArr);
            }
            return root.toString();
        } catch (Throwable t) {
            return "{\"available\":false,\"active\":false,\"message\":\"State error\",\"devices\":[],\"presets\":[]}";
        }
    }
}
