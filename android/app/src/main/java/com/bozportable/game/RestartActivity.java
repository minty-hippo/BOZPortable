package com.bozportable.game;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;
import android.os.Process;

/**
 * Back to the launcher after a match. The game can run only once per process (the engine's state is not made to be
 * started twice), so the game's process ends and BOZportable starts again, at its launcher. This activity runs in a
 * process of its own (":restart", see AndroidManifest.xml): it makes sure the old process is gone, starts BozActivity
 * in a new one, and ends. It is a visible activity started by the app while in front, so Android lets it start the
 * game's activity again (an app in the background may not start activities).
 */
public class RestartActivity extends Activity {
    static final String EXTRA_PID = "com.bozportable.game.OLD_PID";

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        final int oldPid = getIntent().getIntExtra(EXTRA_PID, -1);
        if (oldPid > 0 && oldPid != Process.myPid()) {
            // the game's process ends itself (its shutdown saves the settings): wait for it a moment, then end it
            java.io.File proc = new java.io.File("/proc/" + oldPid);
            for (int i = 0; i < 40 && proc.exists(); ++i)
                try {
                    Thread.sleep(100);
                } catch (InterruptedException ignored) {}
            if (proc.exists())
                Process.killProcess(oldPid);
        }
        Intent i = new Intent(this, BozActivity.class);
        i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TASK);
        startActivity(i);
        finish();
        overridePendingTransition(0, 0);
        Runtime.getRuntime().exit(0);
    }
}
