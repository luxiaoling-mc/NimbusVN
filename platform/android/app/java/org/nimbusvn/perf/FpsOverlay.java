package org.nimbusvn.perf;

import android.content.Context;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.util.TypedValue;
import android.view.MotionEvent;
import android.widget.TextView;

import java.util.Locale;

/**
 * 可选悬浮帧率面板。
 *
 * <p>数据来自共享宿主在主循环里统计的帧间隔和引擎 iterate 耗时；
 * 面板关闭时 View 隐藏且不轮询、原生侧也不做任何计时。</p>
 */
public class FpsOverlay extends TextView {

    private static final String TAG = "NimbusPerf";
    private static final long POLL_MS = 500;

    private static boolean sNativeReady = false;

    static {
        try {
            System.loadLibrary("nimbus_platform");
            sNativeReady = true;
        } catch (Throwable t) {
            Log.w(TAG, "load nimbus_platform failed", t);
        }
    }

    private static native void nativeSetEnabled(boolean enabled);

    private static native double[] nativeGetStats();

    private final Handler mHandler = new Handler(Looper.getMainLooper());
    private boolean mEnabled = false;
    private boolean mPolling = false;

    private final Runnable mRefresh = new Runnable() {
        @Override
        public void run() {
            if (!mPolling) return;
            updateText();
            mHandler.postDelayed(this, POLL_MS);
        }
    };

    public FpsOverlay(Context context) {
        super(context);
        setTextSize(TypedValue.COMPLEX_UNIT_SP, 11);
        setTypeface(Typeface.MONOSPACE, Typeface.BOLD);
        setTextColor(0xFFEAF2FF);
        setLineSpacing(0f, 1.05f);
        setPadding(dp(6), dp(3), dp(6), dp(3));
        GradientDrawable bg = new GradientDrawable();
        bg.setColor(0xB8000000);
        bg.setCornerRadius(dp(5));
        bg.setStroke(Math.max(1, dp(0.5f)), 0x40FFFFFF);
        setBackground(bg);
        setClickable(false);
        setFocusable(false);
        setLongClickable(false);
        setTextIsSelectable(false);
        setVisibility(GONE);
    }

    @Override
    public boolean dispatchTouchEvent(MotionEvent ev) {
        return false;
    }

    public void setPanelVisible(boolean visible) {
        if (mEnabled == visible) return;
        mEnabled = visible;
        updateState();
    }

    @Override
    protected void onAttachedToWindow() {
        super.onAttachedToWindow();
        updateState();
    }

    @Override
    protected void onDetachedFromWindow() {
        stopPolling();
        super.onDetachedFromWindow();
    }

    @Override
    protected void onWindowVisibilityChanged(int visibility) {
        super.onWindowVisibilityChanged(visibility);
        updateState();
    }

    private boolean canPoll() {
        return mEnabled && isAttachedToWindow() && getWindowVisibility() == VISIBLE;
    }

    private void updateState() {
        if (canPoll()) startPolling();
        else stopPolling();
    }

    private void startPolling() {
        if (mPolling) return;
        mPolling = true;
        if (sNativeReady) nativeSetEnabled(true);
        setVisibility(VISIBLE);
        mHandler.removeCallbacks(mRefresh);
        updateText();
        mHandler.postDelayed(mRefresh, POLL_MS);
    }

    private void stopPolling() {
        if (!mPolling) {
            if (!mEnabled) setVisibility(GONE);
            return;
        }
        mPolling = false;
        mHandler.removeCallbacks(mRefresh);
        if (sNativeReady) nativeSetEnabled(false);
        setVisibility(GONE);
    }

    private void updateText() {
        if (!sNativeReady) {
            setText("FPS --");
            return;
        }
        double[] s = nativeGetStats();
        if (s == null || s.length < 6 || s[0] <= 0.0) {
            setText("FPS --");
            return;
        }
        setText(String.format(Locale.US,
                "%.1f FPS  %.1f ms\nwork %.1f ms  max %.1f ms",
                s[0], s[1], s[4], s[5]));
    }

    private int dp(float value) {
        return Math.round(value * getResources().getDisplayMetrics().density);
    }
}
