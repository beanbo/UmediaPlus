package org.umediaplus;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Canvas;
import android.graphics.CornerPathEffect;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.PathMeasure;
import android.graphics.RectF;
import android.graphics.Shader;
import android.graphics.Typeface;
import android.view.View;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.util.ArrayList;

/**
 * What Трой's card shows in place of his spark when something was simply DONE (UmpTroy kind "glyph", from
 * Haiku::showGlyph) — no voice, mostly no words. The owner, 17.10.2026: «иногда не стоит отвечать, а
 * просто делать … можем просто проиграть красивую анимацию», and then «навали ещё прикольных анимаций в
 * зависимости от сценария (как пример — уборка)».
 *
 * The player's commands (VoiceMedia, done on the TV itself): ▶ folds into ⏸ and back, the next/previous
 * arrows slide in, the circular arrow of a jump is drawn on with the amount inside it, the volume's arcs
 * light up to the level. Each moves once, in about three quarters of a second, under a ring rippling out
 * like a key being pressed.
 *
 * The house (VoiceScene, done by Home Assistant / Claude, whose plain «Готово, …» is then not spoken): the
 * robot vacuum drives off along an S, leaving a clean stripe and sparkles where the dust was, or rolls home
 * to its dock; bulbs going out (or on) one room after another; a snowflake drawn arm by arm with snow
 * falling past it, a flickering flame, a fan spinning up or running down, a thermostat counting to the
 * temperature; wind lines curling in for the breezers; the windows of the house going dark one by one when
 * you leave, lighting up with confetti for guests; equalizer bars and a note for music; a clapperboard
 * snapping shut for a film; a crescent and twinkling stars for «спокойной ночи», the sun rising for «доброе
 * утро»; a beating heart for «спасибо». These move for a second or two and then stay alive (the brush
 * spins, the flame flickers, the bars dance, the stars twinkle) until the card goes.
 *
 * A command that could not be done («Следующей серии нет») shakes its head in grey.
 *
 * The second batch (the owner, 17.10.2026: «делай все» — twenty more):
 * - the house tells: the flat as a little plan with ticks over the rooms the vacuum has cleaned
 *   (vacDone) or the room it is in now (vacWhere); the robot stuck, wobbling under a red «!» (vacStuck);
 *   a drop falling into a spreading puddle under a pulsing red glow (leak); the wind dying down inside a
 *   timer ring that closes with a tick (airDone); the doorbell swinging and ringing (bell);
 * - answers as pictures: a clock whose hands spin round to the time (clock); a thermometer filling to
 *   the temperature (thermo); a ring of what has played with the minutes left in it (remain); an umbrella
 *   opening in the rain, or the sun when none is needed (umbrella);
 * - the player: CC flipping on or crossed out (cc); one voice's bubble giving way to another (dub); a
 *   speedometer needle swinging to the new speed (speed); a moon in a countdown ring (sleep); a record
 *   spinning with the song's own cover on its label as the tonearm comes down (vinyl); a heart dropping
 *   into a bookmark (save);
 * - Трой himself: his spark tilting its head under a «?» (huh), waving with a ripple of its rays (wave);
 *   a plug pulled out of the socket with a spark — or pushed back in, with a tick (plug).
 *
 * Kids mode by voice (docs/27-kids-mode.md, stage 5; the plan's mockup 5): a padlock (lock) — its shackle
 * dropping shut with a click and sparkles when the mode comes on (in), lifting and swinging open with a tick
 * when a grown-up's voice turns it off (out), and staying shut, tugged at, when a child asks (no).
 *
 * extra (JSON): {k: kind, ok: bool, v/u: an amount («30», «сек»), lvl: the volume 0..100,
 * var: a variant (vacuum go|dock, lights on|off, climate on|off|cool|heat, air on|off, cc on|off,
 * sleep on|off, plug out|in, lock in|out|no), n: how many rooms (lights), deg: a temperature (climate, thermo),
 * rooms: ["кухня", …] (vacDone), room: "коридор" (vacWhere), h/m: the time (clock), frac: 0..1 played
 * (remain), rain: bool (umbrella), x/from: the speed (speed), img: a cover's URL (vinyl)}. Drawn, not
 * typed, except numbers.
 */
final class UmpGlyph extends View {

    private static final int ACCENT = 0xFFD97757;      // UmpTroy's terracotta
    private static final int ERROR = 0xFFE5675C;
    private static final int INK = 0xFFF5F4EE;
    private static final int MUTED = 0xFFA6A39A;
    private static final int CARD = 0xFF262624;
    private static final int DARK = 0xFF1C1B19;
    private static final int GOLD = 0xFFFFC24D;
    private static final int ICE = 0xFF8CCBF2, SNOW = 0xFFE3F3FF;
    private static final int FIRE = 0xFFFF7E45;
    private static final int MINT = 0xFF7ED6C2;
    private static final int NIGHT = 0xFF97A2FF, MOON = 0xFFF6E7B0, STAR = 0xFFFFF3C8;
    private static final int PINK = 0xFFFF6F86;
    private static final int SKY = 0xFF7FB8FF;
    private static final int GLASS_OFF = 0xFF4E4A45, GLASS_ON = 0xFFFFD36B;
    private static final int OK_GREEN = 0xFF8DBF7E;
    private static final int WATER = 0xFF6FB6FF;
    private static final int[] CONFETTI = { ACCENT, GOLD, MINT, PINK, SKY };

    // The flat as a schematic plan (the robot's map, tools/troy and docs/claude/vacuum.md): each room's
    // rectangle (x0, y0, x1, y1) in units of the view's size, from its centre.
    private static final String[] ROOMS = { "спальня", "кладовая", "офис", "коридор", "зал", "кухня", "прихожая" };
    private static final float[][] PLAN = {
        { -0.40f, -0.30f, -0.12f, -0.06f }, { -0.12f, -0.30f, 0.08f, -0.06f }, { 0.08f, -0.30f, 0.40f, -0.06f },
        { -0.40f, -0.06f, 0.40f, 0.06f },
        { -0.40f, 0.06f, -0.04f, 0.30f }, { -0.04f, 0.06f, 0.24f, 0.30f }, { 0.24f, 0.06f, 0.40f, 0.30f } };
    // Трой's spark (UmpTroy.Spark): twelve rays of slightly different length, weight and angle.
    private static final float[] SPARK_LEN = { 1.00f, .80f, .93f, .72f, .97f, .83f, .90f, .76f, 1.00f, .84f, .92f, .78f };
    private static final float[] SPARK_W = { .17f, .15f, .165f, .14f, .17f, .15f, .16f, .145f, .17f, .155f, .16f, .15f };
    private static final int[] SPARK_JIT = { 0, 4, -3, 2, -4, 3, -2, 4, -3, 1, -1, 3 };

    // The play triangle cut in two at its middle, and the pause bars, as quads (x, y × 4) in units of
    // the glyph's half-height: each half of the triangle becomes one bar — the classic fold.
    private static final float[] PLAY_L = { -0.6f, -0.75f, 0.075f, -0.375f, 0.075f, 0.375f, -0.6f, 0.75f };
    private static final float[] PLAY_R = { 0.075f, -0.375f, 0.75f, 0f, 0.75f, 0f, 0.075f, 0.375f };
    private static final float[] PAUSE_L = { -0.6f, -0.75f, -0.15f, -0.75f, -0.15f, 0.75f, -0.6f, 0.75f };
    private static final float[] PAUSE_R = { 0.15f, -0.75f, 0.6f, -0.75f, 0.6f, 0.75f, 0.15f, 0.75f };

    // Dust on the floor (x, y in units of the view's size, from its centre) the robot drives through.
    private static final float[] DUST = { -0.31f, 0.11f, -0.27f, -0.04f, -0.21f, -0.05f, -0.17f, 0.09f, -0.10f, -0.08f,
                                          -0.05f, 0.03f, 0.01f, 0.09f, 0.04f, -0.06f, 0.08f, 0.12f, 0.13f, 0.02f,
                                          0.18f, 0.15f, 0.22f, -0.07f, 0.27f, 0.04f, 0.31f, -0.12f, -0.02f, -0.17f,
                                          0.12f, 0.20f };
    private static final float ROBOT_R = 0.13f;     // the robot vacuum's radius, of the view's size
    // Night sky: where the stars are, from the centre.
    private static final float[] STARS = { 0.24f, -0.25f, 0.31f, 0.03f, -0.29f, -0.22f, 0.12f, 0.27f, -0.05f, -0.34f };

    private final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG);     // soft-cornered shapes (the player's)
    // ▶/⏸ are softened by a round-joined outline, not by CornerPathEffect: that one rounded the corners
    // where the triangle's two halves meet too, and ▶ read as ⏩ (seen in the Skia preview, 17.10.2026).
    private final Paint morph = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);    // plain fills (the scenes')
    private final Paint stroke = new Paint(Paint.ANTI_ALIAS_FLAG);
    // The glows, each its own (UmpTroy.Glow: a gradient built once, not one per frame): the halo behind every
    // glyph, one per bulb (lights, up to four), one per window of the house.
    private final UmpTroy.Glow halo = new UmpTroy.Glow();
    private final UmpTroy.Glow[] bulbGlow = { new UmpTroy.Glow(), new UmpTroy.Glow(), new UmpTroy.Glow(), new UmpTroy.Glow() };
    private final UmpTroy.Glow[] windowGlow = { new UmpTroy.Glow(), new UmpTroy.Glow() };
    private LinearGradient flameFill;        // the flame's fire-to-gold, built again only when the view's size changes
    private float flameX = Float.NaN, flameY0, flameY1;
    private final Paint text = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Path path = new Path();
    private final Path cut = new Path();
    private final Path seg = new Path();
    private final PathMeasure measure = new PathMeasure();
    private final RectF oval = new RectF();
    private final float[] pos = new float[2], tan = new float[2];
    private final Typeface valueFace = Typeface.create("sans-serif-medium", Typeface.NORMAL);
    private final Typeface unitFace = Typeface.create("sans-serif", Typeface.NORMAL);

    private String json = "", kind = "", value = "", unit = "", variant = "";
    private boolean ok = true;
    private int level = -1, count = 1, temp = -1000;
    private float k = 1f, t;                 // k: the one-off animation 0..1; t: seconds on screen
    private float corner = -1f;
    private float[] dustAt;                  // per dust speck: where along the robot's path it is swept, −1 never
    private float dustFor = -1f;
    private final ArrayList<String> rooms = new ArrayList<>();   // vacDone
    private String room = "";                // vacWhere
    private int hour, minute;                // clock
    private float frac, speedX = 1f, speedFrom = 1f;
    private boolean rain = true;
    private Bitmap cover;                    // vinyl: the song's cover, fetched off the UI thread
    private String coverUrl = "";

    UmpGlyph(Context c) {
        super(c);
        setFocusable(false);
        fill.setStyle(Paint.Style.FILL);
        morph.setStyle(Paint.Style.FILL_AND_STROKE);
        morph.setStrokeJoin(Paint.Join.ROUND);
        paint.setStyle(Paint.Style.FILL);
        stroke.setStyle(Paint.Style.STROKE);
        stroke.setStrokeCap(Paint.Cap.ROUND);
        stroke.setStrokeJoin(Paint.Join.ROUND);
        text.setTextAlign(Paint.Align.CENTER);
    }

    /** A new command — or the same one said again — plays from the start. */
    void set(String extra) {
        if (extra.equals(json) && k < 1f) return;   // the very same one is still playing
        json = extra;
        try {
            final JSONObject o = new JSONObject(extra);
            kind = o.optString("k");
            ok = o.optBoolean("ok", true);
            value = o.optString("v");
            unit = o.optString("u");
            level = o.optInt("lvl", -1);
            variant = o.optString("var");
            count = o.optInt("n", 1);
            temp = o.optInt("deg", -1000);
            rooms.clear();
            final JSONArray rs = o.optJSONArray("rooms");
            if (rs != null) for (int i = 0; i < rs.length(); i++) rooms.add(rs.optString(i));
            room = o.optString("room");
            hour = o.optInt("h");
            minute = o.optInt("m");
            frac = (float) o.optDouble("frac", 0);
            rain = o.optBoolean("rain", true);
            speedX = (float) o.optDouble("x", 1);
            speedFrom = (float) o.optDouble("from", 1);
            final String img = o.optString("img");
            if (!img.equals(coverUrl)) { coverUrl = img; cover = null; if (!img.isEmpty()) fetchCover(img); }
        } catch (Throwable e) {
            kind = "";
        }
        k = 0f;
        t = 0f;
        dustFor = -1f;
        invalidate();
    }

    /** The song's cover for the record's label: fetched once per URL, off the UI thread, shrunk to ~256 px. */
    private void fetchCover(final String url) {
        new Thread(new Runnable() {
            @Override public void run() {
                HttpURLConnection conn = null;
                try {
                    conn = (HttpURLConnection) new URL(url).openConnection();
                    conn.setConnectTimeout(3000);
                    conn.setReadTimeout(5000);
                    final InputStream in = conn.getInputStream();
                    final BitmapFactory.Options opt = new BitmapFactory.Options();
                    opt.inSampleSize = 2;
                    final Bitmap b = BitmapFactory.decodeStream(in, null, opt);
                    in.close();
                    if (b == null) return;
                    post(new Runnable() {
                        @Override public void run() {
                            if (url.equals(coverUrl)) { cover = b; invalidate(); }
                        }
                    });
                } catch (Throwable ignored) {
                } finally {
                    if (conn != null) conn.disconnect();
                }
            }
        }, "ump-glyph-cover").start();
    }

    void tick(float dtMs) {
        t += dtMs / 1000f;
        if (k < 1f) k = Math.min(1f, k + dtMs / duration());
        invalidate();
    }

    private boolean player() {
        switch (kind) {
            case "pause": case "play": case "next": case "prev": case "fwd": case "back": case "restart":
            case "skip": case "close": case "vol": case "mute":
                return true;
            default:
                return false;
        }
    }

    /** How long the one-off part takes: a reflex for the player, a little scene for the house. */
    private float duration() {
        switch (kind) {
            case "vacuum": return 1900f;
            case "lights": return 600f + 280f * Math.max(1, Math.min(4, count));
            case "climate": case "air": case "leave": case "guests": case "morning": case "airDone": return 1500f;
            case "night": case "heart": case "music": case "film": return 1150f;
            case "vacDone": return 1700f;
            case "clock": case "thermo": case "umbrella": return 1300f;
            case "vacWhere": case "leak": case "sleep": return 1200f;
            case "remain": case "speed": case "vinyl": case "save": case "plug": case "lock": return 1100f;
            case "bell": case "wave": return 1000f;
            case "vacStuck": case "huh": case "dub": return 900f;
            default: return 760f;
        }
    }

    private int tone() {
        if (!ok) return ERROR;
        switch (kind) {
            case "lights": return "off".equals(variant) ? MUTED : GOLD;
            case "climate": return "heat".equals(variant) ? FIRE : "off".equals(variant) ? MUTED : ICE;
            case "air": return MINT;
            case "night": return NIGHT;
            case "morning": case "film": case "guests": return GOLD;
            case "heart": case "save": return PINK;
            case "vacStuck": case "leak": return ERROR;
            case "plug": return "in".equals(variant) ? OK_GREEN : ERROR;
            case "lock": return "out".equals(variant) ? MINT : GOLD;
            case "vacDone": case "airDone": return MINT;
            case "sleep": return NIGHT;
            case "umbrella": return rain ? SKY : GOLD;
            case "thermo": return temp < 20 ? ICE : temp > 24 ? FIRE : GOLD;
            default: return ACCENT;
        }
    }

    // ---- easing ---------------------------------------------------------------------------------------

    private static float clamp01(float x) { return x < 0f ? 0f : (x > 1f ? 1f : x); }

    private static float out(float x) { x = clamp01(x); return 1f - (1f - x) * (1f - x) * (1f - x); }

    private static float inOut(float x) {
        x = clamp01(x);
        return x < 0.5f ? 4f * x * x * x : 1f - (float) Math.pow(-2f * x + 2f, 3) / 2f;
    }

    private static float backOut(float x) {
        x = clamp01(x);
        final float s = 1.5f;
        x = x - 1f;
        return x * x * ((s + 1f) * x + s) + 1f;
    }

    /** Progress of a piece that starts at `from` (of the whole) and takes `len` of it. */
    private float phase(float from, float len) { return clamp01((k - from) / len); }

    private static float sin(double x) { return (float) Math.sin(x); }

    /** A whole temperature with a real minus sign: «22», «−18». */
    private static String degrees(int v) { return v < 0 ? "−" + (-v) : String.valueOf(v); }

    /** A fixed «random» 0..1 per index: confetti that looks scattered and flies the same way every time. */
    private static float hash01(int i) { return ((i * 2654435761L) >>> 8 & 0xFFFF) / 65536f; }

    private static int withAlpha(int color, float a) {
        final int al = Math.max(0, Math.min(255, Math.round(a * 255f)));
        return (al << 24) | (color & 0x00FFFFFF);
    }

    private static int blend(int a, int b, float t) {
        t = clamp01(t);
        final int r = Math.round(((a >> 16) & 0xFF) * (1 - t) + ((b >> 16) & 0xFF) * t);
        final int g = Math.round(((a >> 8) & 0xFF) * (1 - t) + ((b >> 8) & 0xFF) * t);
        final int bl = Math.round((a & 0xFF) * (1 - t) + (b & 0xFF) * t);
        return 0xFF000000 | (r << 16) | (g << 8) | bl;
    }

    // ---- drawing --------------------------------------------------------------------------------------

    @Override protected void onDraw(Canvas c) {
        final float w = getWidth(), h = getHeight(), s = Math.min(w, h);
        if (s <= 0f || kind.isEmpty()) return;
        final float cx = w / 2f, cy = h / 2f;
        final float H = s * 0.2f;                       // the player glyphs' half-height
        if (corner != H * 0.14f) {                      // soft corners on the player's filled shapes
            corner = H * 0.14f;
            fill.setPathEffect(new CornerPathEffect(corner));
        }
        final int tone = tone();
        final int ink = ok ? INK : MUTED;

        // The halo: swells at once, then breathes — an alarm pulses instead.
        final boolean alarm = "leak".equals(kind) || "vacStuck".equals(kind);
        final float breath = alarm ? 0.12f * (0.5f + 0.5f * sin(t * 5.0f)) : k >= 1f ? 0.05f * sin(t * 2.3f) : 0f;
        final float haloA = (ok ? 0.30f : 0.14f) * out(k * 3f) + breath;
        halo.draw(c, cx, cy, s * 0.5f, tone, haloA);

        // A press: a thin ring running out and fading (the volume has its level ring instead).
        final boolean vol = "vol".equals(kind) || "mute".equals(kind);
        if (ok && player() && !vol) {
            final float rk = phase(0f, 0.75f);
            if (rk < 1f) {
                stroke.setStrokeWidth(s * 0.012f);
                stroke.setColor(withAlpha(ACCENT, 0.5f * (1f - rk)));
                c.drawCircle(cx, cy, s * (0.22f + 0.26f * out(rk)), stroke);
            }
        }

        c.save();
        if (!ok) {                                      // shakes its head: no
            final float d = phase(0.05f, 0.6f);
            final float damp = (1f - d) * (1f - d);
            c.translate(s * 0.07f * sin(d * 34f) * damp, 0f);
        }
        switch (kind) {
            case "pause": playPause(c, cx, cy, H, ink, true); break;
            case "play": playPause(c, cx, cy, H, ink, false); break;
            case "next": skipArrows(c, cx, cy, H, ink, false); break;
            case "prev": skipArrows(c, cx, cy, H, ink, true); break;
            case "fwd": jump(c, cx, cy, s, H, ink, false, false); break;
            case "back": jump(c, cx, cy, s, H, ink, true, false); break;
            case "restart": jump(c, cx, cy, s, H, ink, true, true); break;
            case "skip": hop(c, cx, cy, H, ink); break;
            case "close": stop(c, cx, cy, H, ink); break;
            case "vol": case "mute": speaker(c, cx, cy, s, H, ink); break;
            case "vacDone": vacDone(c, cx, cy, s); break;
            case "vacWhere": vacWhere(c, cx, cy, s); break;
            case "vacStuck": vacStuck(c, cx, cy, s); break;
            case "leak": leak(c, cx, cy, s); break;
            case "airDone": airDone(c, cx, cy, s); break;
            case "bell": bell(c, cx, cy, s); break;
            case "clock": clock(c, cx, cy, s); break;
            case "thermo": thermo(c, cx, cy, s); break;
            case "remain": remain(c, cx, cy, s); break;
            case "umbrella": umbrella(c, cx, cy, s); break;
            case "cc": cc(c, cx, cy, s); break;
            case "dub": dub(c, cx, cy, s); break;
            case "speed": speedometer(c, cx, cy, s); break;
            case "sleep": sleep(c, cx, cy, s); break;
            case "vinyl": vinyl(c, cx, cy, s); break;
            case "save": save(c, cx, cy, s); break;
            case "huh": huh(c, cx, cy, s); break;
            case "wave": wave(c, cx, cy, s); break;
            case "plug": plug(c, cx, cy, s); break;
            case "lock": lock(c, cx, cy, s); break;
            case "vacuum": vacuum(c, cx, cy, s); break;
            case "lights": lights(c, cx, cy, s); break;
            case "climate": climate(c, cx, cy, s); break;
            case "air": air(c, cx, cy, s); break;
            case "leave": house(c, cx, cy, s, false); break;
            case "guests": house(c, cx, cy, s, true); break;
            case "music": music(c, cx, cy, s); break;
            case "film": film(c, cx, cy, s); break;
            case "night": night(c, cx, cy, s); break;
            case "morning": morning(c, cx, cy, s); break;
            case "heart": heart(c, cx, cy, s); break;
            default: break;
        }
        c.restore();
    }

    // ---- the player -----------------------------------------------------------------------------------

    /** ▶ folds into ⏸ (pause) or ⏸ into ▶ (play), with a little pop as it turns. */
    private void playPause(Canvas c, float cx, float cy, float H, int ink, boolean toPause) {
        final float p = inOut(phase(0.06f, 0.55f));
        final float m = toPause ? p : 1f - p;           // 0 = ▶, 1 = ⏸
        final float pop = 1f + 0.14f * sin(Math.PI * phase(0f, 0.62f));
        c.save();
        c.scale(pop, pop, cx, cy);
        morph.setColor(withAlpha(ink, out(k * 4f)));
        morph.setStrokeWidth(H * 0.16f);
        // Both halves in ONE path, drawn once: while the glyph fades in, two overlapping draws showed the
        // seam as a lighter stripe.
        path.reset();
        quad(PLAY_L, PAUSE_L, m, cx, cy, H * 0.95f);
        quad(PLAY_R, PAUSE_R, m, cx, cy, H * 0.95f);
        c.drawPath(path, morph);
        c.restore();
    }

    /** Adds one half of ▶ / one bar of ⏸ (m of the way) to `path`. */
    private void quad(float[] a, float[] b, float m, float cx, float cy, float H) {
        for (int i = 0; i < 4; i++) {
            final float x = cx + H * (a[2 * i] + (b[2 * i] - a[2 * i]) * m);
            final float y = cy + H * (a[2 * i + 1] + (b[2 * i + 1] - a[2 * i + 1]) * m);
            if (i == 0) path.moveTo(x, y);
            else path.lineTo(x, y);
        }
        path.close();
    }

    /** ▶▶| — two triangles slide in one after the other, then the bar drops into place; |◀◀ mirrored. */
    private void skipArrows(Canvas c, float cx, float cy, float H, int ink, boolean back) {
        c.save();
        if (back) c.scale(-1f, 1f, cx, cy);
        final float a1 = backOut(phase(0.02f, 0.42f)), a2 = backOut(phase(0.14f, 0.42f));
        final float a3 = backOut(phase(0.32f, 0.4f));
        triangle(c, cx + H * (-0.85f - 0.55f * (1f - a1)), cy, H, ink, clamp01(a1));
        triangle(c, cx + H * (-0.2f - 0.55f * (1f - a2)), cy, H, ink, clamp01(a2));
        fill.setColor(withAlpha(ink, clamp01(a3)));
        final float bh = 0.62f * H * Math.max(0f, a3);
        path.reset();
        path.addRect(cx + 0.5f * H, cy - bh, cx + 0.72f * H, cy + bh, Path.Direction.CW);
        c.drawPath(path, fill);
        c.restore();
    }

    private void triangle(Canvas c, float left, float cy, float H, int ink, float alpha) {
        fill.setColor(withAlpha(ink, alpha));
        path.reset();
        path.moveTo(left, cy - 0.62f * H);
        path.lineTo(left + 0.65f * H, cy);
        path.lineTo(left, cy + 0.62f * H);
        path.close();
        c.drawPath(path, fill);
    }

    /**
     * A jump: the circular arrow is drawn on (clockwise forward, counter-clockwise back) and settles with a
     * turn; the amount comes up inside it. From the start: the counter-clockwise arrow round |◀.
     */
    private void jump(Canvas c, float cx, float cy, float s, float H, int ink, boolean ccw, boolean toStart) {
        final float R = s * 0.28f;
        final float p = out(phase(0.04f, 0.6f));
        final float sweep = 300f * p;
        c.save();
        if (ccw) c.scale(-1f, 1f, cx, cy);
        c.rotate(-55f * (1f - p), cx, cy);
        stroke.setStrokeWidth(s * 0.045f);
        stroke.setColor(ink);
        oval.set(cx - R, cy - R, cx + R, cy + R);
        if (sweep > 1f) {
            c.drawArc(oval, -60f, sweep, false, stroke);
            final double th = Math.toRadians(-60f + sweep);   // the moving end, an arrowhead on it
            final float ex = cx + (float) Math.cos(th) * R, ey = cy + (float) Math.sin(th) * R;
            final double fwd = Math.atan2(Math.cos(th), -Math.sin(th));
            final float wing = s * 0.085f;
            for (int sg = -1; sg <= 1; sg += 2) {
                final double wa = fwd + Math.PI + sg * Math.toRadians(42);
                c.drawLine(ex, ey, ex + (float) Math.cos(wa) * wing, ey + (float) Math.sin(wa) * wing, stroke);
            }
        }
        c.restore();

        final float ta = phase(0.22f, 0.4f);
        if (ta <= 0f) return;
        final float sc = 0.7f + 0.3f * backOut(ta);
        c.save();
        c.scale(sc, sc, cx, cy);
        if (toStart) {                                  // |◀ inside
            fill.setColor(withAlpha(ink, ta));
            final float u = R * 0.55f;
            path.reset();
            path.moveTo(cx - 0.3f * u, cy);
            path.lineTo(cx + 0.55f * u, cy - 0.55f * u);
            path.lineTo(cx + 0.55f * u, cy + 0.55f * u);
            path.close();
            path.addRect(cx - 0.62f * u, cy - 0.55f * u, cx - 0.42f * u, cy + 0.55f * u, Path.Direction.CW);
            c.drawPath(path, fill);
        } else {                                        // «30» over «сек», as large as the ring allows: a TV
            final float vs = s * (value.length() <= 2 ? 0.2f : value.length() == 3 ? 0.17f : 0.15f);
            final float us = s * 0.095f;
            // The block (the value's cap height, then the unit) centred on the ring's centre.
            final float base = unit.isEmpty() ? cy + vs * 0.35f : cy + 0.35f * vs - 0.575f * us;
            text.setTypeface(valueFace);
            text.setTextSize(vs);
            text.setColor(withAlpha(ink, ta));
            c.drawText(value, cx, base, text);
            if (!unit.isEmpty()) {
                text.setTypeface(unitFace);
                text.setTextSize(us);
                text.setColor(withAlpha(MUTED, ta));
                c.drawText(unit, cx, base + us * 1.15f, text);
            }
        }
        c.restore();
    }

    /** Skip: an arrow hops over the stretch being skipped, drawn on from left to right. */
    private void hop(Canvas c, float cx, float cy, float H, int ink) {
        final float p = out(phase(0.05f, 0.6f));
        stroke.setStrokeWidth(H * 0.19f);
        stroke.setColor(withAlpha(ink, 0.35f * out(k * 3f)));     // what is skipped
        c.drawLine(cx - 0.45f * H, cy + 0.66f * H, cx + 0.42f * H, cy + 0.66f * H, stroke);
        path.reset();
        path.moveTo(cx - 0.86f * H, cy + 0.36f * H);
        path.quadTo(cx, cy - 1.45f * H, cx + 0.82f * H, cy + 0.36f * H);
        measure.setPath(path, false);
        final float len = measure.getLength() * p;
        if (len < 1f) return;
        seg.reset();
        measure.getSegment(0f, len, seg, true);
        stroke.setColor(ink);
        c.drawPath(seg, stroke);
        measure.getPosTan(len, pos, tan);
        final double dir = Math.atan2(tan[1], tan[0]);
        final float wing = H * 0.45f;
        for (int sg = -1; sg <= 1; sg += 2) {
            final double wa = dir + Math.PI + sg * Math.toRadians(40);
            c.drawLine(pos[0], pos[1], pos[0] + (float) Math.cos(wa) * wing, pos[1] + (float) Math.sin(wa) * wing, stroke);
        }
    }

    /** Close: the stop square pops in. */
    private void stop(Canvas c, float cx, float cy, float H, int ink) {
        final float sc = 0.3f + 0.7f * backOut(phase(0f, 0.5f));
        final float half = 0.6f * H * sc;
        fill.setColor(withAlpha(ink, out(k * 4f)));
        path.reset();
        path.addRect(cx - half, cy - half, cx + half, cy + half, Path.Direction.CW);
        c.drawPath(path, fill);
    }

    /**
     * The TV's volume: the speaker, its arcs lighting up to the level one after another, and the level as
     * a ring drawn round it. Muted: the arcs stay out and a cross is drawn over them.
     */
    private void speaker(Canvas c, float cx, float cy, float s, float H, int ink) {
        final boolean mute = "mute".equals(kind);
        final float ox = cx - 0.02f * H;
        fill.setColor(withAlpha(ink, out(k * 4f) * (mute ? 0.8f : 1f)));
        path.reset();
        path.moveTo(ox - 0.9f * H, cy - 0.3f * H);
        path.lineTo(ox - 0.55f * H, cy - 0.3f * H);
        path.lineTo(ox - 0.15f * H, cy - 0.72f * H);
        path.lineTo(ox - 0.15f * H, cy + 0.72f * H);
        path.lineTo(ox - 0.55f * H, cy + 0.3f * H);
        path.lineTo(ox - 0.9f * H, cy + 0.3f * H);
        path.close();
        c.drawPath(path, fill);

        stroke.setStrokeWidth(H * 0.13f);
        if (mute) {
            final float a = out(phase(0.15f, 0.3f)), b = out(phase(0.3f, 0.3f));
            stroke.setColor(ink);
            final float x0 = ox + 0.2f * H, x1 = ox + 0.82f * H, y0 = cy - 0.38f * H, y1 = cy + 0.38f * H;
            if (a > 0f) c.drawLine(x0, y0, x0 + (x1 - x0) * a, y0 + (y1 - y0) * a, stroke);
            if (b > 0f) c.drawLine(x1, y0, x1 - (x1 - x0) * b, y0 + (y1 - y0) * b, stroke);
            return;
        }
        final int lvl = Math.max(0, Math.min(100, level));
        final int lit = lvl == 0 ? 0 : lvl <= 33 ? 1 : lvl <= 66 ? 2 : 3;
        for (int i = 0; i < 3; i++) {
            final float appear = out(phase(0.12f + 0.11f * i, 0.3f));
            if (appear <= 0f) continue;
            final float r = (0.38f + 0.28f * i) * H;
            stroke.setColor(withAlpha(ink, (i < lit ? 1f : 0.2f) * appear));
            oval.set(ox - 0.15f * H - r, cy - r, ox - 0.15f * H + r, cy + r);
            c.drawArc(oval, -45f, 90f, false, stroke);
        }
        if (level >= 0) {                               // the level, as a ring round it all
            final float R = s * 0.43f;
            oval.set(cx - R, cy - R, cx + R, cy + R);
            stroke.setStrokeWidth(s * 0.022f);
            stroke.setColor(withAlpha(INK, 0.12f * out(k * 3f)));
            c.drawArc(oval, 0f, 360f, false, stroke);
            final float sweep = 360f * lvl / 100f * out(phase(0.05f, 0.7f));
            if (sweep > 0.5f) {
                stroke.setColor(ACCENT);
                c.drawArc(oval, -90f, sweep, false, stroke);
            }
        }
    }

    // ---- the house ------------------------------------------------------------------------------------

    /**
     * The robot vacuum, from above: drives along an S through the dust, leaving a clean stripe, each speck
     * it sweeps flashing into a sparkle; the side brush keeps spinning. «dock»: it rolls home to its base,
     * whose bolt then pulses.
     */
    private void vacuum(Canvas c, float cx, float cy, float s) {
        final boolean dock = "dock".equals(variant);
        path.reset();
        if (dock) {
            path.moveTo(cx - 0.33f * s, cy + 0.06f * s);
            path.cubicTo(cx - 0.15f * s, cy + 0.12f * s, cx - 0.02f * s, cy - 0.02f * s, cx + 0.14f * s, cy);
        } else {
            path.moveTo(cx - 0.36f * s, cy + 0.06f * s);
            path.cubicTo(cx - 0.12f * s, cy - 0.22f * s, cx + 0.10f * s, cy + 0.24f * s, cx + 0.36f * s, cy - 0.02f * s);
        }
        measure.setPath(path, false);
        final float len = measure.getLength();
        final float p = inOut(phase(0.06f, 0.78f));
        final float at = len * p;
        if (dustFor != s) sweepPlan(cx, cy, s, len);

        if (dock) {                                     // its base, at the end of the way
            final float bx = cx + 0.29f * s;
            paint.setColor(withAlpha(INK, 0.18f));
            c.drawRoundRect(bx, cy - 0.19f * s, bx + 0.12f * s, cy + 0.19f * s, 0.04f * s, 0.04f * s, paint);
            final float glow = p >= 1f ? 0.55f + 0.45f * sin(t * 4.0) : 0.35f;
            paint.setColor(withAlpha(ACCENT, glow));
            cut.reset();                                // ⚡ (in `cut`: `path` is the robot's way)
            final float x = bx + 0.06f * s;
            cut.moveTo(x + 0.016f * s, cy - 0.09f * s);
            cut.lineTo(x - 0.032f * s, cy + 0.01f * s);
            cut.lineTo(x + 0.003f * s, cy + 0.01f * s);
            cut.lineTo(x - 0.016f * s, cy + 0.09f * s);
            cut.lineTo(x + 0.032f * s, cy - 0.01f * s);
            cut.lineTo(x - 0.003f * s, cy - 0.01f * s);
            cut.close();
            c.drawPath(cut, paint);
        }
        if (at > 1f) {                                  // the clean stripe it leaves
            seg.reset();
            measure.getSegment(0f, at, seg, true);
            stroke.setStrokeWidth(1.7f * ROBOT_R * s);
            stroke.setColor(withAlpha(INK, 0.08f));
            c.drawPath(seg, stroke);
        }
        if (!dock) {
            for (int i = 0; i < DUST.length / 2; i++) {
                final float x = cx + DUST[2 * i] * s, y = cy + DUST[2 * i + 1] * s;
                final float swept = dustAt[i];
                if (swept < 0f || p < swept) {
                    paint.setColor(withAlpha(INK, 0.45f * out(k * 4f)));
                    c.drawCircle(x, y, 0.016f * s, paint);
                } else {
                    final float sp = (p - swept) / 0.22f;   // a sparkle where it was
                    if (sp < 1f) sparkle(c, x, y, 0.055f * s * sin(Math.PI * sp), withAlpha(GOLD, 1f - 0.4f * sp));
                }
            }
        }
        measure.getPosTan(at, pos, tan);
        robot(c, pos[0], pos[1], (float) Math.toDegrees(Math.atan2(tan[1], tan[0])), s);
    }

    /** Where along the way (0..1) the robot sweeps each speck: the closest point of a sampled path. */
    private void sweepPlan(float cx, float cy, float s, float len) {
        dustFor = s;
        final int n = DUST.length / 2;
        dustAt = new float[n];
        for (int i = 0; i < n; i++) {
            final float x = cx + DUST[2 * i] * s, y = cy + DUST[2 * i + 1] * s;
            float best = Float.MAX_VALUE, bestAt = -1f;
            for (int j = 0; j <= 64; j++) {
                measure.getPosTan(len * j / 64f, pos, null);
                final float d = (float) Math.hypot(pos[0] - x, pos[1] - y);
                if (d < best) { best = d; bestAt = j / 64f; }
            }
            dustAt[i] = best < 0.85f * ROBOT_R * s ? bestAt : -1f;
        }
    }

    /**
     * The robot from above, facing +x: a white disc whose front third is the bumper (a shade darker, a seam
     * across), a pale lidar cap with a scan line sweeping round it, two side brushes spinning under the
     * front edge. (A dark cap in the middle made it an eyeball — the Skia preview, 17.10.2026.)
     */
    private void robot(Canvas c, float x, float y, float headingDeg, float s) {
        final float r = ROBOT_R * s;
        c.save();
        c.translate(x, y);
        c.rotate(headingDeg);
        paint.setColor(withAlpha(0xFF000000, 0.35f));   // its shadow
        c.drawCircle(r * 0.06f, r * 0.1f, r * 1.03f, paint);
        stroke.setStrokeWidth(0.011f * s);               // the side brushes, under the front edge
        stroke.setColor(MUTED);
        for (int side = -1; side <= 1; side += 2) {
            final float bx = r * 0.62f, by = side * r * 0.7f;
            for (int i = 0; i < 3; i++) {
                final double a = Math.toRadians(side * t * 900f + i * 120f);
                c.drawLine(bx, by, bx + (float) Math.cos(a) * 0.5f * r, by + (float) Math.sin(a) * 0.5f * r, stroke);
            }
        }
        paint.setColor(INK);
        c.drawCircle(0f, 0f, r, paint);
        c.save();                                        // the bumper: the front third, a shade darker
        c.clipRect(r * 0.38f, -r, r, r);
        paint.setColor(0xFFDAD6CC);
        c.drawCircle(0f, 0f, r, paint);
        c.restore();
        stroke.setStrokeWidth(0.008f * s);
        stroke.setColor(withAlpha(DARK, 0.35f));
        final float seam = (float) Math.sqrt(r * r - (r * 0.38f) * (r * 0.38f));
        c.drawLine(r * 0.38f, -seam, r * 0.38f, seam, stroke);
        c.drawCircle(0f, 0f, r * 0.985f, stroke);
        paint.setColor(0xFFE6E2D9);                      // the lidar cap
        c.drawCircle(-r * 0.12f, 0f, r * 0.3f, paint);
        c.drawCircle(-r * 0.12f, 0f, r * 0.3f, stroke);
        final double la = Math.toRadians(t * 540f);      // its scan, sweeping round
        stroke.setStrokeWidth(0.012f * s);
        stroke.setColor(ACCENT);
        c.drawLine(-r * 0.12f, 0f, -r * 0.12f + (float) Math.cos(la) * r * 0.24f, (float) Math.sin(la) * r * 0.24f, stroke);
        c.restore();
    }

    /** A four-pointed sparkle. */
    private void sparkle(Canvas c, float x, float y, float r, int color) {
        if (r <= 0.3f) return;
        paint.setColor(color);
        path.reset();
        for (int i = 0; i < 8; i++) {
            final double a = Math.toRadians(-90 + i * 45);
            final float rr = (i % 2 == 0) ? r : r * 0.3f;
            final float px = x + (float) Math.cos(a) * rr, py = y + (float) Math.sin(a) * rr;
            if (i == 0) path.moveTo(px, py);
            else path.lineTo(px, py);
        }
        path.close();
        c.drawPath(path, paint);
    }

    /** Bulbs, one per room (up to four), lighting up — or going out — one after another. */
    private void lights(Canvas c, float cx, float cy, float s) {
        final int n = Math.max(1, Math.min(4, count));
        final boolean on = !"off".equals(variant);
        final float r = s * (n == 1 ? 0.13f : n == 2 ? 0.095f : n == 3 ? 0.075f : 0.062f);
        final float gap = n == 1 ? 0f : Math.min(r * 3.1f, 0.8f * s / (n - 1));
        for (int i = 0; i < n; i++) {
            final float x = cx + (i - (n - 1) / 2f) * gap;
            final float e = out(phase(0.06f + 0.6f * i / n, 0.4f));
            bulb(c, bulbGlow[i], x, cy - r * 0.35f, r, on ? e : 1f - e, on && e >= 1f);
        }
    }

    /** UmpTroy.Bulb's drawing, at any size: the glass warms to gold, a glow swells, rays spring out. */
    private void bulb(Canvas c, UmpTroy.Glow glow, float cx, float cy, float r, float lvl, boolean settled) {
        if (lvl > 0.01f) {
            final float breath = settled ? 0.06f * sin(t * 2.4f + cx) : 0f;
            glow.draw(c, cx, cy, r * 2.1f, GOLD, 0.55f * lvl + breath);
            stroke.setColor(withAlpha(GOLD, lvl));
            stroke.setStrokeWidth(r * 0.13f);
            for (int i = 0; i < 8; i++) {
                final float ri = clamp01(lvl * 1.6f - i * 0.075f);
                if (ri <= 0f) continue;
                final double a = Math.toRadians(-90 + i * 45);
                final float r0 = r * 1.35f, r1 = r0 + r * 0.55f * backOut(ri);
                c.drawLine(cx + (float) Math.cos(a) * r0, cy + (float) Math.sin(a) * r0,
                           cx + (float) Math.cos(a) * r1, cy + (float) Math.sin(a) * r1, stroke);
            }
        }
        paint.setColor(blend(GLASS_OFF, GLASS_ON, lvl));
        c.drawCircle(cx, cy, r, paint);
        final float nw = r * 0.95f, ny = cy + r * 0.78f;
        paint.setColor(blend(GLASS_OFF, 0xFFE8B84A, lvl * 0.7f));
        c.drawRect(cx - nw / 2f, ny - r * 0.1f, cx + nw / 2f, ny + r * 0.32f, paint);
        paint.setColor(0xFF8D877F);
        for (int i = 0; i < 3; i++) {
            final float y = ny + r * 0.42f + i * r * 0.2f;
            c.drawRoundRect(cx - nw * 0.48f, y, cx + nw * 0.48f, y + r * 0.13f, r * 0.06f, r * 0.06f, paint);
        }
        paint.setColor(withAlpha(0xFFFFFFFF, 0.28f + 0.2f * lvl));
        c.drawCircle(cx - r * 0.38f, cy - r * 0.38f, r * 0.17f, paint);
    }

    /** The air conditioner and the heating: a thermostat when a temperature was set, else a mood. */
    private void climate(Canvas c, float cx, float cy, float s) {
        if (temp > -100) { thermostat(c, cx, cy, s); return; }
        switch (variant) {
            case "cool": snowflake(c, cx, cy, s); break;
            case "heat": flame(c, cx, cy, s); break;
            case "off": fan(c, cx, cy, s, false); break;
            default: fan(c, cx, cy, s, true); break;
        }
    }

    /** Snow falls past while a snowflake is drawn arm by arm, turning slowly. */
    private void snowflake(Canvas c, float cx, float cy, float s) {
        for (int i = 0; i < 7; i++) {
            final float f = (t * 0.32f + i * 0.143f) % 1f;
            final float x = cx + s * (-0.36f + i * 0.12f) + 0.02f * s * sin(t * 2f + i);
            final float y = cy - 0.42f * s + f * 0.84f * s;
            paint.setColor(withAlpha(SNOW, sin(Math.PI * f) * out(k * 2f) * 0.65f));
            c.drawCircle(x, y, 0.012f * s, paint);
        }
        final float R = 0.3f * s;
        c.save();
        c.rotate(t * 14f, cx, cy);
        stroke.setStrokeWidth(0.034f * s);
        stroke.setColor(SNOW);
        for (int i = 0; i < 6; i++) {
            final float g = out(phase(0.04f + i * 0.06f, 0.45f));
            if (g <= 0f) continue;
            final double a = Math.toRadians(-90 + i * 60);
            final float ux = (float) Math.cos(a), uy = (float) Math.sin(a);
            c.drawLine(cx, cy, cx + ux * R * g, cy + uy * R * g, stroke);
            final float b = clamp01((g - 0.58f) / 0.42f);   // the twigs, once the arm has passed them
            if (b <= 0f) continue;
            final float bx = cx + ux * R * 0.58f, by = cy + uy * R * 0.58f;
            for (int sg = -1; sg <= 1; sg += 2) {
                final double ba = a + sg * Math.toRadians(42);
                c.drawLine(bx, by, bx + (float) Math.cos(ba) * R * 0.3f * b, by + (float) Math.sin(ba) * R * 0.3f * b, stroke);
            }
        }
        c.restore();
    }

    /** A flame that grows in and keeps flickering: the heating's on. */
    private void flame(Canvas c, float cx, float cy, float s) {
        final float g = backOut(phase(0f, 0.5f));
        final float sway = 0.035f * sin(t * 9.0) + 0.018f * sin(t * 17.3);
        final float tall = 1f + 0.06f * sin(t * 11.0);
        final float baseY = cy + 0.27f * s;
        c.save();
        c.scale(g, g * tall, cx, baseY);
        flamePath(cx, baseY, s, 1f, sway);
        final float topY = cy - 0.32f * s;
        if (cx != flameX || baseY != flameY0 || topY != flameY1) {
            flameX = cx;
            flameY0 = baseY;
            flameY1 = topY;
            flameFill = new LinearGradient(cx, baseY, cx, topY, FIRE, GOLD, Shader.TileMode.CLAMP);
        }
        paint.setShader(flameFill);
        c.drawPath(path, paint);
        paint.setShader(null);
        flamePath(cx, baseY, s, 0.52f, sway * 1.5f);
        paint.setColor(0xFFFFF1C2);
        c.drawPath(path, paint);
        c.restore();
    }

    private void flamePath(float cx, float baseY, float s, float size, float sway) {
        final float h = 0.58f * s * size, w = 0.22f * s * size;
        final float tx = cx + sway * s, ty = baseY - h;
        path.reset();
        path.moveTo(cx, baseY);
        path.cubicTo(cx - w, baseY - 0.02f * s * size, tx - w * 0.55f, ty + h * 0.38f, tx, ty);
        path.cubicTo(tx + w * 0.55f, ty + h * 0.38f, cx + w, baseY - 0.02f * s * size, cx, baseY);
        path.close();
    }

    /** The air conditioner's fan: spinning up (on) or running down to a stop and dimming (off). */
    private void fan(Canvas c, float cx, float cy, float s, boolean on) {
        final float ang;
        if (on) ang = t < 1f ? 360f * t * t : 360f + 720f * (t - 1f);
        else { final float tt = Math.min(t, 1.2f); ang = 720f * tt - 300f * tt * tt; }
        final float dim = on ? 1f : 1f - 0.5f * out(phase(0.35f, 0.6f));
        stroke.setStrokeWidth(0.02f * s);
        stroke.setColor(withAlpha(INK, 0.25f * dim));
        c.drawCircle(cx, cy, 0.37f * s, stroke);
        c.save();
        c.rotate(ang, cx, cy);
        paint.setColor(withAlpha(INK, dim * out(k * 4f)));
        for (int i = 0; i < 3; i++) {
            c.save();
            c.rotate(i * 120f, cx, cy);
            path.reset();
            path.moveTo(cx + 0.04f * s, cy);
            path.cubicTo(cx + 0.12f * s, cy - 0.14f * s, cx + 0.31f * s, cy - 0.13f * s, cx + 0.31f * s, cy - 0.02f * s);
            path.cubicTo(cx + 0.31f * s, cy + 0.06f * s, cx + 0.16f * s, cy + 0.07f * s, cx + 0.04f * s, cy);
            path.close();
            c.drawPath(path, paint);
            c.restore();
        }
        c.restore();
        paint.setColor(CARD);
        c.drawCircle(cx, cy, 0.06f * s, paint);
        stroke.setColor(withAlpha(INK, dim));
        stroke.setStrokeWidth(0.016f * s);
        c.drawCircle(cx, cy, 0.06f * s, stroke);
    }

    /** A temperature set: the dial fills to it while the number counts up to it. */
    private void thermostat(Canvas c, float cx, float cy, float s) {
        final int lo = 16, hi = 30;
        final float e = out(phase(0.05f, 0.7f));
        final float frac = clamp01((temp - lo) / (float) (hi - lo));
        final float R = 0.34f * s;
        oval.set(cx - R, cy - R, cx + R, cy + R);
        stroke.setStrokeWidth(0.045f * s);
        stroke.setColor(withAlpha(INK, 0.14f));
        c.drawArc(oval, 135f, 270f, false, stroke);
        final float sweep = 270f * frac * e;
        if (sweep > 0.5f) {
            stroke.setColor("heat".equals(variant) ? FIRE : "off".equals(variant) ? MUTED : ICE);
            c.drawArc(oval, 135f, sweep, false, stroke);
            final double a = Math.toRadians(135f + sweep);
            paint.setColor(INK);
            c.drawCircle(cx + (float) Math.cos(a) * R, cy + (float) Math.sin(a) * R, 0.035f * s, paint);
        }
        final int shown = Math.round(Math.min(lo, temp) + (temp - Math.min(lo, temp)) * e);
        text.setTypeface(valueFace);
        text.setTextSize(0.26f * s);
        text.setColor(withAlpha(INK, out(k * 3f)));
        c.drawText(shown + "°", cx + 0.03f * s, cy + 0.09f * s, text);
    }

    /**
     * Breezers / airing: three wind lines blow in and curl; then the air keeps flowing along them. Off: they
     * are there and die down to grey — gone altogether, the card stood empty under its line.
     */
    private void air(Canvas c, float cx, float cy, float s) {
        final boolean on = !"off".equals(variant);
        stroke.setStrokeWidth(0.034f * s);
        for (int i = 0; i < 3; i++) {
            final float y = cy + (i - 1) * 0.14f * s;
            final float x0 = cx - 0.36f * s + (i == 1 ? 0.06f * s : 0f);
            final float len = (i == 1 ? 0.52f : 0.46f) * s;
            path.reset();
            path.moveTo(x0, y);
            path.cubicTo(x0 + len * 0.35f, y - 0.05f * s, x0 + len * 0.65f, y + 0.05f * s, x0 + len, y);
            final float r = 0.05f * s, ex = x0 + len;
            oval.set(ex - r, y - 2f * r, ex + r, y);
            path.arcTo(oval, 90f, -270f, false);         // the curl: right, up and back
            measure.setPath(path, false);
            final float L = measure.getLength();
            final float g = out(phase(0.05f + i * 0.12f, 0.55f));
            final float a1 = on ? L * g : L;
            if (a1 > 1f) {
                seg.reset();
                measure.getSegment(0f, a1, seg, true);
                final float calm = on ? 0f : out(phase(0.15f + i * 0.1f, 0.6f));
                stroke.setColor(withAlpha(blend(INK, MUTED, calm), (0.9f - 0.55f * calm) * out(k * 4f)));
                c.drawPath(seg, stroke);
            }
            if (on && g >= 1f) {                         // a breath of air running along it
                final float f = (t * 0.55f + i * 0.33f) % 1.3f;
                final float d0 = Math.max(0f, L * (f - 0.25f)), d1 = Math.min(L, L * f);
                if (d1 - d0 > 1f) {
                    seg.reset();
                    measure.getSegment(d0, d1, seg, true);
                    stroke.setColor(MINT);
                    c.drawPath(seg, stroke);
                }
            }
        }
    }

    /**
     * The house. Leaving: its windows go dark one by one, the door shuts, a tick — all done. Guests: the
     * windows light up and confetti flies off the roof.
     */
    private void house(Canvas c, float cx, float cy, float s, boolean guests) {
        final float w = 0.46f * s, hgt = 0.3f * s;
        final float x0 = cx - w / 2f, x1 = cx + w / 2f, y0 = cy - 0.03f * s, y1 = y0 + hgt;
        final float roofTop = y0 - 0.25f * s;
        // the windows' light, before the walls so it spills round them
        for (int i = 0; i < 2; i++) {
            final float lit = guests ? out(phase(0.08f + i * 0.14f, 0.3f)) : 1f - out(phase(0.18f + i * 0.18f, 0.3f));
            final float wx = cx + (i == 0 ? -0.125f : 0.125f) * s, wy = y0 + 0.11f * s, half = 0.05f * s;
            if (lit > 0.01f) windowGlow[i].draw(c, wx, wy, 0.14f * s, GOLD, 0.45f * lit);
            paint.setColor(blend(DARK, GOLD, lit));
            c.drawRect(wx - half, wy - half, wx + half, wy + half, paint);
        }
        stroke.setStrokeWidth(0.026f * s);
        stroke.setColor(INK);
        path.reset();
        path.moveTo(x0 - 0.05f * s, y0 + 0.01f * s);
        path.lineTo(cx, roofTop);
        path.lineTo(x1 + 0.05f * s, y0 + 0.01f * s);
        c.drawPath(path, stroke);
        c.drawRect(x0, y0, x1, y1, stroke);
        for (int i = 0; i < 2; i++) {                    // window frames
            final float wx = cx + (i == 0 ? -0.125f : 0.125f) * s, wy = y0 + 0.11f * s, half = 0.05f * s;
            stroke.setStrokeWidth(0.012f * s);
            c.drawRect(wx - half, wy - half, wx + half, wy + half, stroke);
        }
        final float shut = guests ? 1f : out(phase(0.62f, 0.2f));   // the door
        paint.setColor(blend(DARK, INK, guests ? 0.25f : 0.85f * shut));
        c.drawRect(cx - 0.042f * s, y1 - 0.15f * s, cx + 0.042f * s, y1, paint);
        stroke.setStrokeWidth(0.014f * s);
        stroke.setColor(INK);
        c.drawRect(cx - 0.042f * s, y1 - 0.15f * s, cx + 0.042f * s, y1, stroke);
        if (!guests) {                                   // all done: a tick
            final float tk = out(phase(0.78f, 0.22f));
            if (tk > 0f) {
                stroke.setStrokeWidth(0.03f * s);
                stroke.setColor(ACCENT);
                final float ax = cx + 0.3f * s, ay = y1 - 0.02f * s;
                final float p1 = clamp01(tk * 2f), p2 = clamp01(tk * 2f - 1f);
                c.drawLine(ax - 0.06f * s, ay - 0.04f * s, ax - 0.06f * s + 0.04f * s * p1, ay - 0.04f * s + 0.04f * s * p1, stroke);
                if (p2 > 0f) c.drawLine(ax - 0.02f * s, ay, ax - 0.02f * s + 0.08f * s * p2, ay - 0.09f * s * p2, stroke);
            }
            return;
        }
        for (int i = 0; i < 18; i++) {                   // confetti off the roof
            final float tau = t - 0.45f - (i % 3) * 0.05f;
            if (tau < 0f || tau > 1.7f) continue;
            final double ang = Math.toRadians(-165 + 150 * hash01(i));
            final float v = s * (0.55f + 0.5f * hash01(i + 31));
            final float x = cx + (float) Math.cos(ang) * v * tau;
            final float y = roofTop + (float) Math.sin(ang) * v * tau + 0.5f * 1.5f * s * tau * tau;
            final float a = tau < 1.2f ? 1f : 1f - (tau - 1.2f) / 0.5f;
            c.save();
            c.rotate(tau * 500f * (hash01(i + 7) - 0.5f), x, y);
            paint.setColor(withAlpha(CONFETTI[i % CONFETTI.length], a));
            if (i % 2 == 0) c.drawRect(x - 0.018f * s, y - 0.009f * s, x + 0.018f * s, y + 0.009f * s, paint);
            else c.drawCircle(x, y, 0.011f * s, paint);
            c.restore();
        }
    }

    /** Music: equalizer bars start dancing, notes float up and away. */
    private void music(Canvas c, float cx, float cy, float s) {
        final float amp = out(phase(0f, 0.6f));
        final float bw = 0.055f * s, gap = 0.03f * s, base = cy + 0.2f * s;
        final float[] speed = { 7.3f, 9.1f, 6.1f, 8.4f, 10.2f };
        final float left = cx - 0.07f * s - 2.5f * bw - 2f * gap;
        paint.setColor(INK);
        for (int i = 0; i < 5; i++) {
            final float h = s * (0.05f + amp * (0.1f + 0.17f * Math.abs(sin(t * speed[i] * 0.5f + i * 1.3f))));
            final float x = left + i * (bw + gap);
            c.drawRoundRect(x, base - h, x + bw, base, bw / 2f, bw / 2f, paint);
        }
        for (int j = 0; j < 2; j++) {
            final float f = (t * 0.5f + j * 0.5f) % 1f;
            final float nx = cx + 0.26f * s + 0.03f * s * sin(t * 3f + j);
            final float ny = cy + 0.14f * s - 0.32f * s * f;
            note(c, nx, ny, 0.1f * s, withAlpha(ACCENT, sin(Math.PI * f) * amp));
        }
    }

    private void note(Canvas c, float x, float y, float h, int color) {
        paint.setColor(color);
        c.save();
        c.rotate(-20f, x, y);
        c.drawOval(x - h * 0.3f, y - h * 0.21f, x + h * 0.3f, y + h * 0.21f, paint);
        c.restore();
        stroke.setColor(color);
        stroke.setStrokeWidth(h * 0.13f);
        final float sx = x + h * 0.25f;
        c.drawLine(sx, y - h * 0.06f, sx, y - h, stroke);
        path.reset();
        path.moveTo(sx, y - h);
        path.quadTo(sx + h * 0.45f, y - h * 0.75f, sx + h * 0.3f, y - h * 0.42f);
        c.drawPath(path, stroke);
    }

    /** A film: the clapperboard snaps shut — clap! — and shakes a little. */
    private void film(Canvas c, float cx, float cy, float s) {
        final float L = cx - 0.27f * s, R = cx + 0.27f * s, top = cy - 0.03f * s, bottom = cy + 0.25f * s;
        final float close = phase(0.22f, 0.28f);
        float ang = -32f * (1f - close * close * close);   // accelerating shut
        final float after = phase(0.5f, 0.3f);
        if (after > 0f) ang = -5f * sin(Math.PI * after) * (1f - after);
        final float shake = after > 0f && after < 1f ? 0.014f * s * sin(after * 40f) * (1f - after) : 0f;
        final float in = out(k * 4f);
        c.save();
        c.translate(shake, 0f);
        paint.setColor(withAlpha(INK, in));
        c.drawRoundRect(L, top, R, bottom, 0.03f * s, 0.03f * s, paint);
        stroke.setStrokeWidth(0.012f * s);
        stroke.setColor(withAlpha(CARD, 0.45f * in));
        c.drawLine(L + 0.05f * s, cy + 0.09f * s, R - 0.07f * s, cy + 0.09f * s, stroke);
        c.drawLine(L + 0.05f * s, cy + 0.17f * s, cx, cy + 0.17f * s, stroke);
        band(c, L, top, R, top + 0.07f * s, s, 0f, in);
        c.save();
        c.rotate(ang, L, top);
        band(c, L, top - 0.08f * s, R, top - 0.008f * s, s, 0.5f, in);
        c.restore();
        if (after > 0f && after < 1f) {                  // clap!
            stroke.setStrokeWidth(0.016f * s);
            stroke.setColor(withAlpha(GOLD, 1f - after));
            final float ox = R + 0.03f * s, oy = top - 0.05f * s;
            for (int i = 0; i < 4; i++) {
                final double a = Math.toRadians(-70 + i * 30);
                final float r0 = 0.03f * s + 0.05f * s * after, r1 = r0 + 0.05f * s * (1f - after * 0.5f);
                c.drawLine(ox + (float) Math.cos(a) * r0, oy + (float) Math.sin(a) * r0,
                           ox + (float) Math.cos(a) * r1, oy + (float) Math.sin(a) * r1, stroke);
            }
        }
        c.restore();
    }

    /** A striped band of the clapperboard. */
    private void band(Canvas c, float l, float t0, float r, float b, float s, float shift, float alpha) {
        c.save();
        c.clipRect(l, t0, r, b);
        paint.setColor(withAlpha(DARK, alpha));
        c.drawRect(l, t0, r, b, paint);
        paint.setColor(withAlpha(INK, alpha));
        final float period = 0.09f * s, slant = (b - t0) * 0.7f;
        for (float x = l - 2f * period + shift * period; x < r + period; x += period) {
            path.reset();
            path.moveTo(x, b);
            path.lineTo(x + period * 0.5f, b);
            path.lineTo(x + period * 0.5f + slant, t0);
            path.lineTo(x + slant, t0);
            path.close();
            c.drawPath(path, paint);
        }
        c.restore();
        stroke.setStrokeWidth(0.008f * s);
        stroke.setColor(withAlpha(INK, alpha));
        c.drawRect(l, t0, r, b, stroke);
    }

    /** Good night: a crescent rises into place and the stars come out, twinkling. */
    private void night(Canvas c, float cx, float cy, float s) {
        for (int i = 0; i < STARS.length / 2; i++) {
            final float ap = out(phase(0.25f + i * 0.08f, 0.3f));
            if (ap <= 0f) continue;
            final float tw = 0.65f + 0.35f * sin(t * 3.1f + i * 1.7f);
            sparkle(c, cx + STARS[2 * i] * s, cy + STARS[2 * i + 1] * s, 0.036f * s * tw * ap, withAlpha(STAR, ap * tw));
        }
        final float e = out(phase(0f, 0.6f));
        final float mx = cx - 0.04f * s, my = cy + 0.03f * s + 0.08f * s * (1f - e);
        path.reset();
        path.addCircle(mx, my, 0.2f * s, Path.Direction.CW);
        cut.reset();
        cut.addCircle(mx + 0.09f * s, my - 0.07f * s, 0.17f * s, Path.Direction.CW);
        path.op(cut, Path.Op.DIFFERENCE);
        paint.setColor(withAlpha(MOON, e));
        c.drawPath(path, paint);
    }

    /** Good morning: the sun rises over the horizon and its rays spring out. */
    private void morning(Canvas c, float cx, float cy, float s) {
        final float hy = cy + 0.14f * s;
        final float rise = out(phase(0f, 0.6f));
        final float r = 0.13f * s, sy = hy + 0.16f * s - 0.25f * s * rise;
        c.save();
        c.clipRect(cx - 0.5f * s, cy - 0.5f * s, cx + 0.5f * s, hy);
        stroke.setStrokeWidth(0.028f * s);
        for (int i = 0; i < 7; i++) {
            final float g = backOut(phase(0.45f + i * 0.05f, 0.3f));
            if (g <= 0f) continue;
            final double a = Math.toRadians(-165 + i * 25);
            final float r0 = r + 0.045f * s, r1 = r0 + 0.08f * s * g * (1f + 0.1f * sin(t * 2f + i));
            stroke.setColor(GOLD);
            c.drawLine(cx + (float) Math.cos(a) * r0, sy + (float) Math.sin(a) * r0,
                       cx + (float) Math.cos(a) * r1, sy + (float) Math.sin(a) * r1, stroke);
        }
        paint.setColor(GOLD);
        c.drawCircle(cx, sy, r, paint);
        c.restore();
        stroke.setStrokeWidth(0.02f * s);
        stroke.setColor(withAlpha(INK, 0.6f * out(k * 3f)));
        c.drawLine(cx - 0.33f * s, hy, cx + 0.33f * s, hy, stroke);
    }

    /** «Спасибо»: a heart pops in and beats — twice, every so often — with sparkles round it. */
    private void heart(Canvas c, float cx, float cy, float s) {
        final float pop = backOut(phase(0f, 0.45f));
        float beat = 0f;
        if (k >= 0.45f) {
            final float bt = (t - 0.5f) % 1.3f;
            if (bt >= 0f && bt < 0.14f) beat = sin(Math.PI * bt / 0.14f);
            else if (bt > 0.2f && bt < 0.34f) beat = 0.7f * sin(Math.PI * (bt - 0.2f) / 0.14f);
        }
        final float sc = pop * (1f + 0.1f * beat);
        path.reset();
        for (int i = 0; i <= 48; i++) {                  // the classic parametric heart
            final double a = i * Math.PI * 2 / 48;
            final double x = 16 * Math.pow(Math.sin(a), 3);
            final double y = 13 * Math.cos(a) - 5 * Math.cos(2 * a) - 2 * Math.cos(3 * a) - Math.cos(4 * a);
            final float px = cx + (float) x * 0.0105f * s * sc, py = cy + 0.02f * s - (float) y * 0.0105f * s * sc;
            if (i == 0) path.moveTo(px, py);
            else path.lineTo(px, py);
        }
        path.close();
        paint.setColor(PINK);
        c.drawPath(path, paint);
        paint.setColor(withAlpha(0xFFFFFFFF, 0.32f * clamp01(pop)));
        c.drawOval(cx - 0.12f * s * sc, cy - 0.1f * s * sc, cx - 0.05f * s * sc, cy - 0.05f * s * sc, paint);
        final float[] at = { -0.3f, -0.22f, 0.31f, -0.16f, 0.24f, 0.24f };
        for (int i = 0; i < 3; i++) {
            final float ap = out(phase(0.35f + i * 0.1f, 0.3f));
            if (ap <= 0f) continue;
            final float tw = 0.6f + 0.4f * sin(t * 3.4f + i * 2.1f);
            sparkle(c, cx + at[2 * i] * s, cy + at[2 * i + 1] * s, 0.04f * s * tw * ap, withAlpha(STAR, ap));
        }
    }

    // ---- the second batch: the house tells -------------------------------------------------------------

    private static int roomIndex(String name) {
        for (int i = 0; i < ROOMS.length; i++) if (ROOMS[i].equals(name)) return i;
        return -1;
    }

    /** The flat's plan: every room outlined, filled by `fills[i]` (0 = not at all). */
    private void plan(Canvas c, float cx, float cy, float s, int[] fills, float alpha) {
        for (int i = 0; i < PLAN.length; i++) {
            final float[] r = PLAN[i];
            oval.set(cx + r[0] * s + 1.5f, cy + r[1] * s + 1.5f, cx + r[2] * s - 1.5f, cy + r[3] * s - 1.5f);
            if (fills[i] != 0) {
                paint.setColor(fills[i]);
                c.drawRoundRect(oval, 0.02f * s, 0.02f * s, paint);
            }
            stroke.setStrokeWidth(0.012f * s);
            stroke.setColor(withAlpha(INK, 0.45f * alpha));
            c.drawRoundRect(oval, 0.02f * s, 0.02f * s, stroke);
        }
    }

    private float roomX(float cx, float s, int i) { return cx + (PLAN[i][0] + PLAN[i][2]) / 2f * s; }
    private float roomY(float cy, float s, int i) { return cy + (PLAN[i][1] + PLAN[i][3]) / 2f * s; }

    /** A tick drawn on, left stroke then right. */
    private void checkMark(Canvas c, float x, float y, float size, float p, int color) {
        if (p <= 0f) return;
        stroke.setStrokeWidth(size * 0.22f);
        stroke.setColor(color);
        final float a = clamp01(p * 2f), b = clamp01(p * 2f - 1f);
        final float x0 = x - size * 0.45f, y0 = y, x1 = x - size * 0.1f, y1 = y + size * 0.35f, x2 = x + size * 0.5f, y2 = y - size * 0.4f;
        c.drawLine(x0, y0, x0 + (x1 - x0) * a, y0 + (y1 - y0) * a, stroke);
        if (b > 0f) c.drawLine(x1, y1, x1 + (x2 - x1) * b, y1 + (y2 - y1) * b, stroke);
    }

    /** The vacuum is done: the plan comes up and a tick lands on each room it cleaned, one after another. */
    private void vacDone(Canvas c, float cx, float cy, float s) {
        final float appear = out(phase(0f, 0.3f));
        final int[] fills = new int[PLAN.length];
        for (int j = 0; j < rooms.size(); j++) {
            final int i = roomIndex(rooms.get(j));
            if (i >= 0) fills[i] = withAlpha(MINT, 0.28f * out(phase(0.2f + 0.12f * j, 0.3f)));
        }
        c.save();
        c.translate(0f, 0.06f * s * (1f - appear));
        plan(c, cx, cy, s, fills, appear);
        for (int j = 0; j < rooms.size(); j++) {
            final int i = roomIndex(rooms.get(j));
            if (i >= 0) checkMark(c, roomX(cx, s, i), roomY(cy, s, i), 0.09f * s, out(phase(0.25f + 0.12f * j, 0.3f)), OK_GREEN);
        }
        c.restore();
    }

    /** Where the vacuum is: its room glows on the plan, the robot in it pinging. */
    private void vacWhere(Canvas c, float cx, float cy, float s) {
        final float appear = out(phase(0f, 0.4f));
        final float pulse = 0.5f + 0.5f * sin(t * 4f);
        int i = roomIndex(room);
        if (i < 0) i = roomIndex("коридор");
        final int[] fills = new int[PLAN.length];
        fills[i] = withAlpha(ACCENT, (0.18f + 0.2f * pulse) * appear);
        plan(c, cx, cy, s, fills, appear);
        final float x = roomX(cx, s, i), y = roomY(cy, s, i);
        final float rk = (t * 0.8f) % 1f;
        stroke.setStrokeWidth(0.01f * s);
        stroke.setColor(withAlpha(ACCENT, 0.6f * (1f - rk) * appear));
        c.drawCircle(x, y, 0.05f * s + 0.08f * s * rk, stroke);
        final float g = backOut(phase(0.15f, 0.4f));
        paint.setColor(INK);
        c.drawCircle(x, y, 0.045f * s * g, paint);
        paint.setColor(DARK);
        c.drawCircle(x - 0.006f * s, y, 0.016f * s * g, paint);
    }

    /** Stuck: the robot wobbles in place under a red «!». */
    private void vacStuck(Canvas c, float cx, float cy, float s) {
        final float wob = k > 0.3f ? 12f * sin(t * 18f) * (0.6f + 0.4f * sin(t * 2.5f)) : 0f;
        c.save();
        c.rotate(wob, cx, cy);
        final float keep = ROBOT_R;
        robotAt(c, cx, cy, -90f, s, 0.17f / keep);
        c.restore();
        final float bx = cx + 0.2f * s, by = cy - 0.2f * s;
        final float pop = backOut(phase(0.3f, 0.4f)) * (1f + 0.08f * sin(t * 6f));
        if (pop <= 0f) return;
        paint.setColor(ERROR);
        c.drawCircle(bx, by, 0.085f * s * pop, paint);
        stroke.setStrokeWidth(0.02f * s);
        stroke.setColor(INK);
        c.drawLine(bx, by - 0.04f * s * pop, bx, by + 0.008f * s * pop, stroke);
        paint.setColor(INK);
        c.drawCircle(bx, by + 0.035f * s * pop, 0.011f * s * pop, paint);
    }

    /** robot() at another size: scale × the usual radius. */
    private void robotAt(Canvas c, float x, float y, float headingDeg, float s, float scale) {
        c.save();
        c.scale(scale, scale, x, y);
        robot(c, x, y, headingDeg, s);
        c.restore();
    }

    /** A leak: a drop falls again and again into a spreading puddle, under a pulsing red glow. */
    private void leak(Canvas c, float cx, float cy, float s) {
        final float floor = cy + 0.22f * s;
        final float cyc = (t % 1.6f) / 1.6f;
        paint.setColor(withAlpha(WATER, 0.35f * out(k * 2f)));
        c.drawOval(cx - 0.14f * s, floor - 0.025f * s, cx + 0.14f * s, floor + 0.025f * s, paint);
        final float fall = clamp01(cyc / 0.45f);
        if (fall < 1f) {
            final float dy = cy - 0.3f * s + (floor - (cy - 0.3f * s)) * fall * fall;
            drop(c, cx, dy, 0.11f * s * (0.8f + 0.2f * out(k * 3f)));
        }
        for (int j = 0; j < 2; j++) {
            final float rk = clamp01((cyc - 0.45f - j * 0.12f) / 0.5f);
            if (rk <= 0f || rk >= 1f) continue;
            final float rw = 0.06f * s + 0.3f * s * out(rk);
            stroke.setStrokeWidth(0.016f * s);
            stroke.setColor(withAlpha(WATER, 0.8f * (1f - rk)));
            c.drawOval(cx - rw, floor - rw * 0.28f, cx + rw, floor + rw * 0.28f, stroke);
        }
    }

    private void drop(Canvas c, float x, float y, float r) {
        path.reset();
        path.moveTo(x, y - r * 1.6f);
        path.cubicTo(x + r * 0.2f, y - r * 1.0f, x + r, y - r * 0.3f, x + r, y + r * 0.2f);
        path.cubicTo(x + r, y + r * 0.8f, x + r * 0.5f, y + r * 1.15f, x, y + r * 1.15f);
        path.cubicTo(x - r * 0.5f, y + r * 1.15f, x - r, y + r * 0.8f, x - r, y + r * 0.2f);
        path.cubicTo(x - r, y - r * 0.3f, x - r * 0.2f, y - r * 1.0f, x, y - r * 1.6f);
        path.close();
        paint.setColor(WATER);
        c.drawPath(path, paint);
        paint.setColor(withAlpha(0xFFFFFFFF, 0.5f));
        c.drawCircle(x - r * 0.35f, y + r * 0.1f, r * 0.18f, paint);
    }

    /** Airing over: the wind lines die down inside a timer ring that closes, and a tick. */
    private void airDone(Canvas c, float cx, float cy, float s) {
        final String keepVar = variant;
        variant = "off";                                  // the breezer scene's calm-down, smaller
        c.save();
        c.scale(0.72f, 0.72f, cx, cy);
        air(c, cx, cy, s);
        c.restore();
        variant = keepVar;
        final float R = 0.42f * s;
        oval.set(cx - R, cy - R, cx + R, cy + R);
        stroke.setStrokeWidth(0.022f * s);
        stroke.setColor(withAlpha(INK, 0.12f));
        c.drawArc(oval, 0f, 360f, false, stroke);
        stroke.setColor(MINT);
        c.drawArc(oval, -90f, 300f + 60f * out(phase(0.1f, 0.6f)), false, stroke);
        final float ck = out(phase(0.65f, 0.3f));
        if (ck > 0f) {
            paint.setColor(MINT);
            c.drawCircle(cx + 0.3f * s, cy - 0.3f * s, 0.07f * s * backOut(ck), paint);
            checkMark(c, cx + 0.3f * s, cy - 0.3f * s, 0.07f * s, ck, DARK);
        }
    }

    /** The doorbell: a bell swinging and ringing, the sound going out on both sides, again and again. */
    private void bell(Canvas c, float cx, float cy, float s) {
        final float cyc = t % 1.5f;
        final float swing = 22f * sin(cyc * 14f) * (float) Math.exp(-cyc * 3f) * out(k * 3f);
        final float top = cy - 0.27f * s;
        c.save();
        c.rotate(swing, cx, top);
        path.reset();
        path.moveTo(cx - 0.2f * s, cy + 0.14f * s);
        path.cubicTo(cx - 0.17f * s, cy + 0.05f * s, cx - 0.17f * s, cy - 0.2f * s, cx, cy - 0.22f * s);
        path.cubicTo(cx + 0.17f * s, cy - 0.2f * s, cx + 0.17f * s, cy + 0.05f * s, cx + 0.2f * s, cy + 0.14f * s);
        path.close();
        paint.setColor(GOLD);
        c.drawPath(path, paint);
        c.drawRoundRect(cx - 0.23f * s, cy + 0.12f * s, cx + 0.23f * s, cy + 0.17f * s, 0.02f * s, 0.02f * s, paint);
        c.drawCircle(cx + swing * 0.002f * s, cy + 0.21f * s, 0.035f * s, paint);
        stroke.setStrokeWidth(0.014f * s);
        stroke.setColor(GOLD);
        c.drawCircle(cx, top + 0.03f * s, 0.025f * s, stroke);
        c.restore();
        final float ring = Math.abs(swing) / 22f;
        stroke.setStrokeWidth(0.016f * s);
        for (int side = -1; side <= 1; side += 2) {
            for (int j = 0; j < 2; j++) {
                final float rr = 0.27f * s + j * 0.07f * s;
                stroke.setColor(withAlpha(INK, 0.7f * ring * (1f - 0.35f * j)));
                oval.set(cx - rr, cy - 0.04f * s - rr, cx + rr, cy - 0.04f * s + rr);
                c.drawArc(oval, side > 0 ? -30f : 150f, 60f, false, stroke);
            }
        }
    }

    // ---- the second batch: answers as pictures ---------------------------------------------------------

    /** «Который час?»: the hands spin round to the time, then the second hand ticks on. */
    private void clock(Canvas c, float cx, float cy, float s) {
        final float R = 0.34f * s, appear = out(phase(0f, 0.3f));
        paint.setColor(withAlpha(DARK, appear));
        c.drawCircle(cx, cy, R, paint);
        stroke.setStrokeWidth(0.022f * s);
        stroke.setColor(withAlpha(INK, 0.85f * appear));
        c.drawCircle(cx, cy, R, stroke);
        for (int i = 0; i < 12; i++) {
            final double a = Math.toRadians(i * 30);
            final boolean major = i % 3 == 0;
            final float r0 = R * (major ? 0.78f : 0.86f);
            stroke.setStrokeWidth(major ? 0.014f * s : 0.008f * s);
            stroke.setColor(withAlpha(INK, (major ? 0.9f : 0.45f) * appear));
            c.drawLine(cx + (float) Math.cos(a) * r0, cy + (float) Math.sin(a) * r0,
                       cx + (float) Math.cos(a) * R * 0.92f, cy + (float) Math.sin(a) * R * 0.92f, stroke);
        }
        final float spin = out(phase(0.1f, 0.7f));
        final int mins = (hour % 12) * 60 + minute;
        final double hourA = Math.toRadians(-90 + mins / 720f * 360f * spin);
        final double minA = Math.toRadians(-90 + (minute / 60f * 360f + 720f) * spin);
        stroke.setColor(INK);
        stroke.setStrokeWidth(0.03f * s);
        c.drawLine(cx, cy, cx + (float) Math.cos(hourA) * R * 0.5f, cy + (float) Math.sin(hourA) * R * 0.5f, stroke);
        stroke.setStrokeWidth(0.02f * s);
        c.drawLine(cx, cy, cx + (float) Math.cos(minA) * R * 0.75f, cy + (float) Math.sin(minA) * R * 0.75f, stroke);
        if (spin >= 1f) {
            final double secA = Math.toRadians(-90 + (t * 6f) % 360f);
            stroke.setStrokeWidth(0.009f * s);
            stroke.setColor(ACCENT);
            c.drawLine(cx, cy, cx + (float) Math.cos(secA) * R * 0.8f, cy + (float) Math.sin(secA) * R * 0.8f, stroke);
        }
        paint.setColor(ACCENT);
        c.drawCircle(cx, cy, 0.022f * s, paint);
    }

    /** A room's temperature: the thermometer fills to it while the number counts up beside it. */
    private void thermo(Canvas c, float cx, float cy, float s) {
        final int lo = 10, hi = 30;
        final float e = out(phase(0.1f, 0.65f)), appear = out(phase(0f, 0.3f));
        final float f = clamp01((temp - lo) / (float) (hi - lo)) * e;
        final int col = tone();
        final float tx = cx - 0.1f * s, top = cy - 0.3f * s, bot = cy + 0.14f * s, tw = 0.07f * s, br = 0.085f * s;
        paint.setColor(withAlpha(DARK, appear));
        c.drawRoundRect(tx - tw / 2f, top, tx + tw / 2f, bot + 0.02f * s, tw / 2f, tw / 2f, paint);
        stroke.setStrokeWidth(0.014f * s);
        stroke.setColor(withAlpha(INK, 0.8f * appear));
        c.drawRoundRect(tx - tw / 2f, top, tx + tw / 2f, bot + 0.02f * s, tw / 2f, tw / 2f, stroke);
        paint.setColor(col);
        c.drawCircle(tx, bot + br * 0.7f, br, paint);
        c.drawCircle(tx, bot + br * 0.7f, br, stroke);
        final float level = bot - (bot - top - 0.03f * s) * f;
        c.drawRoundRect(tx - tw * 0.28f, level, tx + tw * 0.28f, bot + 0.04f * s, tw * 0.28f, tw * 0.28f, paint);
        stroke.setStrokeWidth(0.008f * s);
        stroke.setColor(withAlpha(INK, 0.5f * appear));
        for (int i = 0; i < 5; i++) {
            final float y = bot - (bot - top - 0.03f * s) * i / 4f;
            c.drawLine(tx + tw * 0.65f, y, tx + tw * 1.05f, y, stroke);
        }
        // Counting in whole degrees; at the end the value as the answer said it («22,45», «−18»). The size is
        // fitted to that final label from the start — no jump at the end — and the text starts right of the
        // scale («22,45°» centred ran into its ticks; the AWT render, 17.10.2026).
        final String last = value.isEmpty() ? degrees(temp) : value;
        final String shown = e >= 1f ? last : degrees(Math.round(lo + (temp - lo) * e));
        text.setTypeface(valueFace);
        text.setTextSize(0.2f * s);
        final float fit = Math.min(1f, 0.44f * s / Math.max(1f, text.measureText(last + "°")));
        text.setTextSize(0.2f * s * fit);
        text.setColor(withAlpha(INK, appear));
        text.setTextAlign(Paint.Align.LEFT);
        c.drawText(shown + "°", cx + 0.02f * s, cy + 0.07f * s, text);
        text.setTextAlign(Paint.Align.CENTER);
    }

    /** What is left: a ring of what has played, the minutes left inside it. */
    private void remain(Canvas c, float cx, float cy, float s) {
        final float R = 0.36f * s;
        oval.set(cx - R, cy - R, cx + R, cy + R);
        stroke.setStrokeWidth(0.045f * s);
        stroke.setColor(withAlpha(INK, 0.14f));
        c.drawArc(oval, 0f, 360f, false, stroke);
        final float sweep = 360f * clamp01(frac) * out(phase(0.05f, 0.7f));
        if (sweep > 0.5f) {
            stroke.setColor(ACCENT);
            c.drawArc(oval, -90f, sweep, false, stroke);
            final double a = Math.toRadians(-90f + sweep);
            paint.setColor(INK);
            c.drawCircle(cx + (float) Math.cos(a) * R, cy + (float) Math.sin(a) * R, 0.035f * s, paint);
        }
        final float ta = phase(0.25f, 0.4f);
        if (ta <= 0f) return;
        final float vs = s * (value.length() <= 2 ? 0.2f : 0.16f), us = s * 0.085f;
        final float base = cy + 0.35f * vs - 0.575f * us;
        text.setTypeface(valueFace);
        text.setTextSize(vs);
        text.setColor(withAlpha(INK, ta));
        c.drawText(value, cx, base, text);
        text.setTypeface(unitFace);
        text.setTextSize(us);
        text.setColor(withAlpha(MUTED, ta));
        c.drawText(unit, cx, base + us * 1.15f, text);
    }

    /** «Нужен ли зонт?»: an umbrella opens in the rain — or, with none needed, the sun comes out. */
    private void umbrella(Canvas c, float cx, float cy, float s) {
        if (!rain) {
            final float rr = 0.13f * s * backOut(phase(0f, 0.5f));
            stroke.setStrokeWidth(0.022f * s);
            stroke.setColor(GOLD);
            for (int i = 0; i < 10; i++) {
                final double a = Math.toRadians(i * 36 + t * 20f);
                final float g = out(phase(0.3f + i * 0.03f, 0.3f));
                if (g <= 0f) continue;                   // a zero-length round-capped line is a dot
                final float r0 = rr + 0.04f * s, r1 = r0 + 0.07f * s * g;
                c.drawLine(cx + (float) Math.cos(a) * r0, cy + (float) Math.sin(a) * r0,
                           cx + (float) Math.cos(a) * r1, cy + (float) Math.sin(a) * r1, stroke);
            }
            paint.setColor(GOLD);
            c.drawCircle(cx, cy, rr, paint);
            return;
        }
        stroke.setStrokeWidth(0.01f * s);
        stroke.setColor(withAlpha(WATER, 0.75f * out(k * 2f)));
        for (int i = 0; i < 9; i++) {                    // rain, kept off underneath
            final float f = (t * 1.3f + i * 0.37f) % 1f;
            final float x = cx + s * (-0.38f + i * 0.095f), y = cy - 0.46f * s + f * 0.9f * s;
            if (Math.abs(x - cx) < 0.26f * s && y > cy - 0.2f * s) continue;
            c.drawLine(x, y, x - 0.012f * s, y + 0.05f * s, stroke);
        }
        final float open = backOut(phase(0.1f, 0.5f));
        final float span = 0.26f * s * Math.max(0.12f, open), rim = cy - 0.04f * s, top = cy - 0.2f * s;
        path.reset();
        path.moveTo(cx - span, rim);
        path.cubicTo(cx - span, top - 0.04f * s * open, cx + span, top - 0.04f * s * open, cx + span, rim);
        for (int i = 0; i < 4; i++) {                    // the scalloped edge
            final float x0 = cx + span - 2f * span * i / 4f, x1 = cx + span - 2f * span * (i + 1) / 4f;
            path.quadTo((x0 + x1) / 2f, rim - 0.05f * s * open, x1, rim);
        }
        path.close();
        paint.setColor(SKY);
        c.drawPath(path, paint);
        stroke.setStrokeWidth(0.018f * s);
        stroke.setColor(INK);
        c.drawLine(cx, cy - 0.24f * s, cx, cy + 0.2f * s, stroke);
        path.reset();
        path.moveTo(cx, cy + 0.2f * s);
        path.quadTo(cx, cy + 0.27f * s, cx - 0.06f * s, cy + 0.25f * s);
        c.drawPath(path, stroke);
    }

    // ---- the second batch: the player ------------------------------------------------------------------

    /** Subtitles: the CC badge flips over — lit when on, outlined and crossed out when off. */
    private void cc(Canvas c, float cx, float cy, float s) {
        final boolean on = !"off".equals(variant);
        final float flip = inOut(phase(0.05f, 0.5f));
        final float sx = Math.abs((float) Math.cos(Math.PI * flip));
        final boolean faceOn = flip >= 0.5f ? on : !on;
        c.save();
        c.scale(Math.max(0.05f, sx), 1f, cx, cy);
        oval.set(cx - 0.28f * s, cy - 0.19f * s, cx + 0.28f * s, cy + 0.19f * s);
        if (faceOn) {
            paint.setColor(INK);
            c.drawRoundRect(oval, 0.06f * s, 0.06f * s, paint);
        } else {
            stroke.setStrokeWidth(0.022f * s);
            stroke.setColor(MUTED);
            c.drawRoundRect(oval, 0.06f * s, 0.06f * s, stroke);
        }
        text.setTypeface(valueFace);
        text.setTextSize(0.2f * s);
        text.setColor(faceOn ? DARK : MUTED);
        c.drawText("CC", cx, cy + 0.07f * s, text);
        c.restore();
        final float sl = out(phase(0.55f, 0.3f));
        if (!faceOn && flip >= 0.5f && sl > 0f) {
            stroke.setStrokeWidth(0.025f * s);
            stroke.setColor(ERROR);
            c.drawLine(cx - 0.3f * s, cy + 0.24f * s, cx - 0.3f * s + 0.6f * s * sl, cy + 0.24f * s - 0.48f * s * sl, stroke);
        }
    }

    private void bubble(Canvas c, float x, float y, float w, float h, int color, boolean tailLeft, float alpha) {
        paint.setColor(withAlpha(color, alpha));
        oval.set(x - w / 2f, y - h / 2f, x + w / 2f, y + h / 2f);
        c.drawRoundRect(oval, h * 0.35f, h * 0.35f, paint);
        final float tx = tailLeft ? x - w * 0.25f : x + w * 0.25f;
        path.reset();
        path.moveTo(tx - 0.03f * w, y + h / 2f - 1f);
        path.lineTo(tx + (tailLeft ? -0.12f : 0.12f) * w, y + h / 2f + 0.25f * h);
        path.lineTo(tx + 0.1f * w, y + h / 2f - 1f);
        path.close();
        c.drawPath(path, paint);
    }

    /** Another voice: the old dub's bubble slides away, the new one comes in talking. */
    private void dub(Canvas c, float cx, float cy, float s) {
        final float sw = inOut(phase(0.1f, 0.6f));
        bubble(c, cx - 0.06f * s - 0.25f * s * sw, cy - 0.08f * s, 0.4f * s, 0.24f * s, MUTED, true, 0.8f * (1f - sw));
        final float nx = cx + 0.06f * s + 0.25f * s * (1f - sw);
        final float a = out(k * 2f);
        bubble(c, nx, cy + 0.04f * s, 0.44f * s, 0.26f * s, INK, false, a);
        paint.setColor(withAlpha(DARK, a));
        for (int i = 0; i < 5; i++) {
            final float hh = 0.035f * s + 0.05f * s * Math.abs(sin(t * 9f + i * 1.1f)) * sw;
            final float x = nx - 0.12f * s + i * 0.06f * s;
            c.drawRoundRect(x - 0.012f * s, cy + 0.04f * s - hh, x + 0.012f * s, cy + 0.04f * s + hh, 0.012f * s, 0.012f * s, paint);
        }
    }

    /** Playback speed: the needle swings over from the old speed to the new one. */
    private void speedometer(Canvas c, float cx, float cy, float s) {
        final float lo = 0.5f, hi = 2f, R = 0.34f * s, ccy = cy + 0.1f * s;
        oval.set(cx - R, ccy - R, cx + R, ccy + R);
        stroke.setStrokeWidth(0.04f * s);
        stroke.setColor(withAlpha(INK, 0.16f));
        c.drawArc(oval, 180f, 180f, false, stroke);
        stroke.setStrokeWidth(0.012f * s);
        stroke.setColor(withAlpha(INK, 0.5f));
        for (int i = 0; i < 7; i++) {
            final double a = Math.toRadians(180 + i * 30);
            c.drawLine(cx + (float) Math.cos(a) * R * 0.72f, ccy + (float) Math.sin(a) * R * 0.72f,
                       cx + (float) Math.cos(a) * R * 0.84f, ccy + (float) Math.sin(a) * R * 0.84f, stroke);
        }
        final float v = speedFrom + (speedX - speedFrom) * backOut(phase(0.1f, 0.6f));
        final float f = clamp01((v - lo) / (hi - lo));
        stroke.setStrokeWidth(0.04f * s);
        stroke.setColor(ACCENT);
        if (f > 0.003f) c.drawArc(oval, 180f, 180f * f, false, stroke);
        final double a = Math.toRadians(180 + 180 * f);
        stroke.setStrokeWidth(0.022f * s);
        stroke.setColor(INK);
        c.drawLine(cx, ccy, cx + (float) Math.cos(a) * R * 0.8f, ccy + (float) Math.sin(a) * R * 0.8f, stroke);
        paint.setColor(INK);
        c.drawCircle(cx, ccy, 0.035f * s, paint);
        String label = String.valueOf(speedX);
        if (label.endsWith(".0")) label = label.substring(0, label.length() - 2);
        text.setTypeface(valueFace);
        text.setTextSize(0.15f * s);
        text.setColor(withAlpha(INK, out(phase(0.3f, 0.4f))));
        c.drawText(label.replace('.', ',') + "×", cx, ccy + 0.2f * s, text);
    }

    /** The sleep timer: a moon in a ring that will run down; off — the moon greys and is crossed out. */
    private void sleep(Canvas c, float cx, float cy, float s) {
        final boolean off = "off".equals(variant);
        final float R = 0.4f * s, e = out(phase(0f, 0.6f));
        oval.set(cx - R, cy - R, cx + R, cy + R);
        stroke.setStrokeWidth(0.022f * s);
        stroke.setColor(withAlpha(INK, 0.12f));
        c.drawArc(oval, 0f, 360f, false, stroke);
        if (!off) {
            stroke.setColor(NIGHT);
            c.drawArc(oval, -90f, 360f * Math.max(0f, 1f - 0.02f * t) * e, false, stroke);
        }
        final float mx = cx - 0.02f * s, my = cy - 0.04f * s;
        path.reset();
        path.addCircle(mx, my, 0.17f * s, Path.Direction.CW);
        cut.reset();
        cut.addCircle(mx + 0.08f * s, my - 0.06f * s, 0.145f * s, Path.Direction.CW);
        path.op(cut, Path.Op.DIFFERENCE);
        paint.setColor(withAlpha(off ? MUTED : MOON, e));
        c.drawPath(path, paint);
        if (!off) {
            text.setTypeface(valueFace);
            text.setTextSize(0.11f * s);
            text.setColor(withAlpha(INK, out(phase(0.3f, 0.4f))));
            c.drawText(value + " " + unit, cx, cy + 0.27f * s, text);
        } else if (phase(0.4f, 0.3f) > 0f) {
            final float sl = out(phase(0.4f, 0.3f));
            stroke.setStrokeWidth(0.022f * s);
            stroke.setColor(ERROR);
            c.drawLine(cx - 0.22f * s, cy + 0.2f * s, cx - 0.22f * s + 0.44f * s * sl, cy + 0.2f * s - 0.44f * s * sl, stroke);
        }
    }

    /** «Что за песня?»: a record spins up with the song's cover on its label as the tonearm comes down. */
    private void vinyl(Canvas c, float cx, float cy, float s) {
        final float R = 0.36f * s, appear = backOut(phase(0f, 0.45f));
        final float ang = t * 200f * out(phase(0.4f, 0.4f));
        c.save();
        c.scale(appear, appear, cx, cy);
        c.rotate(ang, cx, cy);
        paint.setColor(0xFF111111);
        c.drawCircle(cx, cy, R, paint);
        stroke.setStrokeWidth(0.006f * s);
        stroke.setColor(withAlpha(0xFFFFFFFF, 0.07f));
        for (int i = 0; i < 5; i++) c.drawCircle(cx, cy, R * (0.5f + i * 0.1f), stroke);
        stroke.setStrokeWidth(0.02f * s);
        stroke.setColor(withAlpha(0xFFFFFFFF, 0.18f));
        oval.set(cx - R * 0.9f, cy - R * 0.9f, cx + R * 0.9f, cy + R * 0.9f);
        c.drawArc(oval, -60f, 40f, false, stroke);
        final float lr = R * 0.38f;
        if (cover != null) {
            c.save();
            path.reset();
            path.addCircle(cx, cy, lr, Path.Direction.CW);
            c.clipPath(path);
            oval.set(cx - lr, cy - lr, cx + lr, cy + lr);
            paint.setColor(0xFFFFFFFF);
            paint.setFilterBitmap(true);
            c.drawBitmap(cover, null, oval, paint);
            c.restore();
        } else {
            paint.setColor(ACCENT);
            c.drawCircle(cx, cy, lr, paint);
        }
        paint.setColor(0xFF111111);
        c.drawCircle(cx, cy, 0.018f * s, paint);
        c.restore();
        final float arm = inOut(phase(0.15f, 0.4f));
        final float px = cx + 0.36f * s, py = cy - 0.34f * s;
        c.save();
        c.rotate(-28f + 28f * arm, px, py);
        stroke.setStrokeWidth(0.02f * s);
        stroke.setColor(MUTED);
        c.drawLine(px, py, px - 0.12f * s, py + 0.3f * s, stroke);
        paint.setColor(MUTED);
        c.drawRoundRect(px - 0.15f * s, py + 0.28f * s, px - 0.09f * s, py + 0.34f * s, 0.01f * s, 0.01f * s, paint);
        c.drawCircle(px, py, 0.03f * s, paint);
        c.restore();
    }

    /** The parametric heart into `path`, width w, centred. */
    private void heartPath(float cx, float cy, float w) {
        path.reset();
        for (int i = 0; i <= 48; i++) {
            final double a = i * Math.PI * 2 / 48;
            final double x = 16 * Math.pow(Math.sin(a), 3);
            final double y = 13 * Math.cos(a) - 5 * Math.cos(2 * a) - 2 * Math.cos(3 * a) - Math.cos(4 * a);
            final float px = cx + (float) x * w / 34f, py = cy - (float) y * w / 34f;
            if (i == 0) path.moveTo(px, py);
            else path.lineTo(px, py);
        }
        path.close();
    }

    /** «Запомни эту песню»: a heart arcs over into a bookmark, which fills. */
    private void save(Canvas c, float cx, float cy, float s) {
        final float bx = cx + 0.1f * s, by = cy - 0.12f * s, bw = 0.26f * s, bh = 0.38f * s;
        final float fillK = out(phase(0.55f, 0.3f));
        cut.reset();
        cut.moveTo(bx - bw / 2f, by - bh / 2f);
        cut.lineTo(bx + bw / 2f, by - bh / 2f);
        cut.lineTo(bx + bw / 2f, by + bh / 2f);
        cut.lineTo(bx, by + bh / 2f - 0.09f * s);
        cut.lineTo(bx - bw / 2f, by + bh / 2f);
        cut.close();
        paint.setColor(withAlpha(PINK, 0.85f * fillK));
        c.drawPath(cut, paint);
        stroke.setStrokeWidth(0.018f * s);
        stroke.setColor(INK);
        c.drawPath(cut, stroke);
        final float fly = inOut(phase(0.05f, 0.5f));
        if (fly < 1f) {
            final float hx = cx - 0.22f * s + (bx - (cx - 0.22f * s)) * fly;
            final float hy = cy + 0.2f * s + (by - 0.02f * s - (cy + 0.2f * s)) * fly - 0.2f * s * sin(Math.PI * fly);
            heartPath(hx, hy, 0.22f * s * (1f - 0.45f * fly) * backOut(phase(0f, 0.25f)));
            paint.setColor(PINK);
        } else {
            heartPath(bx, by - 0.02f * s, 0.12f * s * backOut(phase(0.55f, 0.35f)));
            paint.setColor(INK);
        }
        c.drawPath(path, paint);
    }

    // ---- the second batch: Трой himself ----------------------------------------------------------------

    /** His spark (UmpTroy.Spark's rays), radius r, turned by tilt, ray lengths × lens (null = as they are). */
    private void spark(Canvas c, float cx, float cy, float r, float tilt, float[] lens) {
        c.save();
        c.rotate(tilt, cx, cy);
        stroke.setColor(ACCENT);
        for (int i = 0; i < 12; i++) {
            final float l = r * (lens != null ? lens[i] : SPARK_LEN[i]);
            final double a = Math.toRadians(i * 30 + SPARK_JIT[i] + t * 10f);
            final float co = (float) Math.cos(a), si = (float) Math.sin(a);
            stroke.setStrokeWidth(r * SPARK_W[i]);
            c.drawLine(cx + co * r * 0.05f, cy + si * r * 0.05f, cx + co * l, cy + si * l, stroke);
        }
        c.restore();
    }

    /** «Не расслышал»: the spark tilts its head and a «?» pops up beside it. */
    private void huh(Canvas c, float cx, float cy, float s) {
        final float tilt = -22f * out(phase(0.05f, 0.4f)) + (k >= 1f ? 4f * sin(t * 2.2f) : 0f);
        final float[] lens = new float[12];
        for (int i = 0; i < 12; i++) lens[i] = SPARK_LEN[i] * 0.85f;
        spark(c, cx - 0.07f * s, cy + 0.04f * s, 0.24f * s * backOut(phase(0f, 0.4f)), tilt, lens);
        final float q = backOut(phase(0.35f, 0.4f));
        if (q <= 0f) return;
        text.setTypeface(Typeface.SERIF);
        text.setTextSize(0.3f * s * q);
        text.setColor(INK);
        c.drawText("?", cx + 0.17f * s, cy - 0.06f * s + 0.015f * s * sin(t * 4f), text);
    }

    /** «Привет», «ау»: the spark waves — a ripple running round its rays — with a little bounce. */
    private void wave(Canvas c, float cx, float cy, float s) {
        final float[] lens = new float[12];
        final float grow = out(phase(0.2f, 0.4f));
        for (int i = 0; i < 12; i++) {
            final float w = clamp01(1f - Math.abs(((t * 2.4f - i / 12f) % 1f + 1f) % 1f - 0.5f) * 4f);
            lens[i] = SPARK_LEN[i] * (0.82f + 0.3f * w * grow);
        }
        final float bounce = 0.03f * s * Math.abs(sin(t * 6f)) * (1f - phase(0.4f, 0.5f));
        spark(c, cx, cy - bounce, 0.3f * s * backOut(phase(0f, 0.35f)), 0f, lens);
    }

    /** No link to the house: the plug comes out of the socket with a spark; back — in again, and a tick. */
    private void plug(Canvas c, float cx, float cy, float s) {
        final boolean in = "in".equals(variant);
        final float p = inOut(phase(0.1f, 0.55f));
        final float gap = in ? 0.16f * s * (1f - p) : 0.16f * s * p;
        final float sock = cx + 0.1f * s;
        paint.setColor(withAlpha(INK, 0.85f));
        c.drawRoundRect(sock, cy - 0.16f * s, sock + 0.2f * s, cy + 0.16f * s, 0.04f * s, 0.04f * s, paint);
        paint.setColor(DARK);
        for (int sg = -1; sg <= 1; sg += 2) c.drawCircle(sock + 0.06f * s, cy + sg * 0.06f * s, 0.022f * s, paint);
        final float px = sock - gap;
        paint.setColor(INK);
        c.drawRoundRect(px - 0.2f * s, cy - 0.12f * s, px - 0.04f * s, cy + 0.12f * s, 0.035f * s, 0.035f * s, paint);
        paint.setColor(MUTED);
        for (int sg = -1; sg <= 1; sg += 2)
            c.drawRoundRect(px - 0.04f * s, cy + sg * 0.06f * s - 0.014f * s, px + 0.04f * s, cy + sg * 0.06f * s + 0.014f * s,
                            0.008f * s, 0.008f * s, paint);
        path.reset();
        path.moveTo(px - 0.2f * s, cy);
        path.cubicTo(px - 0.3f * s, cy, px - 0.3f * s, cy + 0.2f * s, px - 0.42f * s, cy + 0.22f * s);
        stroke.setStrokeWidth(0.022f * s);
        stroke.setColor(INK);
        c.drawPath(path, stroke);
        if (!in && p > 0.1f && p < 0.9f) {               // a spark as it comes out
            final float fk = 1f - Math.abs(p - 0.4f) * 2.5f;
            if (fk > 0f) {
                stroke.setStrokeWidth(0.012f * s);
                stroke.setColor(withAlpha(GOLD, fk));
                final float ox = sock - gap / 2f;
                for (int i = 0; i < 4; i++) {
                    final double a = Math.toRadians(-60 + i * 40);
                    c.drawLine(ox, cy, ox + (float) Math.cos(a) * 0.07f * s * fk, cy + (float) Math.sin(a) * 0.07f * s * fk, stroke);
                }
            }
        }
        if (in && p >= 1f) {
            final float ck = out(phase(0.7f, 0.3f));
            paint.setColor(OK_GREEN);
            c.drawCircle(cx + 0.28f * s, cy - 0.26f * s, 0.06f * s * backOut(ck), paint);
            checkMark(c, cx + 0.28f * s, cy - 0.26f * s, 0.06f * s, ck, DARK);
        }
    }

    // ---- kids mode by voice ----------------------------------------------------------------------------

    /**
     * The padlock of kids mode. in: the body pops up, the shackle drops shut with a click (a ring runs out) and
     * sparkles come out; out: the shackle lifts and swings open round its left leg, and a tick lands; no: shut,
     * tugged at — a damped wobble — with the sparkles of «in» (a child is told no kindly, not with an error).
     */
    private void lock(Canvas c, float cx, float cy, float s) {
        final boolean open = "out".equals(variant), shutting = "in".equals(variant);
        final int tone = open ? MINT : GOLD;
        final float bw = 0.36f * s, bh = 0.28f * s, by = cy + 0.1f * s;         // the body, centred on by
        final float top = by - bh / 2f;
        final float r = 0.105f * s, leg = 0.1f * s;                              // the shackle's half-width, its legs
        final float pop = backOut(phase(0f, 0.3f));
        // How far the shackle is lifted (0 = shut) and turned open round its left leg.
        float lift, turn = 0f;
        if (open) {
            final float p = inOut(phase(0.15f, 0.45f));
            lift = 0.075f * s * p;
            turn = -32f * p;
        } else if (shutting) {
            lift = 0.09f * s * (1f - inOut(phase(0.3f, 0.25f)));
        } else {
            lift = 0f;
        }
        c.save();
        if (!open && !shutting) {                                               // tugged: a damped wobble
            final float d = phase(0.05f, 0.75f);
            final float damp = (1f - d) * (1f - d);
            c.rotate(9f * sin(d * 30f) * damp, cx, by + bh / 2f);
        }
        c.scale(pop, pop, cx, by);
        // The shackle behind the body: a U of legs and an arc, drawn as one round-capped stroke.
        c.save();
        c.rotate(turn, cx - r, top - lift);
        path.reset();
        path.moveTo(cx - r, top + 0.02f * s - lift);
        path.lineTo(cx - r, top - leg - lift);
        oval.set(cx - r, top - leg - r - lift, cx + r, top - leg + r - lift);
        path.arcTo(oval, 180f, 180f, false);
        path.lineTo(cx + r, top + 0.02f * s - lift);
        stroke.setStrokeWidth(0.05f * s);
        stroke.setColor(blend(tone, INK, 0.25f));
        c.drawPath(path, stroke);
        c.restore();
        // The body and its keyhole.
        paint.setColor(tone);
        c.drawRoundRect(cx - bw / 2f, top, cx + bw / 2f, by + bh / 2f, 0.06f * s, 0.06f * s, paint);
        paint.setColor(withAlpha(0xFFFFFFFF, 0.18f));
        c.drawRoundRect(cx - bw / 2f + 0.025f * s, top + 0.02f * s, cx + bw / 2f - 0.025f * s, top + 0.06f * s,
                        0.02f * s, 0.02f * s, paint);
        paint.setColor(DARK);
        c.drawCircle(cx, by - 0.015f * s, 0.032f * s, paint);
        c.drawRoundRect(cx - 0.014f * s, by - 0.01f * s, cx + 0.014f * s, by + 0.07f * s, 0.01f * s, 0.01f * s, paint);
        c.restore();
        // The click as it shuts: a ring running out from the body.
        if (shutting) {
            final float rk = phase(0.55f, 0.35f);
            if (rk > 0f && rk < 1f) {
                stroke.setStrokeWidth(0.012f * s);
                stroke.setColor(withAlpha(tone, 0.6f * (1f - rk)));
                c.drawCircle(cx, by, s * (0.2f + 0.2f * out(rk)), stroke);
            }
        }
        if (open) {                                                             // a tick: it is off
            final float ck = out(phase(0.65f, 0.3f));
            if (ck > 0f) {
                paint.setColor(MINT);
                c.drawCircle(cx + 0.24f * s, cy - 0.24f * s, 0.06f * s * backOut(ck), paint);
                checkMark(c, cx + 0.24f * s, cy - 0.24f * s, 0.06f * s, ck, DARK);
            }
            return;
        }
        // Sparkles round it — twinkling for as long as the card stays.
        final float sp = out(phase(shutting ? 0.6f : 0.2f, 0.35f));
        if (sp <= 0f) return;
        final float[][] at = { { -0.31f, -0.2f, 0.05f }, { 0.3f, -0.27f, 0.04f }, { 0.31f, 0.18f, 0.028f },
                               { -0.27f, 0.24f, 0.024f } };
        for (int i = 0; i < at.length; i++) {
            final float tw = 0.75f + 0.25f * sin(t * 3.1f + i * 1.7f);
            sparkle(c, cx + at[i][0] * s, cy + at[i][1] * s, at[i][2] * s * sp * tw, i % 2 == 0 ? INK : GOLD);
        }
    }
}
