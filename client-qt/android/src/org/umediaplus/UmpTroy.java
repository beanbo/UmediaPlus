package org.umediaplus;

import android.animation.Animator;
import android.animation.AnimatorListenerAdapter;
import android.animation.LayoutTransition;
import android.app.Activity;
import android.content.Context;
import android.graphics.Canvas;
import android.graphics.LinearGradient;
import android.graphics.Matrix;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.PathMeasure;
import android.graphics.RadialGradient;
import android.graphics.RectF;
import android.graphics.Shader;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.os.Build;
import android.os.SystemClock;
import android.text.Layout;
import android.text.SpannableString;
import android.text.Spanned;
import android.text.TextPaint;
import android.text.TextUtils;
import android.text.style.CharacterStyle;
import android.text.style.UpdateAppearance;
import android.util.SparseArray;
import android.util.TypedValue;
import android.view.Choreographer;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.view.ViewTreeObserver;
import android.view.animation.DecelerateInterpolator;
import android.view.animation.OvershootInterpolator;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.TextView;

import org.json.JSONArray;
import org.json.JSONObject;

import java.util.ArrayList;
import java.util.List;

/**
 * Трой on screen, in the manner of Claude's own apps: a small warm-dark card at the bottom of the
 * screen with a terracotta spark that breathes while it listens (and follows the voice in the room),
 * turns with a wave running through its rays while it thinks, and pulses with its own voice while it
 * speaks; the answer fades in word by word at the pace of the speech. No light bar, no edge glow —
 * the first version had both and they were the part that looked worst.
 *
 * A native view on top of the activity's content: above Qt's surface and the video plane, so one
 * implementation covers every screen. A high translationZ keeps it above the content, which is added
 * later.
 * Never focusable and never clickable: the remote's keys stay with Qt.
 *
 * Driven from Haiku.cpp — update(name, phase, heard, answer, speechMs, kind, extra, flags) on every
 * phase change — and from UmpListener directly: micLevel while listening, voiceLevel while the answer
 * plays. With «Трой Ear» on the PC the name label carries the speaker («Трой · Зритель») and the speaker's
 * initial pops up on the spark for a second, a wake the PC is not yet sure of shows dim (FLAG_TENTATIVE),
 * and a wake it takes back fades out without a word (phase "cancel").
 */
public final class UmpTroy {

    /** 0..1: how far the room's sound is above its noise floor (UmpListener, every 100 ms). */
    static volatile float micLevel;
    /** 0..1: loudness of our own spoken answer (UmpListener's Visualizer, every 50 ms). */
    static volatile float voiceLevel;
    /** Where the spoken answer is, ms (UmpListener, with the level every 50 ms); -1 when unknown. */
    static volatile int voicePosMs = -1;

    private static final int ACCENT = 0xFFD97757;      // terracotta
    private static final int ACCENT_ERROR = 0xFFE5675C;
    private static final int CARD = 0xF2262624;        // warm near-black
    private static final int INK = 0xFFF5F4EE;
    private static final int MUTED = 0xFFA6A39A;
    private static final int OK_GREEN = 0xFF8DBF7E;

    /** flags bit 0: the PC heard the name but is not sure yet — the card shows dim. */
    public static final int FLAG_TENTATIVE = 1;
    private static final int FLAG_LIVE = 2;  // Haiku::setPhase, throughout the Ear live session

    private static Overlay overlay;

    private UmpTroy() { }

    /**
     * kind: "" — the usual card; "light" — a light switched by voice: no words, a bulb that lights up
     * or goes out (extra "on"/"off"); "weather" — the weather card (extra: JSON from Haiku::weatherShow);
     * "enroll" — recording a voice (extra: Ear's ENROLL_STATE JSON {state, step, total, prompt, hint, name});
     * "glyph" — something simply done (the player by voice, or the house through an agent: «пауза», the
     * vacuum, the lights): no voice and no name, an animated glyph (extra: UmpGlyph's JSON), with a line
     * beside it only when there is something to say («Пылесос поехал убирать кухню», «Следующей серии нет»).
     * phase "cancel" fades the card out silently.
     */
    public static void update(final Activity a, final String name, final String phase, final String heard,
                              final String answer, final int speechMs, final String kind, final String extra,
                              final int flags, final int turn, final long elapsedMs) {
        if (a == null) return;
        final long commandAt = SystemClock.uptimeMillis() - elapsedMs;
        a.runOnUiThread(new Runnable() {
            @Override public void run() {
                try {
                    final String ph = phase == null ? "" : phase;
                    ViewGroup content = (ViewGroup) a.findViewById(android.R.id.content);
                    if (content == null) return;
                    boolean live = (flags & FLAG_LIVE) != 0;
                    TroyLiveScene.setActive(content, live);
                    // A command's result (such as the silent pause glyph) still belongs above the scene.
                    boolean resultCard = "glyph".equals(ph) || "light".equals(ph) || "weather".equals(kind);
                    if (live && !resultCard) {
                        if (overlay != null) overlay.hideImmediately();
                        return;
                    }
                    if (overlay == null) {
                        if (ph.isEmpty() || "cancel".equals(ph)) return;
                        overlay = new Overlay(a);
                        content.addView(overlay, new FrameLayout.LayoutParams(
                                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
                    }
                    overlay.update(name == null ? "" : name, ph, heard == null ? "" : heard,
                                   answer == null ? "" : answer, speechMs, kind == null ? "" : kind,
                                   extra == null ? "" : extra, (flags & FLAG_TENTATIVE) != 0);
                    overlay.observeResult(turn, commandAt);
                } catch (Throwable ignored) {
                }
            }
        });
    }

    /** Automatically hides the floating card when Troy opens a full-screen result on TV. */
    public static void hide(final Activity a) {
        if (a == null) return;
        a.runOnUiThread(new Runnable() {
            @Override public void run() {
                try {
                    if (overlay != null) overlay.hide();
                } catch (Throwable ignored) {
                }
            }
        });
    }

    /**
     * Pictures for the answer on the card (APK 75; drawn by Claude on the PC — tools/troy_show/troy_art.py), from
     * Haiku.cpp as JSON: {op: "begin", req} — pictures are coming for the answer now on the card; {op: "frames",
     * req, n, frames: [{i, from, vb, add, done}]} — shapes as the PC draws them (`add`: finished SVG elements,
     * `from`: the word of the answer the frame belongs from); {op: "end"} — away.
     */
    public static void art(final Activity a, final String json) {
        if (a == null) return;
        a.runOnUiThread(new Runnable() {
            @Override public void run() {
                try {
                    if (overlay != null) overlay.art(json == null ? "" : json);
                } catch (Throwable ignored) {
                }
            }
        });
    }

    private static String signed(int t) {
        return t > 0 ? "+" + t : t < 0 ? "−" + (-t) : "0";
    }

    private static int withAlpha(int color, float a) {
        int al = Math.max(0, Math.min(255, Math.round(a * 255f)));
        return (al << 24) | (color & 0x00FFFFFF);
    }

    private static int blend(int a, int b, float t) {
        t = Math.max(0f, Math.min(1f, t));
        int r = Math.round(((a >> 16) & 0xFF) * (1 - t) + ((b >> 16) & 0xFF) * t);
        int g = Math.round(((a >> 8) & 0xFF) * (1 - t) + ((b >> 8) & 0xFF) * t);
        int bl = Math.round((a & 0xFF) * (1 - t) + (b & 0xFF) * t);
        return 0xFF000000 | (r << 16) | (g << 8) | bl;
    }

    private static float clamp01(float x) { return x < 0f ? 0f : (x > 1f ? 1f : x); }

    private static float backOut(float x) {
        final float s = 1.4f;
        x = x - 1f;
        return x * x * ((s + 1f) * x + s) + 1f;
    }

    /**
     * A soft round glow: `color` at the centre fading to nothing at the radius (the spark's halo, the bulbs, UmpGlyph's
     * halos). The card redraws 60 times a second while it is up, and every glow used to be a new RadialGradient each
     * time with that frame's alpha baked into its colours (perf audit P10). Here the gradient is built once, at full
     * alpha, and the frame's alpha goes on the paint, which multiplies the shader: the picture is the same, since the
     * gradient keeps one colour and only its alpha falls. Built again only when the glow moves, grows or changes
     * colour. One Glow per glow on screen — two in turn on the same one would rebuild it every frame.
     */
    static final class Glow {
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private float x = Float.NaN, y, r;
        private int color;

        /** alpha 0..1, as withAlpha takes it (the colour's own alpha is ignored, as there). */
        void draw(Canvas c, float x, float y, float r, int color, float alpha) {
            final int a = Math.max(0, Math.min(255, Math.round(alpha * 255f)));
            if (a == 0 || !(r > 0f)) return;            // nothing to see (and a RadialGradient needs r > 0)
            color |= 0xFF000000;
            if (x != this.x || y != this.y || r != this.r || color != this.color) {
                this.x = x;
                this.y = y;
                this.r = r;
                this.color = color;
                paint.setShader(new RadialGradient(x, y, r, color, color & 0x00FFFFFF, Shader.TileMode.CLAMP));
            }
            paint.setAlpha(a);
            c.drawCircle(x, y, r, paint);
        }
    }

    // ---- the overlay --------------------------------------------------------------------------------

    static final class Overlay extends FrameLayout implements Choreographer.FrameCallback {
        private final float u;                 // one pixel of a 1080p screen
        private final Context ctx;
        private final LinearLayout card, head, weatherView, enrollView;
        private final Spark spark;
        private final Bulb bulb;
        private final UmpGlyph glyph;
        private final LinearLayout texts;
        private final TextView nameView, heardView, answerView;
        private String weatherJson = "";
        // The voice-enrollment card: progress dots, the phrase to say (large), a hint, ✓ / ↻.
        private final Dots dots;
        private final TextView enrollPrompt, enrollHint;
        private final Mark mark;
        private String enrollJson = "", enrollState = "", enrollRaw = "";
        private float cardAlpha = 1f;          // 1, or dim while the PC is not sure it heard the name
        private final Shimmer stateView;
        private final ArrayList<WordAlpha> words = new ArrayList<>();
        private final ArrayList<Integer> wordStarts = new ArrayList<>();   // where each word begins in `answer`
        private final ArtView art;
        private String answer = "";
        private String speaker = "";           // whose initial the spark has shown on this card
        private int revealed;
        private float revealEvery = 55f, revealAcc;
        private boolean shown, running;
        private long last;
        // The answer's window follows the voice: "speak" — from speakFrom for speakMs; "end" — the last
        // lines; anything else — the first ones.
        private String scrollMode = "";
        private long speakFrom;
        private int speakMs;
        private float scrollY;

        Overlay(Context c) {
            super(c);
            ctx = c;
            u = Math.max(0.5f, c.getResources().getDisplayMetrics().heightPixels / 1080f);
            setFocusable(false);
            setClickable(false);
            setClipChildren(false);
            setTranslationZ(4000f);
            setVisibility(GONE);
            LayoutTransition own = new LayoutTransition();
            own.enableTransitionType(LayoutTransition.CHANGING);
            own.setDuration(280);
            setLayoutTransition(own);

            card = new LinearLayout(c);
            card.setOrientation(LinearLayout.HORIZONTAL);
            card.setGravity(Gravity.CENTER_VERTICAL);
            GradientDrawable bg = new GradientDrawable();
            bg.setColor(CARD);
            bg.setCornerRadius(40 * u);
            bg.setStroke(Math.max(1, Math.round(u)), 0x16FFFFFF);
            card.setBackground(bg);
            card.setElevation(26 * u);
            card.setPadding(px(26), px(24), px(46), px(24));
            LayoutTransition lt = new LayoutTransition();
            lt.enableTransitionType(LayoutTransition.CHANGING);
            lt.setDuration(280);
            card.setLayoutTransition(lt);
            FrameLayout.LayoutParams clp = new FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL);
            clp.bottomMargin = px(64);
            addView(card, clp);

            // Claude's pictures for the answer (APK 75): a panel of the card's own look just above it (doFrame
            // keeps it there while the card grows), up only while a frame is on.
            art = new ArtView(c, u);
            GradientDrawable abg = new GradientDrawable();
            abg.setColor(CARD);
            abg.setCornerRadius(40 * u);
            abg.setStroke(Math.max(1, Math.round(u)), 0x16FFFFFF);
            art.setBackground(abg);
            art.setElevation(26 * u);
            art.setVisibility(GONE);
            FrameLayout.LayoutParams alp0 = new FrameLayout.LayoutParams(px(ArtView.W), px(ArtView.H),
                    Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL);
            alp0.bottomMargin = px(64);
            addView(art, alp0);

            spark = new Spark(c);
            card.addView(spark, new LinearLayout.LayoutParams(px(96), px(96)));
            bulb = new Bulb(c);
            bulb.setVisibility(GONE);
            card.addView(bulb, new LinearLayout.LayoutParams(px(150), px(150)));
            glyph = new UmpGlyph(c);
            glyph.setVisibility(GONE);
            card.addView(glyph, new LinearLayout.LayoutParams(px(160), px(160)));

            texts = new LinearLayout(c);
            texts.setOrientation(LinearLayout.VERTICAL);
            LayoutTransition tl = new LayoutTransition();
            tl.enableTransitionType(LayoutTransition.CHANGING);
            tl.setDuration(280);
            texts.setLayoutTransition(tl);
            LinearLayout.LayoutParams tlp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT);
            tlp.leftMargin = px(22);
            card.addView(texts, tlp);

            head = new LinearLayout(c);
            head.setOrientation(LinearLayout.HORIZONTAL);
            texts.addView(head);
            nameView = label(c, 20, ACCENT, Typeface.create("sans-serif-medium", Typeface.NORMAL));
            nameView.setLetterSpacing(0.06f);
            head.addView(nameView);
            stateView = new Shimmer(c);
            style(stateView, 20, MUTED, Typeface.create("sans-serif", Typeface.NORMAL));
            LinearLayout.LayoutParams slp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT);
            slp.leftMargin = px(12);
            head.addView(stateView, slp);

            heardView = label(c, 24, MUTED, Typeface.create("sans-serif", Typeface.ITALIC));
            heardView.setMaxLines(2);
            heardView.setEllipsize(TextUtils.TruncateAt.END);
            heardView.setMaxWidth(px(1080));
            LinearLayout.LayoutParams hlp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT);
            hlp.topMargin = px(6);
            texts.addView(heardView, hlp);

            answerView = label(c, 34, INK, Typeface.create("serif", Typeface.NORMAL));
            answerView.setLineSpacing(0f, 1.12f);
            // Five lines are a window onto the whole answer: a longer one scrolls up under the voice
            // (doFrame), its edges fading where there is more.
            answerView.setMaxLines(5);
            answerView.setMaxWidth(px(1080));
            answerView.setVerticalFadingEdgeEnabled(true);
            answerView.setFadingEdgeLength(px(34));
            LinearLayout.LayoutParams alp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT);
            alp.topMargin = px(8);
            texts.addView(answerView, alp);

            weatherView = new LinearLayout(c);
            weatherView.setOrientation(LinearLayout.VERTICAL);
            weatherView.setVisibility(GONE);
            LinearLayout.LayoutParams wlp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT);
            wlp.topMargin = px(10);
            texts.addView(weatherView, wlp);

            // Built once and only refilled (unlike the weather card): the dots animate between steps.
            enrollView = new LinearLayout(c);
            enrollView.setOrientation(LinearLayout.VERTICAL);
            enrollView.setVisibility(GONE);
            LinearLayout.LayoutParams elp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT);
            elp.topMargin = px(14);
            texts.addView(enrollView, elp);
            dots = new Dots(c, u);
            enrollView.addView(dots, new LinearLayout.LayoutParams(px(5 * 34), px(26)));
            LinearLayout promptRow = new LinearLayout(c);
            promptRow.setOrientation(LinearLayout.HORIZONTAL);
            promptRow.setGravity(Gravity.CENTER_VERTICAL);
            LinearLayout.LayoutParams prp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT);
            prp.topMargin = px(16);
            enrollView.addView(promptRow, prp);
            enrollPrompt = label(c, 40, INK, Typeface.create("serif", Typeface.NORMAL));
            enrollPrompt.setLineSpacing(0f, 1.1f);
            enrollPrompt.setMaxLines(3);
            enrollPrompt.setEllipsize(TextUtils.TruncateAt.END);
            enrollPrompt.setMaxWidth(px(1000));
            promptRow.addView(enrollPrompt);
            mark = new Mark(c);
            mark.setVisibility(GONE);
            LinearLayout.LayoutParams mp = new LinearLayout.LayoutParams(px(60), px(60));
            mp.leftMargin = px(22);
            promptRow.addView(mark, mp);
            enrollHint = label(c, 22, MUTED, Typeface.create("sans-serif", Typeface.NORMAL));
            enrollHint.setMaxWidth(px(1000));
            LinearLayout.LayoutParams hp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT);
            hp.topMargin = px(10);
            enrollView.addView(enrollHint, hp);
        }

        private int px(float v) { return Math.round(v * u); }

        private TextView label(Context c, float size, int color, Typeface tf) {
            TextView t = new TextView(c);
            style(t, size, color, tf);
            return t;
        }

        private void style(TextView t, float size, int color, Typeface tf) {
            t.setTextSize(TypedValue.COMPLEX_UNIT_PX, size * u);
            t.setTextColor(color);
            t.setTypeface(tf);
            t.setIncludeFontPadding(false);
            t.setFocusable(false);
        }

        private ViewTreeObserver.OnPreDrawListener resultListener;
        private int resultTurn, reportedTurn, softwareTurn;
        private long softwareStarted;

        void observeResult(final int turn, final long started) {
            if (resultTurn == turn) return;
            resultTurn = turn;
            softwareTurn = 0;
            final ViewTreeObserver tree = getViewTreeObserver();
            if (resultListener != null && tree.isAlive()) tree.removeOnPreDrawListener(resultListener);
            resultListener = null;
            if (turn == 0 || turn == reportedTurn || !tree.isAlive()) return;
            resultListener = new ViewTreeObserver.OnPreDrawListener() {
                @Override public boolean onPreDraw() {
                    if (!card.isShown() || card.getAlpha() <= 0f || getAlpha() <= 0f
                            || card.getWidth() == 0 || card.getHeight() == 0) return true;
                    tree.removeOnPreDrawListener(this);
                    resultListener = null;
                    reportedTurn = turn;
                    if (Build.VERSION.SDK_INT >= 29 && isHardwareAccelerated()) {
                        tree.registerFrameCommitCallback(() -> recordFrame("voice-card-frame", turn, started));
                    } else {
                        softwareTurn = turn;
                        softwareStarted = started;
                    }
                    return true;
                }
            };
            tree.addOnPreDrawListener(resultListener);
            invalidate();
        }

        @Override protected void dispatchDraw(Canvas canvas) {
            super.dispatchDraw(canvas);
            if (softwareTurn != 0) {
                recordFrame("voice-card-drawn", softwareTurn, softwareStarted);
                softwareTurn = 0;
            }
        }

        private static void recordFrame(String stage, int turn, long started) {
            UmpListener.note("STAGE " + stage + " " + (SystemClock.uptimeMillis() - started) + " ms turn=" + turn);
        }

        void update(String name, String phase, String heard, String ans, int speechMs, String kind, String extra,
                    boolean tentative) {
            if (phase.isEmpty()) { hide(); return; }
            if ("cancel".equals(phase)) { fade(); return; }
            final boolean light = "light".equals(kind), weather = "weather".equals(kind) && !extra.isEmpty();
            final boolean simplyDone = "glyph".equals(kind) && !extra.isEmpty();
            final boolean enroll = "enroll".equals(kind) && !extra.isEmpty();
            nameView.setText(name.isEmpty() ? "Трой" : name);
            // Ear knows the voice («Трой · Зритель»): its initial pops up on the spark for a moment — once
            // per speaker while the card is up.
            final int dot = name.indexOf(" · ");
            final String who = dot >= 0 ? name.substring(dot + 3).trim() : "";
            if (!who.isEmpty() && !who.equals(speaker)) spark.badge(who.substring(0, who.offsetByCodePoints(0, 1)).toUpperCase());
            speaker = who.isEmpty() ? speaker : who;
            // A tentative wake: the card is there at once, but dim, until the PC confirms the name.
            final float alpha = tentative ? 0.5f : 1f;
            if (shown && alpha != cardAlpha) card.animate().alpha(alpha).setDuration(220).start();
            cardAlpha = alpha;
            spark.dim = tentative;

            if (enroll && !extra.equals(enrollJson)) setEnroll(extra);
            enrollView.setVisibility(enroll ? VISIBLE : GONE);
            if (!enroll) { enrollJson = ""; enrollState = ""; enrollRaw = ""; }

            String st = enroll ? enrollState : weather ? "погода"
                      : "listen".equals(phase) ? "слушаю" : "think".equals(phase) ? "думаю"
                      : "speak".equals(phase) ? "отвечает" : "error".equals(phase) ? "не получилось" : "";
            stateView.setText(st);
            stateView.setVisibility(st.isEmpty() ? GONE : VISIBLE);
            stateView.on = "think".equals(phase);
            head.setVisibility(light || simplyDone ? GONE : VISIBLE);

            // A light switched by voice: no words and no voice, a bulb that lights up or goes out.
            spark.setVisibility(light || simplyDone ? GONE : VISIBLE);
            bulb.setVisibility(light ? VISIBLE : GONE);
            if (light) bulb.set("on".equals(extra));
            // Something simply done (the player by voice, the house through an agent): the glyph is the
            // answer and the card closes round it — the text column (and the room kept for it on the
            // right) only when there is a line to show.
            glyph.setVisibility(simplyDone ? VISIBLE : GONE);
            if (simplyDone) glyph.set(extra);
            final boolean bare = simplyDone && ans.isEmpty();
            texts.setVisibility(bare ? GONE : VISIBLE);
            card.setPadding(px(26), px(24), px(bare ? 26 : 46), px(24));

            // The weather is a card, not a text: the answer is only spoken.
            if (weather && !extra.equals(weatherJson)) buildWeather(extra);
            weatherView.setVisibility(weather ? VISIBLE : GONE);
            if (!weather) weatherJson = "";

            // Listening for a follow-up after an answer (APK 93): the answer stays up under «слушаю» — it used to go
            // the moment the voice ended, leaving an empty card that Back was pressed to take away. Haiku sends no
            // answer while it listens for a command (the name alone) or once the card has folded over a film.
            final boolean listenOver = "listen".equals(phase) && !ans.isEmpty();
            boolean showHeard = !heard.isEmpty() && (!"listen".equals(phase) || listenOver) && !light && !weather && !enroll && !simplyDone;
            heardView.setText(showHeard ? "«" + heard + "»" : "");
            heardView.setVisibility(showHeard ? VISIBLE : GONE);

            boolean showAnswer = !ans.isEmpty() && !weather && !enroll
                                 && ("answer".equals(phase) || "speak".equals(phase) || listenOver
                                     || "done".equals(phase) || "error".equals(phase) || light || simplyDone);
            if (!showAnswer) {
                answerView.setVisibility(GONE);
                answer = "";
                words.clear();
                wordStarts.clear();
                revealed = 0;
                art.clear();                       // the pictures go with the answer they belong to
            } else {
                if (!ans.equals(answer)) setAnswer(ans);
                answerView.setVisibility(VISIBLE);
                int left = words.size() - revealed;
                // Paced to the voice once its length is known; whatever is left, quickly, at the end.
                if ("speak".equals(phase) && speechMs > 0 && left > 0)
                    revealEvery = Math.max(45f, speechMs * 0.9f / Math.max(1, words.size()));
                if ("done".equals(phase) || "error".equals(phase) || listenOver || light || simplyDone) revealEvery = 18f;
                final String mode = ("done".equals(phase) || "error".equals(phase) || listenOver || light || simplyDone) ? "end"
                                    : "speak".equals(phase) ? "speak" : "";
                if ("speak".equals(mode) && !"speak".equals(scrollMode)) speakFrom = SystemClock.uptimeMillis();
                scrollMode = mode;
                speakMs = speechMs;
            }
            // Recording a voice: the spark listens to the room (and to his own voice reading the prompt);
            // once a take is in, or all of them, it calms down.
            spark.mode = !enroll ? phase : ("ok".equals(enrollRaw) || "done".equals(enrollRaw)) ? "answer" : "enroll";
            show();
        }

        /**
         * Ear's ENROLL_STATE: {state: ask_name|confirm_name|say|listening|ok|retry|done|aborted (+ the TV's
         * own "starting"), step (1-based take, 0 while asking the name), total, prompt, hint, name}.
         */
        private void setEnroll(String json) {
            enrollJson = json;
            try {
                final JSONObject o = new JSONObject(json);
                final String state = o.optString("state");
                enrollRaw = state;
                final int total = Math.max(1, Math.min(12, o.optInt("total", 5)));
                final int step = Math.max(0, Math.min(total, o.optInt("step", 0)));
                final boolean done = "done".equals(state);
                // Takes already in: everything before the current one, the current one too once it is ok.
                final int taken = done ? total : "ok".equals(state) ? step : Math.max(0, step - 1);
                final int current = (!done && step >= 1 && ("say".equals(state) || "listening".equals(state)
                                     || "retry".equals(state))) ? step - 1 : -1;
                ViewGroup.LayoutParams lp = dots.getLayoutParams();
                if (lp.width != px(total * 34)) { lp.width = px(total * 34); dots.setLayoutParams(lp); }
                dots.set(total, taken, current);
                String prompt = o.optString("prompt");
                if (prompt.isEmpty()) prompt = done ? "Готово" : "starting".equals(state) ? "Запись голоса…" : "";
                if (done && !o.optString("name").isEmpty() && "Готово".equals(prompt))
                    prompt = "Готово, " + o.optString("name") + "!";
                enrollPrompt.setText(prompt);
                enrollPrompt.setVisibility(prompt.isEmpty() ? GONE : VISIBLE);
                final String hint = o.optString("hint");
                enrollHint.setText(hint);
                enrollHint.setVisibility(hint.isEmpty() ? GONE : VISIBLE);
                final int m = ("ok".equals(state) || done) ? Mark.CHECK : "retry".equals(state) ? Mark.RETRY : Mark.NONE;
                mark.setVisibility(m == Mark.NONE ? GONE : VISIBLE);
                mark.set(m);
                enrollState = "запись голоса" + (done ? " · готово"
                              : step >= 1 ? " · " + step + " из " + total : "");
            } catch (Throwable ignored) {
            }
        }

        /** The weather card: now (big), the day's range and the next 24 hours in 3-hour steps. */
        private void buildWeather(String json) {
            weatherJson = json;
            weatherView.removeAllViews();
            try {
                final JSONObject o = new JSONObject(json);
                LinearLayout top = new LinearLayout(ctx);
                top.setOrientation(LinearLayout.HORIZONTAL);
                top.setGravity(Gravity.CENTER_VERTICAL);
                TextView icon = label(ctx, 92, INK, Typeface.DEFAULT);
                icon.setText(o.optString("e"));
                top.addView(icon);
                TextView temp = label(ctx, 96, INK, Typeface.create("sans-serif-light", Typeface.NORMAL));
                temp.setText(signed(o.optInt("t")) + "°");
                LinearLayout.LayoutParams tp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                        ViewGroup.LayoutParams.WRAP_CONTENT);
                tp.leftMargin = px(20);
                top.addView(temp, tp);
                LinearLayout col = new LinearLayout(ctx);
                col.setOrientation(LinearLayout.VERTICAL);
                TextView cond = label(ctx, 32, INK, Typeface.create("sans-serif-medium", Typeface.NORMAL));
                cond.setText(o.optString("c"));
                col.addView(cond);
                TextView sub = label(ctx, 22, MUTED, Typeface.create("sans-serif", Typeface.NORMAL));
                String range = o.has("hi") ? " · " + o.optString("day", "сегодня") + " " + signed(o.optInt("lo")) + "…"
                                             + signed(o.optInt("hi")) + "°" : "";
                sub.setText(o.optString("city") + range);
                LinearLayout.LayoutParams sp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                        ViewGroup.LayoutParams.WRAP_CONTENT);
                sp.topMargin = px(6);
                col.addView(sub, sp);
                LinearLayout.LayoutParams cp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                        ViewGroup.LayoutParams.WRAP_CONTENT);
                cp.leftMargin = px(30);
                top.addView(col, cp);
                weatherView.addView(top);

                JSONArray hours = o.optJSONArray("hours");
                if (hours != null && hours.length() > 0) {
                    LinearLayout row = new LinearLayout(ctx);
                    row.setOrientation(LinearLayout.HORIZONTAL);
                    for (int i = 0; i < hours.length(); i++) {
                        JSONObject h = hours.getJSONObject(i);
                        LinearLayout cell = new LinearLayout(ctx);
                        cell.setOrientation(LinearLayout.VERTICAL);
                        cell.setGravity(Gravity.CENTER_HORIZONTAL);
                        TextView at = label(ctx, 20, MUTED, Typeface.create("sans-serif", Typeface.NORMAL));
                        at.setText(h.optString("h"));
                        cell.addView(at);
                        TextView e = label(ctx, 36, INK, Typeface.DEFAULT);
                        e.setText(h.optString("e"));
                        LinearLayout.LayoutParams ep = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                                ViewGroup.LayoutParams.WRAP_CONTENT);
                        ep.topMargin = px(6);
                        cell.addView(e, ep);
                        TextView t = label(ctx, 24, INK, Typeface.create("sans-serif-medium", Typeface.NORMAL));
                        t.setText(signed(h.optInt("t")) + "°");
                        LinearLayout.LayoutParams ttp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                                ViewGroup.LayoutParams.WRAP_CONTENT);
                        ttp.topMargin = px(4);
                        cell.addView(t, ttp);
                        row.addView(cell, new LinearLayout.LayoutParams(px(104), ViewGroup.LayoutParams.WRAP_CONTENT));
                    }
                    LinearLayout.LayoutParams rp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                            ViewGroup.LayoutParams.WRAP_CONTENT);
                    rp.topMargin = px(22);
                    weatherView.addView(row, rp);
                }
            } catch (Throwable ignored) {
            }
        }

        private void setAnswer(String ans) {
            answer = ans;
            words.clear();
            wordStarts.clear();
            art.clear();
            revealed = 0;
            revealAcc = 0f;
            revealEvery = 55f;
            SpannableString s = new SpannableString(ans);
            int i = 0, n = ans.length();
            while (i < n) {
                while (i < n && Character.isWhitespace(ans.charAt(i))) i++;
                int j = i;
                while (j < n && !Character.isWhitespace(ans.charAt(j))) j++;
                if (j > i) {
                    WordAlpha w = new WordAlpha();
                    s.setSpan(w, i, j, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
                    words.add(w);
                    wordStarts.add(i);
                }
                i = j;
            }
            // The whole text is laid out at once (invisible), so the card takes its final size in one
            // smooth step and the words then appear in place instead of reflowing.
            answerView.setText(s, TextView.BufferType.SPANNABLE);
            scrollY = 0f;
            answerView.scrollTo(0, 0);
        }

        /** UmpTroy.art(): begin / frames / end for the pictures of the answer on the card. */
        void art(String json) {
            final JSONObject o;
            try {
                o = new JSONObject(json);
            } catch (Throwable e) {
                return;
            }
            final String op = o.optString("op"), req = o.optString("req");
            if ("begin".equals(op)) { art.begin(req); return; }
            if ("end".equals(op)) { art.clear(); return; }
            if (!"frames".equals(op) || req.isEmpty() || !req.equals(art.req)) return;
            final JSONArray fr = o.optJSONArray("frames");
            if (fr == null) return;
            for (int k = 0; k < fr.length(); k++) {
                final JSONObject f = fr.optJSONObject(k);
                if (f == null) continue;
                art.add(f.optInt("i"), f.optInt("from"), f.optString("vb"), f.optString("add"), f.optBoolean("done"));
            }
        }

        /** The word being said: as scrollTick, the playback's share of the speech as the same share of the text. */
        private int spokenWord() {
            final int n = answer.length();
            if (n == 0 || wordStarts.isEmpty()) return -1;
            float at = 0f;
            if ("end".equals(scrollMode)) {
                at = n;
            } else if ("speak".equals(scrollMode) && speakMs > 0) {
                int pos = UmpTroy.voicePosMs;
                if (pos < 0) pos = (int) (SystemClock.uptimeMillis() - speakFrom);
                at = clamp01(pos / (float) speakMs) * n;
            }
            int w = 0;
            for (int k = 1; k < wordStarts.size() && wordStarts.get(k) <= at; k++) w = k;
            return w;
        }

        /**
         * A long answer under the voice: the point being said (its share of the text, as the playback's share
         * of the speech — or of the time since it started, without a position) is kept a line and a half below
         * the window's top, moving smoothly through each line; the last lines once the voice is over.
         */
        private void scrollTick(float dt) {
            final Layout l = answerView.getLayout();
            if (l == null || answerView.getHeight() <= 0) return;
            final int box = answerView.getHeight() - answerView.getTotalPaddingTop() - answerView.getTotalPaddingBottom();
            final int max = l.getHeight() - box;
            float target = 0f;
            if (max > 0 && "end".equals(scrollMode)) {
                target = max;
            } else if (max > 0 && "speak".equals(scrollMode) && speakMs > 0) {
                int pos = UmpTroy.voicePosMs;
                if (pos < 0) pos = (int) (SystemClock.uptimeMillis() - speakFrom);
                final int n = answer.length();
                final float at = clamp01(pos / (float) speakMs) * n;
                final int line = l.getLineForOffset(Math.max(0, Math.min(n - 1, (int) at)));
                final int ls = l.getLineStart(line), le = l.getLineEnd(line);
                final float top = l.getLineTop(line), lh = l.getLineBottom(line) - top;
                final float y = top + (le > ls ? clamp01((at - ls) / (le - ls)) : 0f) * lh;
                target = Math.max(0f, Math.min(max, y - 1.5f * lh));
            }
            if (scrollY == target) return;
            scrollY += (target - scrollY) * (1f - (float) Math.exp(-dt / 220f));
            if (Math.abs(target - scrollY) < 0.5f) scrollY = target;
            answerView.scrollTo(0, Math.round(scrollY));
        }

        private void show() {
            if (!shown) {
                shown = true;
                setVisibility(VISIBLE);
                bringToFront();
                card.animate().cancel();
                card.setAlpha(0f);
                card.setTranslationY(px(36));
                card.setScaleX(0.94f);
                card.setScaleY(0.94f);
                card.animate().alpha(cardAlpha).translationY(0f).scaleX(1f).scaleY(1f).setDuration(460)
                    .setInterpolator(new OvershootInterpolator(1.05f)).setListener(null).start();
                spark.appear();
            }
            if (!running) {
                running = true;
                last = 0;
                Choreographer.getInstance().postFrameCallback(this);
            }
        }

        private void hideImmediately() {
            if (getVisibility() == GONE) return;
            shown = running = false;
            speaker = "";
            card.animate().setListener(null).cancel();
            Choreographer.getInstance().removeFrameCallback(this);
            observeResult(0, 0);
            art.clear();
            setVisibility(GONE);
        }

        private void hide() {
            if (!shown) return;
            shown = false;
            speaker = "";
            art.clear();
            card.animate().cancel();
            card.animate().alpha(0f).translationY(px(22)).scaleX(0.97f).scaleY(0.97f).setDuration(300)
                .setInterpolator(new DecelerateInterpolator())
                .setListener(new AnimatorListenerAdapter() {
                    @Override public void onAnimationEnd(Animator a) {
                        if (!shown) {
                            setVisibility(GONE);
                            running = false;
                        }
                    }
                }).start();
        }

        /** The PC took the name back: the card just fades where it is — no drop, no word. */
        private void fade() {
            if (!shown) return;
            shown = false;
            speaker = "";
            art.clear();
            card.animate().cancel();
            card.animate().alpha(0f).setDuration(650).setInterpolator(new DecelerateInterpolator())
                .setListener(new AnimatorListenerAdapter() {
                    @Override public void onAnimationEnd(Animator a) {
                        if (!shown) {
                            setVisibility(GONE);
                            running = false;
                        }
                    }
                }).start();
        }

        @Override public void doFrame(long frameTimeNanos) {
            if (!running) return;
            long now = frameTimeNanos / 1000000L;
            float dt = last == 0 ? 16f : Math.min(64f, now - last);
            last = now;
            int n = words.size();
            if (n > 0 && answerView.getVisibility() == VISIBLE) {
                if (revealed < n) {
                    revealAcc += dt;
                    while (revealAcc >= revealEvery && revealed < n) {
                        revealAcc -= revealEvery;
                        revealed++;
                    }
                }
                boolean dirty = false;
                for (int i = 0; i < revealed; i++) {
                    WordAlpha w = words.get(i);
                    if (w.a < 1f) {
                        w.a = Math.min(1f, w.a + dt / 320f);
                        dirty = true;
                    }
                }
                if (dirty) answerView.invalidate();
                scrollTick(dt);
            }
            if (art.active()) {
                art.follow(spokenWord());
                // Just above the card, whatever its height does: its bottom edge sits on the card's bottom margin.
                art.setTranslationY(card.getTranslationY() - card.getHeight() - px(22));
            }
            if (stateView.on) stateView.invalidate();
            if (bulb.getVisibility() == VISIBLE) bulb.tick(dt);
            else if (glyph.getVisibility() == VISIBLE) glyph.tick(dt);
            else spark.tick(dt);
            if (enrollView.getVisibility() == VISIBLE) {
                dots.tick(dt);
                if (mark.getVisibility() == VISIBLE) mark.tick(dt);
            }
            Choreographer.getInstance().postFrameCallback(this);
        }
    }

    /**
     * Claude's pictures for the answer (APK 75, tools/troy_show/troy_art.py): frames of flat shapes (ArtSvg) that
     * arrive a few at a time while the PC draws them. The frame of the part being said is on; its shapes appear
     * one after another as if drawn — a line runs along its length, a fill swells in — and the frame before it
     * fades away underneath. The panel comes up with the first frame and goes with the answer.
     */
    static final class ArtView extends View {
        static final int W = 680, H = 440;                  // 1080p pixels, like the card's own sizes
        private static final long STROKE_MS = 460, FILL_MS = 300, GAP_MS = 120, SHOW_GAP_MS = 70, FADE_MS = 360;
        private static final Typeface PLAIN = Typeface.create("sans-serif", Typeface.NORMAL);
        private static final Typeface BOLD = Typeface.create("sans-serif-medium", Typeface.NORMAL);

        private static final class Op {
            final ArtSvg.Shape s;
            final Path path = new Path();
            final Matrix m = new Matrix();
            final RectF box = new RectF();
            long at = -1;                                    // when it starts to appear (uptime ms); -1: not yet

            Op(ArtSvg.Shape s) {
                this.s = s;
                int j = 0;
                for (int i = 0; i < s.nOps; i++) {
                    switch (s.ops[i]) {
                        case ArtSvg.MOVE: path.moveTo(s.pts[j], s.pts[j + 1]); j += 2; break;
                        case ArtSvg.LINE: path.lineTo(s.pts[j], s.pts[j + 1]); j += 2; break;
                        case ArtSvg.CUBIC:
                            path.cubicTo(s.pts[j], s.pts[j + 1], s.pts[j + 2], s.pts[j + 3], s.pts[j + 4], s.pts[j + 5]);
                            j += 6;
                            break;
                        default: path.close();
                    }
                }
                m.setValues(new float[] {s.m[0], s.m[2], s.m[4], s.m[1], s.m[3], s.m[5], 0f, 0f, 1f});
                path.computeBounds(box, true);
            }
        }

        private static final class Frame {
            int from;
            float vx, vy, vw = 320f, vh = 200f;
            final ArrayList<Op> ops = new ArrayList<>();
        }

        String req = "";
        private final float u;
        private final SparseArray<Frame> frames = new SparseArray<>();
        private int current = -1, previous = -1;
        private long switchedAt, nextAt;                     // when the frame changed; when the next shape may start
        private boolean up;                                  // the panel is (coming) up
        private final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint line = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint text = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Path seg = new Path();
        private final PathMeasure pm = new PathMeasure();

        ArtView(Context c, float u) {
            super(c);
            this.u = u;
            setFocusable(false);
            setClickable(false);
            line.setStyle(Paint.Style.STROKE);
        }

        boolean active() { return !req.isEmpty(); }

        void begin(String r) {
            clear();
            req = r == null ? "" : r;
        }

        void clear() {
            req = "";
            frames.clear();
            current = previous = -1;
            if (up) {
                up = false;
                animate().cancel();
                animate().alpha(0f).setDuration(260).setInterpolator(new DecelerateInterpolator())
                    .setListener(new AnimatorListenerAdapter() {
                        @Override public void onAnimationEnd(Animator a) {
                            if (!up) setVisibility(GONE);
                        }
                    }).start();
            }
            invalidate();
        }

        void add(int i, int from, String vb, String add, boolean done) {
            Frame f = frames.get(i);
            if (f == null) {
                f = new Frame();
                f.from = from;
                frames.put(i, f);
            }
            if (vb != null && !vb.isEmpty()) {
                final String[] p = vb.trim().split("[\\s,]+");
                try {
                    if (p.length == 4 && Float.parseFloat(p[2]) > 0f && Float.parseFloat(p[3]) > 0f) {
                        f.vx = Float.parseFloat(p[0]);
                        f.vy = Float.parseFloat(p[1]);
                        f.vw = Float.parseFloat(p[2]);
                        f.vh = Float.parseFloat(p[3]);
                    }
                } catch (NumberFormatException ignored) {
                }
            }
            if (add == null || add.isEmpty()) return;
            final long now = SystemClock.uptimeMillis();
            for (ArtSvg.Shape s : ArtSvg.parse(add)) {
                final Op o = new Op(s);
                if (i == current) {                          // drawn on the frame being looked at, one after another
                    nextAt = Math.max(now, nextAt);
                    o.at = nextAt;
                    nextAt += GAP_MS;
                }
                f.ops.add(o);
            }
            invalidate();
        }

        /** The frame for the word being said: the latest that starts at or before it and has a shape already. */
        void follow(int word) {
            if (word < 0) return;
            int pick = -1, pickFrom = -1;
            for (int k = 0; k < frames.size(); k++) {
                final Frame f = frames.valueAt(k);
                if (f.from <= word && !f.ops.isEmpty() && f.from >= pickFrom) {
                    pick = frames.keyAt(k);
                    pickFrom = f.from;
                }
            }
            if (pick < 0 || pick == current) return;
            final long now = SystemClock.uptimeMillis();
            previous = current;
            current = pick;
            switchedAt = now;
            // What it has so far is drawn now, a little faster than shapes come in from the PC.
            nextAt = now + (previous >= 0 ? FADE_MS / 3 : 0);
            for (Op o : frames.get(pick).ops) {
                if (o.at < 0) {
                    o.at = nextAt;
                    nextAt += SHOW_GAP_MS;
                }
            }
            if (!up) {
                up = true;
                animate().cancel();
                setVisibility(VISIBLE);
                setAlpha(0f);
                setScaleX(0.96f);
                setScaleY(0.96f);
                animate().alpha(1f).scaleX(1f).scaleY(1f).setDuration(380)
                    .setInterpolator(new DecelerateInterpolator()).setListener(null).start();
            }
            invalidate();
        }

        @Override protected void onDraw(Canvas c) {
            final long now = SystemClock.uptimeMillis();
            boolean more = false;
            final Frame prev = previous >= 0 ? frames.get(previous) : null;
            final float fp = clamp01((now - switchedAt) / (float) FADE_MS);
            if (prev != null && fp < 1f) {
                drawFrame(c, prev, 1f - fp, now, true);
                more = true;
            }
            final Frame cur = current >= 0 ? frames.get(current) : null;
            if (cur != null && drawFrame(c, cur, 1f, now, false)) more = true;
            if (more) postInvalidateOnAnimation();
        }

        /** True while something in it is still being drawn. whole: every shape as it ends (the frame leaving). */
        private boolean drawFrame(Canvas c, Frame f, float alpha, long now, boolean whole) {
            final float pad = 22 * u, aw = getWidth() - 2 * pad, ah = getHeight() - 2 * pad;
            if (aw <= 0f || ah <= 0f) return false;
            final float k = Math.min(aw / f.vw, ah / f.vh);
            boolean more = false;
            c.save();
            c.translate(pad + (aw - f.vw * k) / 2f, pad + (ah - f.vh * k) / 2f);
            c.scale(k, k);
            c.translate(-f.vx, -f.vy);
            for (Op o : f.ops) {
                if (!whole && (o.at < 0 || now < o.at)) {
                    if (o.at >= 0) more = true;
                    continue;
                }
                final float t = whole ? 1e9f : now - o.at;
                if (t < STROKE_MS + FILL_MS) more = true;
                drawOp(c, o, t, alpha);
            }
            c.restore();
            return more;
        }

        private void drawOp(Canvas c, Op o, float t, float alpha) {
            final ArtSvg.Shape s = o.s;
            final float a = alpha * s.opacity;
            c.save();
            c.concat(o.m);
            if (s.isText()) {
                final float p = ease(clamp01(t / FILL_MS));
                final int col = s.fill == 0 ? INK : s.fill;
                text.setColor(col);
                text.setAlpha(Math.round((col >>> 24) * a * p));
                text.setTextSize(s.size);
                text.setTypeface(s.bold ? BOLD : PLAIN);
                text.setTextAlign(s.anchor == 1 ? Paint.Align.CENTER : s.anchor == 2 ? Paint.Align.RIGHT : Paint.Align.LEFT);
                c.drawText(s.text, s.x, s.y, text);
                c.restore();
                return;
            }
            final boolean stroked = s.stroke != 0;
            if (s.fill != 0) {
                // A fill swells in; under an outline it waits a moment for the line to start round it.
                final float p = ease(clamp01((t - (stroked ? STROKE_MS * 0.3f : 0f)) / FILL_MS));
                if (p > 0f) {
                    fill.setColor(s.fill);
                    fill.setAlpha(Math.round((s.fill >>> 24) * a * p));
                    if (p < 1f) {
                        final float sc = 0.86f + 0.14f * p;
                        c.save();
                        c.scale(sc, sc, o.box.centerX(), o.box.centerY());
                        c.drawPath(o.path, fill);
                        c.restore();
                    } else {
                        c.drawPath(o.path, fill);
                    }
                }
            }
            if (stroked) {
                final float p = ease(clamp01(t / STROKE_MS));
                line.setColor(s.stroke);
                line.setAlpha(Math.round((s.stroke >>> 24) * a));
                line.setStrokeWidth(s.strokeWidth);
                line.setStrokeCap(s.cap == 1 ? Paint.Cap.ROUND : s.cap == 2 ? Paint.Cap.SQUARE : Paint.Cap.BUTT);
                line.setStrokeJoin(s.join == 1 ? Paint.Join.ROUND : s.join == 2 ? Paint.Join.BEVEL : Paint.Join.MITER);
                if (p >= 1f) {
                    c.drawPath(o.path, line);
                } else if (p > 0f) {
                    // The line runs along every piece of the outline at once, as a pen would draw it.
                    pm.setPath(o.path, false);
                    do {
                        seg.reset();
                        pm.getSegment(0f, pm.getLength() * p, seg, true);
                        c.drawPath(seg, line);
                    } while (pm.nextContour());
                }
            }
            c.restore();
        }

        private static float ease(float x) { return 1f - (1f - x) * (1f - x) * (1f - x); }
    }

    /**
     * A light bulb switching: «on» — the glass warms from grey to gold, a glow swells behind it and rays
     * spring out one after another; «off» — the same, backwards. 0.8 s, eased.
     */
    static final class Bulb extends View {
        private static final int GLASS_OFF = 0xFF4E4A45, GLASS_ON = 0xFFFFD36B, WARM = 0xFFFFC24D;
        private final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint stroke = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Glow glow = new Glow();
        private boolean on;
        private float k = 1f, t;                 // k: progress of the switch, 0..1

        Bulb(Context c) {
            super(c);
            stroke.setStyle(Paint.Style.STROKE);
            stroke.setStrokeCap(Paint.Cap.ROUND);
        }

        void set(boolean nowOn) {
            if (nowOn == on && k < 1f) return;  // the same switch already playing
            on = nowOn;
            k = 0f;
            invalidate();
        }

        void tick(float dtMs) {
            t += dtMs / 1000f;
            final boolean switching = k < 1f;
            if (switching) k = Math.min(1f, k + dtMs / 800f);
            // A bulb that has gone out is a still picture: no need to draw it again 60 times a second. Lit, it breathes.
            if (switching || on) invalidate();
        }

        @Override protected void onDraw(Canvas c) {
            final float w = getWidth(), h = getHeight();
            final float e = 1f - (1f - k) * (1f - k) * (1f - k);          // ease-out
            final float lvl = on ? e : 1f - e;                              // how lit, 0..1
            final float cx = w / 2f, r = Math.min(w, h) * 0.24f, cy = h * 0.42f;
            if (lvl > 0.01f) {
                final float breath = on && k >= 1f ? 0.06f * (float) Math.sin(t * 2.4f) : 0f;
                glow.draw(c, cx, cy, r * 2.1f, WARM, 0.55f * lvl + breath);
                stroke.setColor(withAlpha(WARM, lvl));
                stroke.setStrokeWidth(r * 0.13f);
                for (int i = 0; i < 8; i++) {                               // rays, one after another
                    final float ri = clamp01(lvl * 1.6f - i * 0.075f);
                    if (ri <= 0f) continue;
                    final double a = Math.toRadians(-90 + i * 45);
                    final float r0 = r * 1.35f, r1 = r0 + r * 0.55f * backOut(ri);
                    c.drawLine(cx + (float) Math.cos(a) * r0, cy + (float) Math.sin(a) * r0,
                               cx + (float) Math.cos(a) * r1, cy + (float) Math.sin(a) * r1, stroke);
                }
            }
            fill.setColor(blend(GLASS_OFF, GLASS_ON, lvl));                 // the glass
            c.drawCircle(cx, cy, r, fill);
            final float nw = r * 0.95f, ny = cy + r * 0.78f;                // neck and screw base
            fill.setColor(blend(GLASS_OFF, 0xFFE8B84A, lvl * 0.7f));
            c.drawRect(cx - nw / 2f, ny - r * 0.1f, cx + nw / 2f, ny + r * 0.32f, fill);
            fill.setColor(0xFF8D877F);
            for (int i = 0; i < 3; i++) {
                final float y = ny + r * 0.42f + i * r * 0.2f;
                c.drawRoundRect(cx - nw * 0.48f, y, cx + nw * 0.48f, y + r * 0.13f, r * 0.06f, r * 0.06f, fill);
            }
            fill.setColor(withAlpha(0xFFFFFFFF, 0.28f + 0.2f * lvl));      // glint
            c.drawCircle(cx - r * 0.38f, cy - r * 0.38f, r * 0.17f, fill);
        }
    }

    /**
     * The enrollment progress: one dot per take. Takes already in are filled, the one being recorded is a
     * ring that breathes, the rest are faint. A dot that has just been filled pops in.
     */
    static final class Dots extends View {
        private final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final float u;
        private int total = 5, taken, current = -1;
        private float t, pop = 1f;

        Dots(Context c, float unit) { super(c); u = unit; }

        void set(int n, int done, int cur) {
            if (done > taken) pop = 0f;
            total = n;
            taken = done;
            current = cur;
            invalidate();
        }

        void tick(float dtMs) {
            t += dtMs / 1000f;
            if (pop < 1f) pop = Math.min(1f, pop + dtMs / 380f);
            invalidate();
        }

        @Override protected void onDraw(Canvas c) {
            final float h = getHeight(), step = 34 * u, r = 9 * u, cy = h / 2f;
            for (int i = 0; i < total; i++) {
                final float cx = step * i + step / 2f;
                if (i < taken) {
                    final float s = i == taken - 1 ? backOut(pop) : 1f;
                    p.setStyle(Paint.Style.FILL);
                    p.setColor(ACCENT);
                    c.drawCircle(cx, cy, r * s, p);
                } else if (i == current) {
                    final float b = 0.5f + 0.5f * (float) Math.sin(t * 4.2f);
                    p.setStyle(Paint.Style.FILL);
                    p.setColor(withAlpha(ACCENT, 0.18f + 0.22f * b));
                    c.drawCircle(cx, cy, r * (1.05f + 0.25f * b), p);
                    p.setStyle(Paint.Style.STROKE);
                    p.setStrokeWidth(2.5f * u);
                    p.setColor(ACCENT);
                    c.drawCircle(cx, cy, r, p);
                } else {
                    p.setStyle(Paint.Style.FILL);
                    p.setColor(0x33FFFFFF);
                    c.drawCircle(cx, cy, r * 0.8f, p);
                }
            }
        }
    }

    /** ✓ (a take is in / all done) or ↻ (once more), drawn rather than typed: no font to depend on. */
    static final class Mark extends View {
        static final int NONE = 0, CHECK = 1, RETRY = 2;
        private final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
        private int kind = NONE;
        private float k = 1f;                    // appear progress 0..1

        Mark(Context c) {
            super(c);
            p.setStyle(Paint.Style.STROKE);
            p.setStrokeCap(Paint.Cap.ROUND);
            p.setStrokeJoin(Paint.Join.ROUND);
        }

        void set(int m) {
            if (m != kind) k = 0f;
            kind = m;
            invalidate();
        }

        void tick(float dtMs) {
            if (k < 1f) { k = Math.min(1f, k + dtMs / 420f); invalidate(); }
        }

        @Override protected void onDraw(Canvas c) {
            if (kind == NONE) return;
            final float w = getWidth(), h = getHeight(), s = Math.min(w, h);
            final float e = 1f - (1f - k) * (1f - k);
            final int col = kind == CHECK ? OK_GREEN : ACCENT;
            p.setStyle(Paint.Style.FILL);
            p.setColor(withAlpha(col, 0.16f * e));
            c.drawCircle(w / 2f, h / 2f, s * 0.48f * backOut(k), p);
            p.setStyle(Paint.Style.STROKE);
            p.setStrokeWidth(s * 0.09f);
            p.setColor(withAlpha(col, e));
            if (kind == CHECK) {                 // the stroke is drawn on, left to right
                final float x0 = w * 0.29f, y0 = h * 0.52f, x1 = w * 0.44f, y1 = h * 0.67f, x2 = w * 0.72f, y2 = h * 0.36f;
                final float a = clamp01(e * 2f), b = clamp01(e * 2f - 1f);
                c.drawLine(x0, y0, x0 + (x1 - x0) * a, y0 + (y1 - y0) * a, p);
                if (b > 0f) c.drawLine(x1, y1, x1 + (x2 - x1) * b, y1 + (y2 - y1) * b, p);
            } else {                             // an open circle with an arrowhead, turning in
                final float r = s * 0.27f, cx = w / 2f, cy = h / 2f;
                c.save();
                c.rotate(-90f * (1f - e), cx, cy);
                c.drawArc(cx - r, cy - r, cx + r, cy + r, -60f, 290f, false, p);
                // The arrowhead at the end of the clockwise sweep, its wings folded back along the tangent.
                final double th = Math.toRadians(230f);
                final float tx = cx + (float) Math.cos(th) * r, ty = cy + (float) Math.sin(th) * r;
                final double fwd = Math.atan2(Math.cos(th), -Math.sin(th));
                final float wing = s * 0.13f;
                for (int sg = -1; sg <= 1; sg += 2) {
                    final double wa = fwd + Math.PI + sg * Math.toRadians(38);
                    c.drawLine(tx, ty, tx + (float) Math.cos(wa) * wing, ty + (float) Math.sin(wa) * wing, p);
                }
                c.restore();
            }
        }
    }

    /** One word of the answer: its opacity, eased in as it appears. */
    static final class WordAlpha extends CharacterStyle implements UpdateAppearance {
        float a;
        @Override public void updateDrawState(TextPaint tp) {
            float e = 1f - (1f - a) * (1f - a);
            tp.setAlpha(Math.round(tp.getAlpha() * e));
        }
    }

    /**
     * «думаю» with a light running through it. The light is one gradient for the view's width, centred on 0 and
     * moved to x by its local matrix — not a new LinearGradient (and its arrays) every frame (perf audit P10).
     */
    static final class Shimmer extends TextView {
        boolean on;
        private LinearGradient light;
        private float lightW = -1f;
        private final Matrix lightAt = new Matrix();
        Shimmer(Context c) { super(c); }
        @Override protected void onDraw(Canvas canvas) {
            if (on && getWidth() > 0) {
                float w = getWidth();
                float t = (SystemClock.uptimeMillis() % 1700) / 1700f;
                float x = -w * 0.7f + t * w * 2.4f;
                if (w != lightW) {
                    lightW = w;
                    light = new LinearGradient(-w * 0.45f, 0, w * 0.45f, 0,
                            new int[] { MUTED, INK, MUTED }, new float[] { 0f, 0.5f, 1f }, Shader.TileMode.CLAMP);
                }
                lightAt.setTranslate(x, 0f);
                light.setLocalMatrix(lightAt);
                getPaint().setShader(light);
            } else {
                getPaint().setShader(null);
            }
            super.onDraw(canvas);
        }
    }

    /**
     * The spark: twelve rounded rays of slightly different length, angle and weight around a common
     * centre, over a soft glow. Each phase moves it differently (see tick); lengths follow their
     * targets smoothly, so switching phases never jumps.
     */
    static final class Spark extends View {
        private static final int N = 12;
        private static final float[] ANG = new float[N];
        private static final float[] PH = new float[N];
        private static final float[] LEN = { 1.00f, .80f, .93f, .72f, .97f, .83f, .90f, .76f, 1.00f, .84f, .92f, .78f };
        private static final float[] W = { .17f, .15f, .165f, .14f, .17f, .15f, .16f, .145f, .17f, .155f, .16f, .15f };
        static {
            final int[] jitter = { 0, 4, -3, 2, -4, 3, -2, 4, -3, 1, -1, 3 };
            for (int i = 0; i < N; i++) {
                ANG[i] = i * 30f + jitter[i];
                PH[i] = i * 2.39996f;      // golden angle: neighbours never move together
            }
        }

        String mode = "";
        boolean dim;                     // a tentative wake: fainter rays and glow
        private final float[] len = new float[N];
        private final Paint ray = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Glow halo = new Glow();
        private final Paint chip = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint letter = new Paint(Paint.ANTI_ALIAS_FLAG);
        private float t, rot, spin, lvl, grow, err, dimK;
        // The speaker's initial (Трой Ear knows the voice): a little round badge that pops up on the
        // spark's corner, stays a second and goes. badgeT: seconds since it popped, −1 = none.
        private String badge = "";
        private float badgeT = -1f;
        private static final float BADGE_IN = 0.35f, BADGE_HOLD = 1.6f, BADGE_OUT = 0.3f;

        Spark(Context c) {
            super(c);
            ray.setStyle(Paint.Style.STROKE);
            ray.setStrokeCap(Paint.Cap.ROUND);
            letter.setTextAlign(Paint.Align.CENTER);
            letter.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
            letter.setColor(0xFF262624);
        }

        void badge(String initial) {
            badge = initial;
            badgeT = 0f;
            invalidate();
        }

        void appear() {
            grow = 0f;
            for (int i = 0; i < N; i++) len[i] = 0f;
        }

        void tick(float dtMs) {
            final float dt = dtMs / 1000f;
            t += dt;
            if (badgeT >= 0f) {
                badgeT += dt;
                if (badgeT > BADGE_IN + BADGE_HOLD + BADGE_OUT) badgeT = -1f;
            }
            // "enroll" listens like "listen", and follows his own voice too while he reads the prompt.
            final boolean enroll = "enroll".equals(mode);
            final boolean listen = "listen".equals(mode) || enroll, think = "think".equals(mode),
                    answer = "answer".equals(mode), speak = "speak".equals(mode), error = "error".equals(mode);
            final float target = speak ? voiceLevel : enroll ? Math.max(micLevel, voiceLevel) : listen ? micLevel : 0f;
            lvl += (target - lvl) * Math.min(1f, dt * (target > lvl ? 16f : 5f));
            final float speed = think ? 100f : answer ? 42f : speak ? 16f : listen ? 10f : 5f;   // degrees a second
            spin += (speed - spin) * Math.min(1f, dt * 2.5f);
            rot = (rot + spin * dt) % 360f;
            grow = Math.min(1f, grow + dt / 0.6f);
            err += ((error ? 1f : 0f) - err) * Math.min(1f, dt * 4f);
            dimK += ((dim ? 1f : 0f) - dimK) * Math.min(1f, dt * 6f);
            for (int i = 0; i < N; i++) {
                float k;
                if (think)       // a wave running round the spark
                    k = 0.68f + 0.32f * (0.5f + 0.5f * (float) Math.sin(t * 5.4f - i * 0.95f));
                else if (answer)
                    k = 0.82f + 0.14f * (0.5f + 0.5f * (float) Math.sin(t * 3.0f - i * 0.8f));
                else if (speak)  // the voice pushes the rays out
                    k = 0.78f + 0.05f * (float) Math.sin(t * 2.2f + PH[i])
                        + 0.44f * lvl * (0.75f + 0.25f * (float) Math.sin(t * 13f + PH[i]));
                else if (listen) // slow breath, and the room's voice on top of it
                    k = 0.86f + 0.07f * (float) Math.sin(t * 2.4f + PH[i])
                        + 0.36f * lvl * (0.7f + 0.3f * (float) Math.sin(t * 9f + PH[i]));
                else if (error)
                    k = 0.62f;
                else
                    k = 0.92f + 0.03f * (float) Math.sin(t * 1.6f + PH[i]);
                final float e = backOut(clamp01(grow * 1.7f - i * 0.055f));
                final float want = LEN[i] * k * e;
                len[i] += (want - len[i]) * Math.min(1f, dt * 14f);
            }
            invalidate();
        }

        @Override protected void onDraw(Canvas c) {
            final float cx = getWidth() / 2f, cy = getHeight() / 2f;
            final float r = Math.min(cx, cy) * 0.72f;
            final int col = blend(ACCENT, ACCENT_ERROR, err);
            float glow = 0.12f + 0.30f * lvl;
            if ("think".equals(mode)) glow += 0.10f * (0.5f + 0.5f * (float) Math.sin(t * 4f));
            glow *= 1f - 0.6f * dimK;
            final float hr = Math.min(cx, cy) * 0.98f;
            halo.draw(c, cx, cy, hr, col, glow);
            ray.setColor(withAlpha(col, 1f - 0.45f * dimK));
            for (int i = 0; i < N; i++) {
                final float l = r * len[i];
                if (l < r * 0.08f) continue;
                final double a = Math.toRadians(rot + ANG[i]);
                final float cos = (float) Math.cos(a), sin = (float) Math.sin(a);
                final float r0 = r * 0.05f;
                ray.setStrokeWidth(r * W[i]);
                c.drawLine(cx + cos * r0, cy + sin * r0, cx + cos * l, cy + sin * l, ray);
            }
            if (badgeT >= 0f && !badge.isEmpty()) {     // the speaker's initial, on the lower right
                final float k = badgeT < BADGE_IN ? backOut(badgeT / BADGE_IN)
                              : badgeT < BADGE_IN + BADGE_HOLD ? 1f
                              : 1f - clamp01((badgeT - BADGE_IN - BADGE_HOLD) / BADGE_OUT);
                if (k > 0.01f) {
                    final float br = Math.min(cx, cy) * 0.36f * k;
                    final float bx = cx + r * 0.72f, by = cy + r * 0.72f;
                    chip.setColor(0xFF262624);                   // a ring of the card's colour round it
                    c.drawCircle(bx, by, br * 1.16f, chip);
                    chip.setColor(INK);
                    c.drawCircle(bx, by, br, chip);
                    letter.setTextSize(br * 1.25f);
                    c.drawText(badge, bx, by + br * 0.44f, letter);
                }
            }
        }
    }
}
