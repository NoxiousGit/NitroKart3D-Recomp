package org.nitrobuilder.portablefixture;

import android.app.Activity;
import android.os.Bundle;
import android.util.Log;
import android.view.Gravity;
import android.widget.TextView;

public final class MainActivity extends Activity {
    static { System.loadLibrary("portable"); }

    private static native int score(int input);

    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        int result = score(23);
        if (result != 73) throw new IllegalStateException("Unexpected native result " + result);
        String message = "ARM64 JNI verified · " + result;
        Log.i("PortableFixture", message);
        TextView view = new TextView(this);
        view.setGravity(Gravity.CENTER);
        view.setTextSize(24);
        view.setText(message);
        setContentView(view);
    }
}
