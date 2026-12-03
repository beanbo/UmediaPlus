package org.umediaplus;

import android.app.Activity;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.speech.RecognizerIntent;

import java.util.ArrayList;
import java.util.List;

/**
 * Voice search off the remote's microphone.
 *
 * Typing a series name on a TV means walking a D-pad across an on-screen keyboard one letter at a
 * time — the single most laborious thing in the whole app. The remote has a microphone; this hands
 * the query to it.
 *
 * Deliberately the ACTIVITY route (RecognizerIntent) rather than driving SpeechRecognizer ourselves:
 * the recognizer app owns RECORD_AUDIO, so we need no microphone permission at all, and the user
 * gets the system's own familiar "speak now" panel instead of something we would have to build and
 * style for a ten-foot screen. The cost is that the answer comes back through onActivityResult,
 * which is why UmpActivity exists.
 *
 * Nothing here assumes the feature is present: TV boxes ship wildly different assistant stacks, and
 * on one without a recognizer isAvailable() is false and the button never appears.
 */
public final class UmpVoice {

    /** Request code for our recognizer activity; UmpActivity routes results back by this. */
    public static final int REQUEST = 0x554d50;   // 'UMP'

    private static native void nativeResult(String text);

    private static android.speech.tts.TextToSpeech tts;
    private static boolean ready;
    private static String pending;

    public static void readAnswer(Context context, String text) {
        new android.os.Handler(android.os.Looper.getMainLooper()).post(() -> {
            pending = text;
            if (text.isEmpty()) { if (tts != null) tts.stop(); return; }
            if (tts != null) { if (ready) sayPending(); return; }
            tts = new android.speech.tts.TextToSpeech(context.getApplicationContext(), status -> {
                ready = status == android.speech.tts.TextToSpeech.SUCCESS;
                if (ready) {
                    tts.setLanguage(java.util.Locale.forLanguageTag("ru-RU"));
                    sayPending();
                }
            });
        });
    }

    private static void sayPending() {
        if (pending == null || pending.isEmpty()) return;
        int max = android.speech.tts.TextToSpeech.getMaxSpeechInputLength();
        tts.speak(pending.substring(0, Math.min(max, pending.length())),
                android.speech.tts.TextToSpeech.QUEUE_FLUSH, null, "troy-answer");
        pending = "";
    }

    private UmpVoice() { }

    /**
     * True when something on this device can actually answer a recognition intent. Needs the
     * <queries> declaration in the manifest, or package visibility hides the recognizer and this
     * says false on a device where speech works perfectly well.
     */
    public static boolean isAvailable(Context ctx) {
        try {
            PackageManager pm = ctx.getPackageManager();
            List<?> hits = pm.queryIntentActivities(
                    new Intent(RecognizerIntent.ACTION_RECOGNIZE_SPEECH), 0);
            return hits != null && !hits.isEmpty();
        } catch (Exception e) {
            return false;
        }
    }

    /**
     * Opens the system's recognition panel. Starting an activity is UI-thread business, so this
     * posts and answers true straight away; a failure to launch comes back the same way a real
     * answer would — as an empty result — so the caller has exactly one path to unwind.
     */
    public static boolean start(final Activity activity, final String prompt) {
        if (activity == null)
            return false;
        activity.runOnUiThread(new Runnable() {
            @Override public void run() {
                try {
                    Intent i = new Intent(RecognizerIntent.ACTION_RECOGNIZE_SPEECH);
                    i.putExtra(RecognizerIntent.EXTRA_LANGUAGE_MODEL,
                               RecognizerIntent.LANGUAGE_MODEL_FREE_FORM);
                    // Film and series titles are what gets spoken here, and the catalogue is Russian.
                    i.putExtra(RecognizerIntent.EXTRA_LANGUAGE, "ru-RU");
                    i.putExtra(RecognizerIntent.EXTRA_MAX_RESULTS, 1);
                    if (prompt != null && !prompt.isEmpty())
                        i.putExtra(RecognizerIntent.EXTRA_PROMPT, prompt);
                    activity.startActivityForResult(i, REQUEST);
                } catch (Exception e) {
                    nativeResult("");   // no onActivityResult will arrive — unstick the overlay
                }
            }
        });
        return true;
    }

    /**
     * Called by UmpActivity for our request code. An empty string means "nothing recognized" — the
     * user cancelled or the recognizer heard silence — and the native side treats that as a no-op
     * rather than as an empty search.
     */
    public static void deliver(int resultCode, Intent data) {
        String text = "";
        try {
            if (resultCode == Activity.RESULT_OK && data != null) {
                ArrayList<String> hits = data.getStringArrayListExtra(RecognizerIntent.EXTRA_RESULTS);
                if (hits != null && !hits.isEmpty() && hits.get(0) != null)
                    text = hits.get(0);
            }
        } catch (Exception ignored) {
        }
        nativeResult(text);
    }
}
