package org.umediaplus;

import android.content.Context;
import android.media.AudioManager;

/**
 * Трой's quick «тише / громче / выключи звук / громкость 30»: the TV's own volume (the music stream,
 * what the remote's volume keys move), with the TV's own volume bar shown as the answer — no voice.
 * Every call returns the new level in percent, or -1 when the TV refused.
 */
public final class UmpSound {

    private UmpSound() { }

    private static AudioManager am(Context c) {
        return (AudioManager) c.getSystemService(Context.AUDIO_SERVICE);
    }

    private static int percent(AudioManager a) {
        int max = Math.max(1, a.getStreamMaxVolume(AudioManager.STREAM_MUSIC));
        return Math.round(100f * a.getStreamVolume(AudioManager.STREAM_MUSIC) / max);
    }

    /** dir +1 louder, -1 quieter, by `steps` units of about 7 % each. Louder also unmutes. */
    public static int step(Context c, int dir, int steps) {
        try {
            AudioManager a = am(c);
            int max = a.getStreamMaxVolume(AudioManager.STREAM_MUSIC);
            int cur = a.getStreamVolume(AudioManager.STREAM_MUSIC);
            if (dir > 0 && a.isStreamMute(AudioManager.STREAM_MUSIC))
                a.adjustStreamVolume(AudioManager.STREAM_MUSIC, AudioManager.ADJUST_UNMUTE, 0);
            int unit = Math.max(1, Math.round(max * 0.07f));
            int next = Math.max(0, Math.min(max, cur + dir * unit * Math.max(1, steps)));
            a.setStreamVolume(AudioManager.STREAM_MUSIC, next, AudioManager.FLAG_SHOW_UI);
            return percent(a);
        } catch (Throwable t) {
            return -1;
        }
    }

    /** An exact level, 0..100 %. */
    public static int set(Context c, int pct) {
        try {
            AudioManager a = am(c);
            int max = a.getStreamMaxVolume(AudioManager.STREAM_MUSIC);
            if (a.isStreamMute(AudioManager.STREAM_MUSIC))
                a.adjustStreamVolume(AudioManager.STREAM_MUSIC, AudioManager.ADJUST_UNMUTE, 0);
            a.setStreamVolume(AudioManager.STREAM_MUSIC, Math.round(max * Math.max(0, Math.min(100, pct)) / 100f),
                              AudioManager.FLAG_SHOW_UI);
            return percent(a);
        } catch (Throwable t) {
            return -1;
        }
    }

    /** Sound off (true) or back on (false). */
    public static int mute(Context c, boolean on) {
        try {
            AudioManager a = am(c);
            a.adjustStreamVolume(AudioManager.STREAM_MUSIC, on ? AudioManager.ADJUST_MUTE : AudioManager.ADJUST_UNMUTE,
                                 AudioManager.FLAG_SHOW_UI);
            return percent(a);
        } catch (Throwable t) {
            return -1;
        }
    }
}
