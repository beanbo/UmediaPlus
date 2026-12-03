package org.umediaplus.exo;

import android.content.Context;
import android.os.Handler;
import androidx.annotation.Nullable;
import androidx.annotation.OptIn;
import androidx.media3.common.C;
import androidx.media3.common.Format;
import androidx.media3.common.audio.AudioProcessor;
import androidx.media3.common.util.UnstableApi;
import androidx.media3.exoplayer.DefaultRenderersFactory;
import androidx.media3.exoplayer.ExoPlaybackException;
import androidx.media3.exoplayer.ForwardingRenderer;
import androidx.media3.exoplayer.Renderer;
import androidx.media3.exoplayer.RendererCapabilities;
import androidx.media3.exoplayer.audio.AudioRendererEventListener;
import androidx.media3.exoplayer.audio.AudioSink;
import androidx.media3.exoplayer.audio.DefaultAudioSink;
import androidx.media3.exoplayer.mediacodec.MediaCodecInfo;
import androidx.media3.exoplayer.mediacodec.MediaCodecSelector;
import androidx.media3.exoplayer.mediacodec.MediaCodecUtil;
import androidx.media3.exoplayer.video.VideoRendererEventListener;
import java.util.ArrayList;

/**
 * Renderer line-up, in priority order:
 *   video: MediaCodec (hardware first; the codec selector hides Google's SP-only MPEG-4 software
 *          decoder for ASP streams) -> FFmpeg MPEG-4 Part 2 -> FFmpeg H.264/HEVC/MPEG-2 (NextLib);
 *   audio: MediaCodec -> FFmpeg (AC3, E-AC3/JOC, DTS, TrueHD, MP2/MP3 ... via NextLib).
 * libVLC decoded every AC3/E-AC3/DTS track of the .mkv files in software ("adec avcodec" in the TV
 * telemetry); the TV's platform decoders mostly lack them, and FFmpeg takes over here the same way.
 * Decoder fallback is on: a MediaCodec that fails to initialise (the TV after a long standby) is
 * followed by the next decoder instead of an error.
 *
 * The audio sink is DefaultAudioSink wrapped in DelayAudioSink (live A/V offset, and the
 * passthrough gate: encoded AC3/DTS only reaches the output when passthrough is on - libVLC's
 * :spdif was opt-in too), with the boost/normalisation processor in its chain.
 */
@OptIn(markerClass = UnstableApi.class)
public final class UmpRenderersFactory extends DefaultRenderersFactory {

    private final GainNormalizeProcessor processor;
    private final EngineLog log;
    private DelayAudioSink audioSink;

    public UmpRenderersFactory(Context context, GainNormalizeProcessor processor,
                               MediaCodecSelector selector, EngineLog log) {
        super(context);
        this.processor = processor;
        this.log = log;
        setExtensionRendererMode(EXTENSION_RENDERER_MODE_ON);
        setEnableDecoderFallback(true);
        setMediaCodecSelector(selector);
    }

    /** The sink built for the player (null until the player has been built). */
    public DelayAudioSink audioSink() {
        return audioSink;
    }

    @Override
    protected AudioSink buildAudioSink(Context context, boolean enableFloatOutput,
                                       boolean enableAudioTrackPlaybackParams) {
        DefaultAudioSink sink = new DefaultAudioSink.Builder(context)
                .setAudioProcessors(new AudioProcessor[] {processor})
                .setEnableFloatOutput(false)
                .setEnableAudioOutputPlaybackParameters(enableAudioTrackPlaybackParams)
                .build();
        audioSink = new DelayAudioSink(sink);
        return audioSink;
    }

    @Override
    protected void buildVideoRenderers(Context context, int extensionRendererMode,
                                       MediaCodecSelector mediaCodecSelector,
                                       boolean enableDecoderFallback, Handler eventHandler,
                                       VideoRendererEventListener eventListener,
                                       long allowedVideoJoiningTimeMs, ArrayList<Renderer> out) {
        super.buildVideoRenderers(context, extensionRendererMode, mediaCodecSelector,
                enableDecoderFallback, eventHandler, eventListener, allowedVideoJoiningTimeMs, out);
        if (Mpeg4FfmpegVideoRenderer.isAvailable()) {
            out.add(new Mpeg4FfmpegVideoRenderer(allowedVideoJoiningTimeMs, eventHandler,
                    eventListener, MAX_DROPPED_VIDEO_FRAME_COUNT_TO_NOTIFY));
        } else {
            log.warn("FFmpeg MPEG-4 video unavailable: " + Mpeg4FfmpegVideoRenderer.unavailableReason());
        }
        try {
            out.add(new HardwareFirst(new io.github.anilbeesetti.nextlib.media3ext.ffdecoder.FfmpegVideoRenderer(
                    allowedVideoJoiningTimeMs, eventHandler, eventListener,
                    MAX_DROPPED_VIDEO_FRAME_COUNT_TO_NOTIFY)));
        } catch (Throwable t) {
            log.warn("FFmpeg video renderer unavailable: " + t);
        }
    }

    /**
     * Keeps "hardware first" when MediaCodec only reports EXCEEDS_CAPABILITIES. Media3 maps a track
     * to the renderer with the strictly HIGHEST declared support, so FFmpeg's HANDLED beat the
     * hardware decoder's EXCEEDS (declared level/size/rate caps, e.g. H.264 High@L5.1 on an Amlogic
     * that decodes it fine) and a 1080p episode that libVLC played in hardware ran in software on the
     * 32-bit TV SoC. For a MIME type with a hardware MediaCodec decoder, FFmpeg's HANDLED is lowered
     * to EXCEEDS: on the tie the earlier (MediaCodec) renderer wins, and DefaultTrackSelector still
     * selects an EXCEEDS track. FFmpeg keeps everything no MediaCodec takes at all (MediaCodec reports
     * UNSUPPORTED then). NextLib's renderer is final, hence the forwarding wrapper.
     */
    private static final class HardwareFirst extends ForwardingRenderer {
        private final RendererCapabilities capabilities;

        HardwareFirst(Renderer renderer) {
            super(renderer);
            RendererCapabilities inner = renderer.getCapabilities();
            capabilities = new RendererCapabilities() {
                @Override
                public String getName() {
                    return inner.getName();
                }

                @Override
                public int getTrackType() {
                    return inner.getTrackType();
                }

                @Override
                public int supportsFormat(Format format) throws ExoPlaybackException {
                    int caps = inner.supportsFormat(format);
                    if (RendererCapabilities.getFormatSupport(caps) == C.FORMAT_HANDLED
                            && hasHardwareDecoder(format.sampleMimeType)) {
                        return (caps & ~FORMAT_SUPPORT_MASK) | C.FORMAT_EXCEEDS_CAPABILITIES;
                    }
                    return caps;
                }

                @Override
                public int supportsMixedMimeTypeAdaptation() throws ExoPlaybackException {
                    return inner.supportsMixedMimeTypeAdaptation();
                }

                @Override
                public void setListener(RendererCapabilities.Listener listener) {
                    inner.setListener(listener);
                }

                @Override
                public void clearListener() {
                    inner.clearListener();
                }
            };
        }

        @Override
        public RendererCapabilities getCapabilities() {
            return capabilities;
        }

        private static boolean hasHardwareDecoder(@Nullable String mime) {
            if (mime == null) return false;
            try {
                for (MediaCodecInfo info : MediaCodecUtil.getDecoderInfos(mime, false, false)) {
                    if (info.hardwareAccelerated) return true;
                }
            } catch (MediaCodecUtil.DecoderQueryException e) {
                // No answer: leave FFmpeg's own verdict.
            }
            return false;
        }
    }

    @Override
    protected void buildAudioRenderers(Context context, int extensionRendererMode,
                                       MediaCodecSelector mediaCodecSelector,
                                       boolean enableDecoderFallback, AudioSink audioSink,
                                       Handler eventHandler, AudioRendererEventListener eventListener,
                                       ArrayList<Renderer> out) {
        super.buildAudioRenderers(context, extensionRendererMode, mediaCodecSelector,
                enableDecoderFallback, audioSink, eventHandler, eventListener, out);
        try {
            out.add(new io.github.anilbeesetti.nextlib.media3ext.ffdecoder.FfmpegAudioRenderer(
                    eventHandler, eventListener, audioSink));
        } catch (Throwable t) {
            log.warn("FFmpeg audio renderer unavailable: " + t);
        }
    }
}
