package net.kdt.pojavlaunch;

import android.content.*;
import android.os.*;
import android.view.Gravity;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.TextView;
import androidx.appcompat.app.*;
import net.kdt.pojavlaunch.utils.*;

import java.util.concurrent.CountDownLatch;

import static net.kdt.pojavlaunch.prefs.LauncherPreferences.PREF_IGNORE_NOTCH;

public abstract class BaseActivity extends AppCompatActivity {

    /** SDL3 resolves its message box callback on the foreground MainActivity. */
    public int messageboxShowMessageBox(
            final int flags,
            final String title,
            final String message,
            final int[] buttonFlags,
            final int[] buttonIds,
            final String[] buttonTexts,
            final int[] colors) {
        if (buttonFlags == null || buttonIds == null || buttonTexts == null
                || buttonFlags.length != buttonIds.length || buttonIds.length != buttonTexts.length) {
            return -1;
        }

        final int[] selection = {-1};
        final CountDownLatch dismissed = new CountDownLatch(1);
        runOnUiThread(() -> {
            AlertDialog dialog = new AlertDialog.Builder(this).create();
            dialog.setTitle(title);
            dialog.setCancelable(false);
            dialog.setOnDismissListener(ignored -> dismissed.countDown());

            TextView messageView = new TextView(this);
            messageView.setGravity(Gravity.CENTER);
            messageView.setText(message);

            LinearLayout buttons = new LinearLayout(this);
            buttons.setOrientation(LinearLayout.HORIZONTAL);
            buttons.setGravity(Gravity.CENTER);
            for (int i = 0; i < buttonTexts.length; i++) {
                Button button = new Button(this);
                final int buttonId = buttonIds[i];
                button.setText(buttonTexts[i]);
                button.setOnClickListener(view -> {
                    selection[0] = buttonId;
                    dialog.dismiss();
                });
                buttons.addView(button);
            }

            LinearLayout content = new LinearLayout(this);
            content.setOrientation(LinearLayout.VERTICAL);
            content.addView(messageView);
            content.addView(buttons);
            dialog.setView(content);
            dialog.show();
        });

        try {
            dismissed.await();
        } catch (InterruptedException exception) {
            Thread.currentThread().interrupt();
            return -1;
        }
        return selection[0];
    }

    @Override
    protected void attachBaseContext(Context newBase) {
        super.attachBaseContext(LocaleUtils.setLocale(newBase));
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        LocaleUtils.setLocale(this);
        Tools.setFullscreen(this, setFullscreen());
        Tools.updateWindowSize(this);
    }

    /** @return Whether the activity should be set as a fullscreen one */
    public boolean setFullscreen(){
        return true;
    }


    @Override
    public void startActivity(Intent i) {
        super.startActivity(i);
        //new Throwable("StartActivity").printStackTrace();
    }

    @Override
    protected void onResume() {
        super.onResume();
        Tools.checkStorageInteractive(this);
    }

    @Override
    protected void onPostResume() {
        super.onPostResume();
        Tools.setFullscreen(this, setFullscreen());
        Tools.ignoreNotch(shouldIgnoreNotch(),this);
    }

    /** @return Whether or not the notch should be ignored */
    protected boolean shouldIgnoreNotch(){
        return PREF_IGNORE_NOTCH;
    }
}
