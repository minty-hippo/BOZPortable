package com.bozportable.game;

import android.app.Presentation;
import android.content.Context;
import android.os.Bundle;
import android.view.Display;
import android.view.MotionEvent;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.WindowManager;

/**
 * The launcher on the second screen while the game plays (two-screen handhelds; a phone with a display attached).
 * A surface the launcher's thread draws into (and_companion.cpp), and its touches (one finger: the launcher is used
 * like with a mouse).
 */
class CompanionPresentation extends Presentation {
    CompanionPresentation(Context outer, Display display) {
        super(outer, display);
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        // never focused: the controller (key events) stays with the game on the first screen when the second is touched
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON | WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE);
        SurfaceView view = new SurfaceView(getContext());
        view.getHolder().addCallback(new SurfaceHolder.Callback() {
            @Override
            public void surfaceCreated(SurfaceHolder holder) {}

            @Override
            public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
                BozActivity.nativeCompanionSurface(holder.getSurface(), width, height);
            }

            @Override
            public void surfaceDestroyed(SurfaceHolder holder) {
                BozActivity.nativeCompanionSurface(null, 0, 0);
            }
        });
        view.setOnTouchListener((v, e) -> {
            int a = e.getActionMasked();
            int action = a == MotionEvent.ACTION_DOWN ? 0
                       : a == MotionEvent.ACTION_UP ? 1
                       : a == MotionEvent.ACTION_MOVE ? 2
                       : a == MotionEvent.ACTION_CANCEL ? 3 : -1;
            if (action >= 0)
                BozActivity.nativeCompanionTouch(action, e.getX(0), e.getY(0));
            return true;
        });
        setContentView(view);
    }
}
