package org.umediaplus.exo;

import android.os.Handler;
import android.view.Surface;
import androidx.annotation.Nullable;
import androidx.annotation.OptIn;
import androidx.media3.common.C;
import androidx.media3.common.Format;
import androidx.media3.common.MimeTypes;
import androidx.media3.common.util.UnstableApi;
import androidx.media3.decoder.CryptoConfig;
import androidx.media3.decoder.Decoder;
import androidx.media3.decoder.DecoderException;
import androidx.media3.decoder.DecoderInputBuffer;
import androidx.media3.decoder.VideoDecoderOutputBuffer;
import androidx.media3.exoplayer.RendererCapabilities;
import androidx.media3.exoplayer.video.DecoderVideoRenderer;
import androidx.media3.exoplayer.video.VideoRendererEventListener;
import java.lang.reflect.Constructor;
import java.lang.reflect.Field;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;

/**
 * FFmpeg software decoding of MPEG-4 Part 2 (XviD/DivX Advanced Simple) for devices whose only
 * MPEG-4 MediaCodec is Android's Simple-Profile software decoder - the emulator, and any TV whose
 * hardware decoder refuses the stream.
 *
 * NextLib's (io.github.anilbeesetti:nextlib-media3ext) Java side only maps H.264/HEVC/AV1/
 * MPEG-1/2/VP8/VP9 MIME types to FFmpeg decoder names, so video/mp4v-es is "unsupported" even with
 * an FFmpeg that could decode it. Its FfmpegVideoDecoder (package-private) is reused here through
 * reflection: constructed for a MIME type it accepts, its native context is then re-initialised
 * with the "mpeg4" decoder and the stream's VOL as extradata. Rendering to the Surface is NextLib's.
 * If anything in that reflection is missing (a NextLib upgrade renamed a member) the renderer
 * reports the format as unsupported and logs why once; the MediaCodec path is unaffected.
 *
 * STATUS (2026-09-23): DORMANT. The pinned NextLib 1.11.1-0.16.0 builds libavcodec WITHOUT the
 * mpeg4 decoder (ffmpegHasDecoder("mpeg4") is false; its mpeg4 strings come from the parser), so
 * isAvailable() is false and this class only produces the "FFmpeg MPEG-4 unavailable" log line.
 * It switches itself on for an FFmpeg build that has the decoder; that path has not been run.
 */
@OptIn(markerClass = UnstableApi.class)
public final class Mpeg4FfmpegVideoRenderer extends DecoderVideoRenderer {

    private static final String NEXT = "io.github.anilbeesetti.nextlib.media3ext.ffdecoder.";
    private static final int NUM_BUFFERS = 4;

    private static Boolean available;
    private static String unavailableReason = "";
    private static Constructor<?> ctor;
    private static Method mInitialize;
    private static Method mRelease;
    private static Method mRenderToSurface;
    private static Method mSetOutputMode;
    private static Field fNativeContext;
    private static Field fCodecName;

    private final int threads;
    @Nullable private Object decoder;

    public Mpeg4FfmpegVideoRenderer(long allowedJoiningTimeMs, @Nullable Handler eventHandler,
                                    @Nullable VideoRendererEventListener eventListener,
                                    int maxDroppedFramesToNotify) {
        super(allowedJoiningTimeMs, eventHandler, eventListener, maxDroppedFramesToNotify);
        // Frame threads add a frame of latency each; a 720x400 XviD needs no more than two.
        threads = Math.max(1, Math.min(2, Runtime.getRuntime().availableProcessors()));
    }

    /** Whether NextLib's FFmpeg with an mpeg4 decoder is usable; the reason when it is not. */
    public static synchronized boolean isAvailable() {
        if (available != null) {
            return available;
        }
        try {
            Class<?> lib = Class.forName(NEXT + "FfmpegLibrary");
            if (!(Boolean) lib.getMethod("isAvailable").invoke(null)) {
                throw new IllegalStateException("FFmpeg native library not loadable");
            }
            Method has = lib.getDeclaredMethod("ffmpegHasDecoder", String.class);
            has.setAccessible(true);
            if (!(Boolean) has.invoke(null, "mpeg4")) {
                throw new IllegalStateException("libavcodec has no mpeg4 decoder");
            }
            Class<?> dec = Class.forName(NEXT + "FfmpegVideoDecoder");
            ctor = dec.getDeclaredConstructor(int.class, int.class, int.class, int.class, Format.class);
            ctor.setAccessible(true);
            mInitialize = dec.getDeclaredMethod("ffmpegInitialize", String.class, byte[].class, int.class);
            mInitialize.setAccessible(true);
            mRelease = dec.getDeclaredMethod("ffmpegRelease", long.class);
            mRelease.setAccessible(true);
            mRenderToSurface = dec.getDeclaredMethod("renderToSurface",
                    VideoDecoderOutputBuffer.class, Surface.class);
            mRenderToSurface.setAccessible(true);
            mSetOutputMode = dec.getDeclaredMethod("setOutputMode", int.class);
            mSetOutputMode.setAccessible(true);
            fNativeContext = dec.getDeclaredField("nativeContext");
            fNativeContext.setAccessible(true);
            fCodecName = dec.getDeclaredField("codecName");
            fCodecName.setAccessible(true);
            available = true;
        } catch (Throwable t) {
            Throwable c = t instanceof InvocationTargetException && t.getCause() != null ? t.getCause() : t;
            unavailableReason = c.toString();
            available = false;
        }
        return available;
    }

    public static synchronized String unavailableReason() {
        return unavailableReason;
    }

    @Override
    public String getName() {
        return "UmpFfmpegMpeg4VideoRenderer";
    }

    @Override
    public int supportsFormat(Format format) {
        if (!MimeTypes.VIDEO_MP4V.equals(format.sampleMimeType)) {
            return RendererCapabilities.create(C.FORMAT_UNSUPPORTED_TYPE);
        }
        if (!isAvailable()) {
            return RendererCapabilities.create(C.FORMAT_UNSUPPORTED_SUBTYPE);
        }
        if (format.cryptoType != C.CRYPTO_TYPE_NONE) {
            return RendererCapabilities.create(C.FORMAT_UNSUPPORTED_DRM);
        }
        return RendererCapabilities.create(C.FORMAT_HANDLED, ADAPTIVE_SEAMLESS,
                TUNNELING_NOT_SUPPORTED);
    }

    @SuppressWarnings("unchecked")
    @Override
    protected Decoder<DecoderInputBuffer, ? extends VideoDecoderOutputBuffer, ? extends DecoderException>
            createDecoder(Format format, @Nullable CryptoConfig cryptoConfig) throws DecoderException {
        if (!isAvailable()) {
            throw new DecoderException("FFmpeg mpeg4 unavailable: " + unavailableReason);
        }
        int inputSize = format.maxInputSize != Format.NO_VALUE ? format.maxInputSize : 768 * 1024;
        try {
            // Built for MPEG-2 (a MIME type NextLib maps), then re-pointed at "mpeg4".
            Format carrier = format.buildUpon()
                    .setSampleMimeType(MimeTypes.VIDEO_MPEG2)
                    .setInitializationData(null)
                    .build();
            Object d = ctor.newInstance(NUM_BUFFERS, NUM_BUFFERS, inputSize, threads, carrier);
            long context = fNativeContext.getLong(d);
            if (context != 0) {
                mRelease.invoke(d, context);
            }
            byte[] extraData = format.initializationData.isEmpty()
                    ? null : format.initializationData.get(0);
            long mpeg4 = (Long) mInitialize.invoke(d, "mpeg4", extraData, threads);
            if (mpeg4 == 0) {
                fNativeContext.setLong(d, 0);
                throw new DecoderException("avcodec mpeg4 initialisation failed");
            }
            fNativeContext.setLong(d, mpeg4);
            fCodecName.set(d, "mpeg4");
            decoder = d;
            return (Decoder<DecoderInputBuffer, ? extends VideoDecoderOutputBuffer,
                    ? extends DecoderException>) d;
        } catch (DecoderException e) {
            throw e;
        } catch (InvocationTargetException e) {
            throw new DecoderException("FFmpeg mpeg4 decoder: " + e.getCause(), e.getCause());
        } catch (ReflectiveOperationException | RuntimeException e) {
            throw new DecoderException("FFmpeg mpeg4 decoder: " + e, e);
        }
    }

    @Override
    protected void renderOutputBufferToSurface(VideoDecoderOutputBuffer outputBuffer, Surface surface)
            throws DecoderException {
        Object d = decoder;
        try {
            if (d == null) {
                throw new DecoderException("render before the decoder exists");
            }
            mRenderToSurface.invoke(d, outputBuffer, surface);
        } catch (InvocationTargetException e) {
            Throwable c = e.getCause();
            throw c instanceof DecoderException ? (DecoderException) c
                    : new DecoderException("FFmpeg render: " + c, c);
        } catch (IllegalAccessException e) {
            throw new DecoderException("FFmpeg render: " + e, e);
        } finally {
            outputBuffer.release();
        }
    }

    @Override
    protected void setDecoderOutputMode(int outputMode) {
        Object d = decoder;
        if (d != null) {
            try {
                mSetOutputMode.invoke(d, outputMode);
            } catch (ReflectiveOperationException ignored) {
                // Output mode stays NextLib's default (surface), which is the one used here.
            }
        }
    }
}
