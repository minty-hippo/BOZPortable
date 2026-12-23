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

    /** The shared storage's top folder (usually /storage/emulated/0). */
    public static String sharedStoragePath() {
        return Environment.getExternalStorageDirectory().getAbsolutePath();
    }
}
