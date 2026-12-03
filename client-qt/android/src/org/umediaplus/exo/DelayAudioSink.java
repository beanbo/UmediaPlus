package org.umediaplus.exo;

import androidx.annotation.OptIn;
import androidx.media3.common.Format;
import androidx.media3.common.MimeTypes;
import androidx.media3.common.util.UnstableApi;
import androidx.media3.exoplayer.audio.AudioSink;
import androidx.media3.exoplayer.audio.ForwardingAudioSink;

/**
 * Two things around Media3's DefaultAudioSink.
 *
 * 1. Passthrough gate. With passthrough off (the default, as libVLC's opt-in :spdif) the sink
 * claims it cannot take encoded AC3/E-AC3/DTS/TrueHD, so the renderers decode to PCM (MediaCodec,
 * else FFmpeg) instead of bitstreaming to an output that may not be there. Decided per open().
 *
 * 2. Live audio delay (the player's "Синхр." cells and per-episode saved offsets; libVLC's
 * libvlc_audio_set_delay): positive = audio LATER than the picture.
 *
 * ExoPlayer's clock is the audio sink's position when audio plays, and video frames are shown when
 * that clock reaches their timestamp. Reporting the position shifted forward by the delay makes the
 * picture run ahead of the sound by exactly that amount - i.e. the sound comes later. It can change
 * at any moment: a larger delay makes video drop a few frames to catch up, a smaller one holds the
 * picture until the clock has passed it again (MediaCodecAudioRenderer never lets its position go
 * backwards). Clamped to +-1000 ms like the libVLC path; the reported position is never negative.
 */
@OptIn(markerClass = UnstableApi.class)
public final class DelayAudioSink extends ForwardingAudioSink {

    private static final long MAX_DELAY_US = 1_000_000L;
    private volatile long delayUs;
    private volatile boolean allowEncoded;

    public DelayAudioSink(AudioSink sink) {
        super(sink);
    }

    public void setDelayMs(int delayMs) {
        long us = delayMs * 1000L;
        delayUs = Math.max(-MAX_DELAY_US, Math.min(MAX_DELAY_US, us));
    }

    public int getDelayMs() {
        return (int) (delayUs / 1000);
    }

    /** Passthrough of encoded audio (AC3/DTS to HDMI/S/PDIF) allowed - takes effect per open(). */
    public void setAllowEncoded(boolean allow) {
        allowEncoded = allow;
    }

    private boolean blocked(Format format) {
        if (allowEncoded) return false;
        // Anything that is not PCM would be sent to the output encoded.
        return !MimeTypes.AUDIO_RAW.equals(format.sampleMimeType);
    }

    @Override
    public boolean supportsFormat(Format format) {
        return !blocked(format) && super.supportsFormat(format);
    }

    @Override
    public int getFormatSupport(Format format) {
        return blocked(format) ? SINK_FORMAT_UNSUPPORTED : super.getFormatSupport(format);
    }

    @Override
    public long getCurrentPositionUs(boolean sourceEnded) {
        long position = super.getCurrentPositionUs(sourceEnded);
        if (position == CURRENT_POSITION_NOT_SET) {
            return position;
        }
        return Math.max(0, position + delayUs);
    }
}
