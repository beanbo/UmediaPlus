/*
 * Portions derived from Media3Avi by Dustin Burckhardt (github.com/dburckh/Media3Avi,
 * Mp4VStreamHandler.java), licensed under the Apache License, Version 2.0:
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * NOTICE: the VOL walk (aspect ratio, vol_control_parameters, vop_time_increment_resolution) follows
 * dburckh's Mp4VStreamHandler.parseVideoObjectLayer; it was rewritten for UmediaPlus to also read
 * low_delay, the frame size, interlacing, sprite and quant_type, to compute the
 * vop_time_increment bit count the way the MPEG-4 Visual spec (and ffmpeg) do - dburckh's
 * log(res)/log(2)+1 is one bit too long when the resolution is a power of two - and to read
 * vop_coded, which the drop of not-coded VOPs depends on.
 */
package org.umediaplus.avi;

/**
 * Bit-level parsing of the MPEG-4 Part 2 (ISO/IEC 14496-2) headers the AVI extractor needs:
 * the Visual Object Sequence profile, the Video Object Layer and the first bits of each Video
 * Object Plane. Pure Java (runs in the JVM unit test).
 */
/* package */ final class Mpeg4Headers {

    static final int VOS_START = 0xB0;
    static final int USER_DATA_START = 0xB2;
    static final int GOV_START = 0xB3;
    static final int VOP_START = 0xB6;

    static final int VOP_I = 0;
    static final int VOP_P = 1;
    static final int VOP_B = 2;
    static final int VOP_S = 3;

    static final int VO_TYPE_SIMPLE = 1;
    static final int VO_TYPE_ADVANCED_SIMPLE = 17;

    private static final float[] ASPECT_RATIO = {1f, 1f, 12f / 11f, 10f / 11f, 16f / 11f, 40f / 33f};

    private Mpeg4Headers() {}

    /** Index of the next 00 00 01 prefix in [from, to), or -1. */
    static int findStartCode(byte[] b, int from, int to) {
        for (int i = from; i + 2 < to; i++) {
            if (b[i] == 0 && b[i + 1] == 0 && b[i + 2] == 1) {
                return i;
            }
        }
        return -1;
    }

    /** Decoded Video Object Layer fields. */
    static final class Vol {
        int voType = -1;
        int verid = 1;
        float pixelWidthHeightRatio = 1f;
        boolean volControlParameters;
        boolean lowDelay;
        int timeIncrementResolution;
        int timeIncrementBits;
        int width = -1;
        int height = -1;
        boolean interlaced;
        int spriteEnable;
        int quantType;
        /** False when the layer could not be walked to vop_time_increment_resolution. */
        boolean valid;

        @Override
        public String toString() {
            return "vo_type=" + voType + " " + width + "x" + height
                    + " low_delay=" + (volControlParameters ? (lowDelay ? "1" : "0") : "(absent)")
                    + " time_res=" + timeIncrementResolution + " quant=" + (quantType == 1 ? "mpeg" : "h263")
                    + (interlaced ? " interlaced" : "") + (spriteEnable != 0 ? " sprite=" + spriteEnable : "")
                    + (pixelWidthHeightRatio != 1f ? String.format(java.util.Locale.ROOT, " par=%.3f", pixelWidthHeightRatio) : "");
        }
    }

    /**
     * Parses a VOL whose start code (00 00 01 2x) ends right before {@code start}; {@code end} is
     * the end of the available bytes (the next start code or the chunk end).
     */
    static Vol parseVol(byte[] b, int start, int end) {
        Vol v = new Vol();
        Bits in = new Bits(b, start, end);
        in.skip(1); // random_accessible_vol
        v.voType = in.read(8); // video_object_type_indication
        if (in.read(1) == 1) { // is_object_layer_identifier
            v.verid = in.read(4);
            in.skip(3); // video_object_layer_priority
        }
        int aspect = in.read(4);
        if (aspect == 0xF) { // extended_PAR
            int w = in.read(8);
            int h = in.read(8);
            v.pixelWidthHeightRatio = (w > 0 && h > 0) ? w / (float) h : 1f;
        } else if (aspect > 0 && aspect < ASPECT_RATIO.length) {
            v.pixelWidthHeightRatio = ASPECT_RATIO[aspect];
        }
        if (in.read(1) == 1) { // vol_control_parameters
            v.volControlParameters = true;
            in.skip(2); // chroma_format
            v.lowDelay = in.read(1) == 1;
            if (in.read(1) == 1) { // vbv_parameters
                in.skip(15 + 1 + 15 + 1 + 15 + 1 + 3 + 11 + 1 + 15 + 1);
            }
        }
        int shape = in.read(2);
        if (shape == 3 && v.verid != 1) {
            in.skip(4); // video_object_layer_shape_extension
        }
        if (in.read(1) != 1) { // marker
            return v;
        }
        v.timeIncrementResolution = in.read(16);
        if (in.read(1) != 1 || v.timeIncrementResolution <= 0 || in.overrun) {
            return v;
        }
        v.timeIncrementBits = timeIncrementBits(v.timeIncrementResolution);
        v.valid = true;
        if (in.read(1) == 1) { // fixed_vop_rate
            in.skip(v.timeIncrementBits);
        }
        if (shape != 2) { // not binary-only
            if (shape == 0) { // rectangular
                in.skip(1);
                v.width = in.read(13);
                in.skip(1);
                v.height = in.read(13);
                in.skip(1);
            }
            v.interlaced = in.read(1) == 1;
            in.skip(1); // obmc_disable
            v.spriteEnable = in.read(v.verid == 1 ? 1 : 2);
            if (v.spriteEnable == 0) {
                if (v.verid != 1 && shape != 0) {
                    in.skip(1); // sadct_disable
                }
                if (in.read(1) == 1) { // not_8_bit
                    in.skip(4 + 4);
                }
                if (shape != 3) {
                    v.quantType = in.read(1);
                }
            }
        }
        if (in.overrun) {
            v.width = -1;
            v.height = -1;
        }
        return v;
    }

    /** Bits of vop_time_increment for a given resolution, as ffmpeg: av_log2(res - 1) + 1, min 1. */
    static int timeIncrementBits(int resolution) {
        int r = resolution - 1;
        int bits = r <= 0 ? 1 : 32 - Integer.numberOfLeadingZeros(r);
        return Math.max(1, bits);
    }

    /** Result of {@link #parseVop}. */
    static final class Vop {
        int codingType = -1;
        int moduloTimeBase;
        int timeIncrement;
        /** 1 coded, 0 not coded, -1 could not be decided (keep the VOP). */
        int coded = -1;
    }

    /**
     * Reads the start of a VOP whose start code (00 00 01 B6) ends right before {@code start}.
     * {@code timeBits} is the VOL's vop_time_increment length, or 0 when no VOL has been seen
     * (then the length is guessed from the marker bits, the way ffmpeg recovers streams whose VOL
     * is missing or lies about the resolution).
     */
    static Vop parseVop(byte[] b, int start, int end, int timeBits, Vop out) {
        out.codingType = -1;
        out.coded = -1;
        out.moduloTimeBase = 0;
        out.timeIncrement = 0;
        Bits in = new Bits(b, start, end);
        out.codingType = in.read(2);
        int modulo = 0;
        while (in.read(1) == 1 && !in.overrun && modulo < 64) {
            modulo++;
        }
        out.moduloTimeBase = modulo;
        if (in.read(1) != 1 || in.overrun) { // marker before vop_time_increment
            return out;
        }
        int afterMarker = in.position();
        int bits = timeBits;
        if (bits <= 0 || !markerFollows(in, bits)) {
            bits = guessTimeBits(b, start, end, afterMarker);
            if (bits <= 0) {
                return out;
            }
        }
        in.seek(afterMarker);
        out.timeIncrement = in.read(bits);
        if (in.read(1) != 1) { // marker after vop_time_increment
            return out;
        }
        int coded = in.read(1);
        if (!in.overrun) {
            out.coded = coded;
        }
        return out;
    }

    private static boolean markerFollows(Bits in, int bits) {
        int p = in.position();
        in.skip(bits);
        boolean ok = in.read(1) == 1 && !in.overrun;
        in.seek(p);
        return ok;
    }

    /**
     * In the spirit of ffmpeg's recovery (mpeg4videodec.c, "time_increment_bits ... is invalid"):
     * try each length and accept the first one followed by the marker bit and a readable vop_coded
     * bit. Only used when no usable VOL is known. A wrong guess can only mis-read vop_coded, and
     * the caller additionally requires a not-coded VOP to be tiny before dropping it.
     */
    private static int guessTimeBits(byte[] b, int start, int end, int afterMarkerBit) {
        for (int bits = 1; bits <= 16; bits++) {
            Bits in = new Bits(b, start, end);
            in.seek(afterMarkerBit);
            in.skip(bits);
            if (in.read(1) == 1) {
                in.read(1); // vop_coded must still be inside the buffer
                return in.overrun ? -1 : bits;
            }
        }
        return -1;
    }

    /** MSB-first bit reader over b[start, end). Reads past the end return 0 and set overrun. */
    static final class Bits {
        private final byte[] b;
        private final int start;
        private final int end;
        private int bit; // absolute bit position from b[0]
        boolean overrun;

        Bits(byte[] b, int start, int end) {
            this.b = b;
            this.start = start;
            this.end = Math.min(end, b.length);
            this.bit = start * 8;
        }

        int position() {
            return bit;
        }

        void seek(int bitPosition) {
            bit = bitPosition;
            overrun = bit > end * 8;
        }

        void skip(int n) {
            bit += n;
            if (bit > end * 8) overrun = true;
        }

        int read(int n) {
            int v = 0;
            for (int i = 0; i < n; i++) {
                int byteIndex = bit >> 3;
                int value;
                if (byteIndex >= end || byteIndex < start) {
                    overrun = true;
                    value = 0;
                } else {
                    value = (b[byteIndex] >> (7 - (bit & 7))) & 1;
                }
                v = (v << 1) | value;
                bit++;
            }
            return v;
        }
    }
}
