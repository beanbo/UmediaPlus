package org.umediaplus.exo;

import androidx.annotation.OptIn;
import androidx.media3.common.MimeTypes;
import androidx.media3.common.util.UnstableApi;
import androidx.media3.exoplayer.mediacodec.MediaCodecInfo;
import androidx.media3.exoplayer.mediacodec.MediaCodecSelector;
import androidx.media3.exoplayer.mediacodec.MediaCodecUtil;
import java.util.ArrayList;
import java.util.List;
import org.umediaplus.avi.AviStats;

/**
 * MediaCodec choice. Hardware decoders stay first, as Media3 orders them. One exception:
 * Android's own SOFTWARE MPEG-4 decoders (c2.android.mpeg4.decoder, OMX.google.mpeg4.decoder)
 * implement Simple Profile only. Fed XviD Advanced Simple they do not fail, they garble: on the
 * API 36 emulator Grey's Anatomy s07e04 (packed DivX, B-frames) came out as a smear of broken
 * macroblocks while the very same samples decode cleanly in ffmpeg (Desperate Housewives happened
 * to look right). So when the current media's MPEG-4 is ASP (the AVI extractor's VOL parse, or
 * the gateway's bframes hint) they are removed from the list: a hardware decoder (the TV's
 * Amlogic one) or FFmpeg takes the track, and with neither the engine reports "no decoder" before
 * the first frame, which makes the C++ side fall back to libVLC - better than a garbled picture.
 * The open() option "mpeg4SoftwareAsp" keeps them anyway, for diagnostics.
 */
@OptIn(markerClass = UnstableApi.class)
public final class UmpCodecSelector implements MediaCodecSelector {

    private final AviStats aviStats;
    private final EngineLog log;
    private volatile String lastLogged = "";
    private volatile boolean allowSoftwareAsp;

    public UmpCodecSelector(AviStats aviStats, EngineLog log) {
        this.aviStats = aviStats;
        this.log = log;
    }

    static boolean isGoogleSoftwareMpeg4(String name) {
        String n = name.toLowerCase(java.util.Locale.ROOT);
        return n.startsWith("c2.android.mpeg4") || n.startsWith("omx.google.mpeg4");
    }

    @Override
    public List<MediaCodecInfo> getDecoderInfos(String mimeType, boolean requiresSecureDecoder,
                                                boolean requiresTunnelingDecoder)
            throws MediaCodecUtil.DecoderQueryException {
        List<MediaCodecInfo> infos = MediaCodecSelector.DEFAULT.getDecoderInfos(
                mimeType, requiresSecureDecoder, requiresTunnelingDecoder);
        if (!MimeTypes.VIDEO_MP4V.equals(mimeType) || !aviStats.isMpeg4Asp() || allowSoftwareAsp) {
            return infos;
        }
        ArrayList<MediaCodecInfo> kept = new ArrayList<>(infos.size());
        StringBuilder removed = new StringBuilder();
        for (MediaCodecInfo info : infos) {
            if (isGoogleSoftwareMpeg4(info.name)) {
                if (removed.length() > 0) removed.append(", ");
                removed.append(info.name);
            } else {
                kept.add(info);
            }
        }
        if (removed.length() > 0) {
            String line = "MPEG-4 ASP - skipping Simple-Profile-only software decoders " + removed
                    + (kept.isEmpty() ? (Mpeg4FfmpegVideoRenderer.isAvailable() ? " (FFmpeg decodes)"
                    : " - no other MPEG-4 decoder") : "");
            if (!line.equals(lastLogged)) {
                lastLogged = line;
                log.module(line);
            }
        }
        return kept;
    }

    /** Diagnostics: keep the SP-only software decoders even for ASP (open() option). */
    public void setAllowSoftwareAsp(boolean allow) {
        allowSoftwareAsp = allow;
    }

    public void resetLogOnce() {
        lastLogged = "";
    }
}
