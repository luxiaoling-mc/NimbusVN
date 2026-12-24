package org.nimbusvn.platform;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.content.DialogInterface;
import android.view.inputmethod.InputMethodManager;
import android.widget.LinearLayout;
import android.widget.EditText;

import org.libsdl.app.SDLActivity;

/** Shared native input-box dialog (nimbus::platform Android backend). */
public class InputDialog {
    private static AlertDialog mInputDialog = null;
    private static String mInputResult = "";
    private static int mInputResultCode = -1;
    private static boolean mInputDone = false;

    public static void ShowInputBox(String title, String prompt, String text, String[] buttons) {
        final Activity act = SDLActivity.getContext();
        if (act == null) return;

        mInputDone = false;
        mInputResult = "";
        mInputResultCode = -1;

        act.runOnUiThread(new Runnable() {
            @Override
            public void run() {
                AlertDialog.Builder builder = new AlertDialog.Builder(act);
                builder.setTitle(title);
                builder.setMessage(prompt);
                builder.setCancelable(false);

                final EditText editText = new EditText(act);
                editText.setText(text);
                editText.selectAll();
                LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                        LinearLayout.LayoutParams.MATCH_PARENT,
                        LinearLayout.LayoutParams.WRAP_CONTENT
                );
                editText.setLayoutParams(lp);
                builder.setView(editText);

                if (buttons.length >= 1) {
                    builder.setPositiveButton(buttons[0], new DialogInterface.OnClickListener() {
                        @Override
                        public void onClick(DialogInterface dialog, int which) {
                            mInputResult = editText.getText().toString();
                            mInputResultCode = 0;
                            mInputDone = true;
                            mInputDialog = null;
                        }
                    });
                }
                if (buttons.length >= 2) {
                    builder.setNegativeButton(buttons[1], new DialogInterface.OnClickListener() {
                        @Override
                        public void onClick(DialogInterface dialog, int which) {
                            mInputResult = "";
                            mInputResultCode = -1;
                            mInputDone = true;
                            mInputDialog = null;
                        }
                    });
                }

                mInputDialog = builder.create();
                mInputDialog.show();

                editText.requestFocus();
                InputMethodManager imm = (InputMethodManager) act.getSystemService(Context.INPUT_METHOD_SERVICE);
                if (imm != null) {
                    imm.showSoftInput(editText, InputMethodManager.SHOW_IMPLICIT);
                }
            }
        });
    }

    public static int WaitInputResult() {
        while (!mInputDone) {
            try {
                Thread.sleep(50);
            } catch (InterruptedException e) {}
        }
        return mInputResultCode;
    }

    public static String GetInputResult() {
        return mInputResult;
    }
}
