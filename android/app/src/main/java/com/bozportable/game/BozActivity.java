package com.bozportable.game;

import android.content.Intent;
import android.net.Uri;
import android.os.Build;
import android.os.Environment;
import android.provider.Settings;

import org.libsdl.app.SDLActivity;

/**
 * BOZportable's activity: SDL3's, running libBO1Zombies.so (the game and its launcher, the same C++ as on every other
 * platform). The few Android things the C++ side needs are static methods here, called through JNI
 * (src/android/and_sys.cpp).
 */
public class BozActivity extends SDLActivity {
    @Override
    protected String[] getLibraries() {
        return new String[] { "c++_shared", "SDL3", "BO1Zombies" };
    }

    /** Whether the app may read and write any folder (Android 11+ "All files access"; older: the storage permission). */
    public static boolean hasAllFilesAccess() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R)
            return Environment.isExternalStorageManager();
        return true;
    }

    /** Opens the system page where the player allows "All files access" for BOZportable. */
    public static void requestAllFilesAccess() {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.R || mSingleton == null)
            return;
        try {
            Intent i = new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
                                  Uri.parse("package:" + mSingleton.getPackageName()));
            mSingleton.startActivity(i);
        } catch (Exception e) {
            mSingleton.startActivity(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION));
        }
    }

    /**
     * Back to the launcher after a match: RestartActivity (a process of its own) starts BOZportable again once this
     * process has ended. The caller ends this process right after.
     */
    public static void restartToLauncher() {
        if (mSingleton == null)
            return;
        Intent i = new Intent(mSingleton, RestartActivity.class);
        i.putExtra(RestartActivity.EXTRA_PID, android.os.Process.myPid());
        i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_NO_ANIMATION);
        mSingleton.startActivity(i);
    }

    // the launcher on a second screen during a match (CompanionPresentation; and_companion.cpp)
    static native void nativeCompanionSurface(android.view.Surface surface, int width, int height);
    static native void nativeCompanionTouch(int action, float x, float y);
    private static CompanionPresentation sCompanion;

    private static android.view.Display companionDisplay() {
        if (mSingleton == null)
            return null;
        android.hardware.display.DisplayManager dm =
            (android.hardware.display.DisplayManager) mSingleton.getSystemService(android.content.Context.DISPLAY_SERVICE);
        if (dm == null)
            return null;
        android.view.Display[] ds = dm.getDisplays(android.hardware.display.DisplayManager.DISPLAY_CATEGORY_PRESENTATION);
        int ours = mSingleton.getWindowManager().getDefaultDisplay().getDisplayId();
        for (android.view.Display d : ds)
            if (d.getDisplayId() != ours)
                return d;
        return null;
    }

    /** Whether there is a second screen for the launcher during a match. */
    public static boolean hasCompanionDisplay() {
        return companionDisplay() != null;
    }

    /** Shows (or hides) the launcher on the second screen. */
    public static void showCompanion(final boolean show) {
        if (mSingleton == null)
            return;
        mSingleton.runOnUiThread(() -> {
            if (!show) {
                if (sCompanion != null)
                    sCompanion.dismiss();
                sCompanion = null;
                return;
            }
            if (sCompanion != null)
                return;
            android.view.Display d = companionDisplay();
            if (d == null)
                return;
            try {
                sCompanion = new CompanionPresentation(mSingleton, d);
                sCompanion.show();
            } catch (Exception e) {
                sCompanion = null;
            }
        });
    }

    /** The shared storage's top folder (usually /storage/emulated/0). */
    public static String sharedStoragePath() {
        return Environment.getExternalStorageDirectory().getAbsolutePath();
    }
}
