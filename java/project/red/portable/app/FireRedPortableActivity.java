package project.red.portable.app;

import android.app.AlertDialog;
import android.app.NativeActivity;
import android.content.ContentResolver;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.database.Cursor;
import android.graphics.Color;
import android.graphics.Typeface;
import android.media.AudioDeviceCallback;
import android.media.AudioDeviceInfo;
import android.media.AudioManager;
import android.net.Uri;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.ParcelFileDescriptor;
import android.provider.DocumentsContract;
import android.view.HapticFeedbackConstants;
import android.view.View;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.util.ArrayList;

public class FireRedPortableActivity extends NativeActivity {
    private static final int REQ_MUSIC_TREE = 1001;
    private static final int REQ_EXPORT_SAV = 1002;
    private static final int REQ_IMPORT_SAV = 1003;
    private static final int REQ_PICK_ROM   = 1004;
    private static final String PREFS_NAME = "firered_portable_prefs";
    private static final String KEY_MUSIC_URI = "music_tree_uri";

    private AudioManager audioManager;
    private AudioDeviceCallback audioDeviceCallback;

    static {
        System.loadLibrary("main");
    }

    private native void nativeOnMusicTracks(int[] fds, String[] titles);
    private native void nativeOnAudioRouteChanged();
    private native void nativeOnSaveImported();
    private native void nativeOnRomSelected();

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        audioManager = (AudioManager) getSystemService(Context.AUDIO_SERVICE);
        if (audioManager != null) {
            audioDeviceCallback = new AudioDeviceCallback() {
                @Override
                public void onAudioDevicesAdded(AudioDeviceInfo[] addedDevices) {
                    nativeOnAudioRouteChanged();
                }

                @Override
                public void onAudioDevicesRemoved(AudioDeviceInfo[] removedDevices) {
                    nativeOnAudioRouteChanged();
                }
            };
            audioManager.registerAudioDeviceCallback(audioDeviceCallback, new Handler(Looper.getMainLooper()));
        }
        SharedPreferences prefs = getSharedPreferences(PREFS_NAME, MODE_PRIVATE);
        String saved = prefs.getString(KEY_MUSIC_URI, null);
        if (saved != null && !saved.isEmpty()) {
            try {
                scanTreeUri(Uri.parse(saved));
            } catch (Exception ignored) {
            }
        }
    }

    @Override
    protected void onDestroy() {
        if (audioManager != null && audioDeviceCallback != null) {
            audioManager.unregisterAudioDeviceCallback(audioDeviceCallback);
        }
        super.onDestroy();
    }

    public void triggerHaptic() {
        runOnUiThread(new Runnable() {
            @Override
            public void run() {
                View v = getWindow().getDecorView();
                if (v != null) {
                    v.performHapticFeedback(HapticFeedbackConstants.KEYBOARD_TAP);
                }
            }
        });
    }

    public void showLicensesDialog() {
        runOnUiThread(new Runnable() {
            @Override
            public void run() {
                StringBuilder sb = new StringBuilder();
                try (InputStream in = getAssets().open("OPEN_SOURCE_LICENSES.txt");
                     BufferedReader br = new BufferedReader(new InputStreamReader(in, "UTF-8"))) {
                    String line;
                    while ((line = br.readLine()) != null) {
                        sb.append(line).append('\n');
                    }
                } catch (Exception e) {
                    sb.append("Unable to load OPEN_SOURCE_LICENSES.txt");
                }

                ScrollView scroll = new ScrollView(FireRedPortableActivity.this);
                scroll.setBackgroundColor(Color.parseColor("#141820"));
                int pad = (int) (16 * getResources().getDisplayMetrics().density);
                TextView tv = new TextView(FireRedPortableActivity.this);
                tv.setText(sb.toString());
                tv.setTypeface(Typeface.MONOSPACE);
                tv.setTextColor(Color.parseColor("#E6EDF3"));
                tv.setTextSize(11f);
                tv.setPadding(pad, pad, pad, pad);
                scroll.addView(tv);

                new AlertDialog.Builder(FireRedPortableActivity.this, android.R.style.Theme_DeviceDefault_Dialog_Alert)
                        .setTitle("About & Open-Source Licenses")
                        .setView(scroll)
                        .setPositiveButton("CLOSE", null)
                        .show();
            }
        });
    }

    public void openRomPicker() {
        runOnUiThread(new Runnable() {
            @Override
            public void run() {
                Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
                intent.addCategory(Intent.CATEGORY_OPENABLE);
                intent.setType("*/*");
                startActivityForResult(intent, REQ_PICK_ROM);
            }
        });
    }

    public void openMusicFolderPicker() {
        runOnUiThread(new Runnable() {
            @Override
            public void run() {
                Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
                intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION);
                startActivityForResult(intent, REQ_MUSIC_TREE);
            }
        });
    }

    public void clearMusicFolder() {
        getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit().remove(KEY_MUSIC_URI).apply();
    }

    public void openSaveExportPicker() {
        runOnUiThread(new Runnable() {
            @Override
            public void run() {
                Intent intent = new Intent(Intent.ACTION_CREATE_DOCUMENT);
                intent.addCategory(Intent.CATEGORY_OPENABLE);
                intent.setType("*/*");
                intent.putExtra(Intent.EXTRA_TITLE, "firered.sav");
                startActivityForResult(intent, REQ_EXPORT_SAV);
            }
        });
    }

    public void openSaveImportPicker() {
        runOnUiThread(new Runnable() {
            @Override
            public void run() {
                Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
                intent.addCategory(Intent.CATEGORY_OPENABLE);
                intent.setType("*/*");
                startActivityForResult(intent, REQ_IMPORT_SAV);
            }
        });
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (resultCode != RESULT_OK || data == null || data.getData() == null) return;
        Uri uri = data.getData();

        if (requestCode == REQ_MUSIC_TREE) {
            try {
                getContentResolver().takePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION);
            } catch (Exception ignored) {
            }
            getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit().putString(KEY_MUSIC_URI, uri.toString()).apply();
            scanTreeUri(uri);
        } else if (requestCode == REQ_EXPORT_SAV) {
            File src = new File(getFilesDir(), "firered.sav");
            if (src.exists()) {
                try (InputStream in = new FileInputStream(src);
                     OutputStream out = getContentResolver().openOutputStream(uri)) {
                    if (out != null) {
                        byte[] buf = new byte[8192];
                        int n;
                        while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
                    }
                } catch (Exception ignored) {
                }
            }
        } else if (requestCode == REQ_IMPORT_SAV) {
            File dst = new File(getFilesDir(), "firered.sav");
            try (InputStream in = getContentResolver().openInputStream(uri);
                 OutputStream out = new FileOutputStream(dst)) {
                if (in != null) {
                    byte[] buf = new byte[8192];
                    int n;
                    while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
                    out.flush();
                    nativeOnSaveImported();
                }
            } catch (Exception ignored) {
            }
        } else if (requestCode == REQ_PICK_ROM) {
            File dst = new File(getFilesDir(), "rom.gba");
            try (InputStream in = getContentResolver().openInputStream(uri);
                 OutputStream out = new FileOutputStream(dst)) {
                if (in != null) {
                    byte[] buf = new byte[32768];
                    int n;
                    while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
                    out.flush();
                    nativeOnRomSelected();
                }
            } catch (Exception ignored) {
            }
        }
    }

    private static boolean isAudioFile(String name, String mime) {
        if (mime != null && mime.startsWith("audio/")) return true;
        if (name == null) return false;
        String low = name.toLowerCase();
        return low.endsWith(".mp3") || low.endsWith(".m4a") || low.endsWith(".aac") ||
               low.endsWith(".ogg") || low.endsWith(".wav") || low.endsWith(".flac");
    }

    private void scanTreeUri(Uri treeUri) {
        ContentResolver cr = getContentResolver();
        String treeId = DocumentsContract.getTreeDocumentId(treeUri);
        Uri childrenUri = DocumentsContract.buildChildDocumentsUriUsingTree(treeUri, treeId);

        ArrayList<Integer> fdList = new ArrayList<>();
        ArrayList<String> titleList = new ArrayList<>();

        Cursor c = null;
        try {
            c = cr.query(childrenUri,
                    new String[]{
                            DocumentsContract.Document.COLUMN_DOCUMENT_ID,
                            DocumentsContract.Document.COLUMN_DISPLAY_NAME,
                            DocumentsContract.Document.COLUMN_MIME_TYPE
                    },
                    null, null, null);
            if (c != null) {
                while (c.moveToNext() && fdList.size() < 64) {
                    String docId = c.getString(0);
                    String name = c.getString(1);
                    String mime = c.getString(2);
                    if (!isAudioFile(name, mime)) continue;
                    Uri docUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, docId);
                    try {
                        ParcelFileDescriptor pfd = cr.openFileDescriptor(docUri, "r");
                        if (pfd != null) {
                            fdList.add(pfd.detachFd());
                            titleList.add(name != null ? name : "TRACK");
                        }
                    } catch (Exception ignored) {
                    }
                }
            }
        } finally {
            if (c != null) c.close();
        }

        int[] fds = new int[fdList.size()];
        for (int i = 0; i < fdList.size(); ++i) fds[i] = fdList.get(i);
        String[] titles = titleList.toArray(new String[0]);
        nativeOnMusicTracks(fds, titles);
    }
}
