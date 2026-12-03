package org.umediaplus;

import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * Трой's pictures (APK 75): the SVG that tools/troy_show/troy_art.py streams to the card shape by shape. Only
 * what its prompt allows is drawn — g, path, circle, ellipse, rect, line, polyline, polygon and text; fill and
 * stroke with their opacities, stroke-width, line caps and joins, opacity, font size, anchor and weight;
 * translate / rotate / scale / matrix / skew transforms; the same properties in a style attribute. Anything else
 * (defs, gradients, use, images) is skipped with its content.
 *
 * No android.* here: every shape's outline is MOVE / LINE / CUBIC / CLOSE commands in its own user space, with
 * its transform kept beside it as a matrix, so the panel (UmpTroy.ArtView) and a desktop check draw the same
 * shapes. Arcs and quadratics become cubics on the way in.
 */
final class ArtSvg {
    static final byte MOVE = 0, LINE = 1, CUBIC = 2, CLOSE = 3;

    static final class Shape {
        byte[] ops = new byte[16];
        float[] pts = new float[64];
        int nOps, nPts;
        /** a b c d e f: x' = a·x + c·y + e, y' = b·x + d·y + f. */
        float[] m = {1, 0, 0, 1, 0, 0};
        int fill;              // ARGB with fill-opacity folded in; 0 — not filled
        int stroke;            // ARGB with stroke-opacity folded in; 0 — no stroke
        float strokeWidth = 1f;
        float opacity = 1f;
        int cap;               // 0 butt, 1 round, 2 square
        int join;              // 0 miter, 1 round, 2 bevel
        String text;           // a <text>: its words at (x, y)
        float x, y, size = 16f;
        int anchor;            // 0 start, 1 middle, 2 end
        boolean bold;

        boolean isText() { return text != null; }

        private void op(byte o, float... p) {
            if (nOps == ops.length) ops = java.util.Arrays.copyOf(ops, nOps * 2);
            ops[nOps++] = o;
            if (nPts + p.length > pts.length) pts = java.util.Arrays.copyOf(pts, Math.max(pts.length * 2, nPts + p.length));
            System.arraycopy(p, 0, pts, nPts, p.length);
            nPts += p.length;
        }
    }

    /** What a shape inherits from the groups around it. */
    private static final class Ctx {
        int fill = 0xFF000000, stroke = 0;
        float fillOpacity = 1f, strokeOpacity = 1f, opacity = 1f, strokeWidth = 1f, fontSize = 16f;
        int cap, join, anchor;
        boolean bold, hidden;
        float[] m = {1, 0, 0, 1, 0, 0};

        Ctx copy() {
            Ctx c = new Ctx();
            c.fill = fill; c.stroke = stroke; c.fillOpacity = fillOpacity; c.strokeOpacity = strokeOpacity;
            c.opacity = opacity; c.strokeWidth = strokeWidth; c.fontSize = fontSize; c.cap = cap; c.join = join;
            c.anchor = anchor; c.bold = bold; c.hidden = hidden; c.m = m.clone();
            return c;
        }

        /** The element's own presentation attributes over the inherited ones; opacity and transforms multiply. */
        Ctx with(Map<String, String> a) {
            Ctx c = copy();
            String v;
            if ((v = a.get("fill")) != null) c.fill = color(v, c.fill);
            if ((v = a.get("stroke")) != null) c.stroke = color(v, c.stroke);
            if ((v = a.get("fill-opacity")) != null) c.fillOpacity = clamp01(num(v, 1f));
            if ((v = a.get("stroke-opacity")) != null) c.strokeOpacity = clamp01(num(v, 1f));
            if ((v = a.get("opacity")) != null) c.opacity *= clamp01(num(v, 1f));
            if ((v = a.get("stroke-width")) != null) c.strokeWidth = Math.max(0f, num(v, 1f));
            if ((v = a.get("stroke-linecap")) != null) c.cap = "round".equals(v.trim()) ? 1 : "square".equals(v.trim()) ? 2 : 0;
            if ((v = a.get("stroke-linejoin")) != null) c.join = "round".equals(v.trim()) ? 1 : "bevel".equals(v.trim()) ? 2 : 0;
            if ((v = a.get("font-size")) != null) c.fontSize = Math.max(1f, num(v, c.fontSize));
            if ((v = a.get("text-anchor")) != null) c.anchor = "middle".equals(v.trim()) ? 1 : "end".equals(v.trim()) ? 2 : 0;
            if ((v = a.get("font-weight")) != null) {
                v = v.trim();
                c.bold = "bold".equals(v) || "bolder".equals(v) || num(v, 400f) >= 600f;
            }
            if ("none".equals(trim(a.get("display"))) || "hidden".equals(trim(a.get("visibility")))) c.hidden = true;
            if ((v = a.get("transform")) != null) c.m = mul(c.m, transform(v));
            return c;
        }
    }

    private ArtSvg() { }

    /** Every shape in `markup` (a whole SVG or a run of elements, each self-contained), in drawing order. */
    static List<Shape> parse(String markup) {
        final List<Shape> out = new ArrayList<>();
        final ArrayList<Ctx> stack = new ArrayList<>();
        stack.add(new Ctx());
        final int n = markup.length();
        int i = 0, skip = 0;
        Shape text = null;
        StringBuilder words = null;
        try {
            while (i < n) {
                final int lt = markup.indexOf('<', i);
                if (lt < 0) break;
                if (text != null && skip == 0) words.append(markup, i, lt);
                final int gt = tagEnd(markup, lt);
                if (gt < 0) break;
                final String tag = markup.substring(lt, gt + 1);
                i = gt + 1;
                if (tag.startsWith("<!") || tag.startsWith("<?")) continue;
                final boolean closing = tag.startsWith("</"), self = tag.endsWith("/>");
                final String name = tagName(tag);
                if (skip > 0) {
                    if (closing) skip--;
                    else if (!self) skip++;
                    continue;
                }
                if (closing) {
                    if (("g".equals(name) || "svg".equals(name)) && stack.size() > 1) stack.remove(stack.size() - 1);
                    else if ("text".equals(name) && text != null) {
                        text.text = decode(words.toString()).replaceAll("\\s+", " ").trim();
                        if (!text.text.isEmpty()) out.add(text);
                        text = null;
                    }
                    continue;
                }
                if (text != null) continue;          // <tspan> and the like: the words stay, the tags go
                final Map<String, String> a = attrs(tag);
                final Ctx ctx = stack.get(stack.size() - 1).with(a);
                switch (name) {
                    case "svg":
                    case "g":
                        if (!self) stack.add(ctx);
                        break;
                    case "text":
                        if (self || ctx.hidden) { if (!self) skip = 1; break; }
                        text = style(new Shape(), ctx);
                        text.text = "";
                        text.x = first(a.get("x"));
                        text.y = first(a.get("y"));
                        text.size = ctx.fontSize;
                        text.anchor = ctx.anchor;
                        text.bold = ctx.bold;
                        words = new StringBuilder();
                        break;
                    case "path": case "circle": case "ellipse": case "rect":
                    case "line": case "polyline": case "polygon": {
                        if (ctx.hidden) break;
                        final Shape s = style(new Shape(), ctx);
                        outline(s, name, a);
                        if (s.nOps > 0 && (s.fill != 0 || s.stroke != 0)) out.add(s);
                        break;
                    }
                    default:
                        if (!self) skip = 1;     // defs, linearGradient, title, style, image…
                }
            }
        } catch (RuntimeException ignored) {     // a malformed tail: what came before it stays
        }
        return out;
    }

    private static Shape style(Shape s, Ctx c) {
        s.m = c.m.clone();
        s.fill = c.fill == 0 ? 0 : alpha(c.fill, c.fillOpacity);
        s.stroke = c.stroke == 0 || c.strokeWidth <= 0f ? 0 : alpha(c.stroke, c.strokeOpacity);
        s.strokeWidth = c.strokeWidth;
        s.opacity = c.opacity;
        s.cap = c.cap;
        s.join = c.join;
        return s;
    }

    // ---- shapes -------------------------------------------------------------------------------------

    private static final float K = 0.5522847f;   // a quarter circle as one cubic

    private static void outline(Shape s, String name, Map<String, String> a) {
        switch (name) {
            case "path":
                path(s, a.containsKey("d") ? a.get("d") : "");
                break;
            case "circle": {
                final float r = num(a.get("r"), 0f);
                if (r > 0f) ellipse(s, num(a.get("cx"), 0f), num(a.get("cy"), 0f), r, r);
                break;
            }
            case "ellipse": {
                final float rx = num(a.get("rx"), 0f), ry = num(a.get("ry"), 0f);
                if (rx > 0f && ry > 0f) ellipse(s, num(a.get("cx"), 0f), num(a.get("cy"), 0f), rx, ry);
                break;
            }
            case "rect": {
                final float x = num(a.get("x"), 0f), y = num(a.get("y"), 0f);
                final float w = num(a.get("width"), 0f), h = num(a.get("height"), 0f);
                if (w <= 0f || h <= 0f) break;
                float rx = num(a.get("rx"), -1f), ry = num(a.get("ry"), -1f);
                if (rx < 0f) rx = Math.max(0f, ry);
                if (ry < 0f) ry = rx;
                rx = Math.min(rx, w / 2f);
                ry = Math.min(ry, h / 2f);
                if (rx <= 0f || ry <= 0f) {
                    s.op(MOVE, x, y); s.op(LINE, x + w, y); s.op(LINE, x + w, y + h); s.op(LINE, x, y + h); s.op(CLOSE);
                } else {
                    final float kx = K * rx, ky = K * ry;
                    s.op(MOVE, x + rx, y);
                    s.op(LINE, x + w - rx, y);
                    s.op(CUBIC, x + w - rx + kx, y, x + w, y + ry - ky, x + w, y + ry);
                    s.op(LINE, x + w, y + h - ry);
                    s.op(CUBIC, x + w, y + h - ry + ky, x + w - rx + kx, y + h, x + w - rx, y + h);
                    s.op(LINE, x + rx, y + h);
                    s.op(CUBIC, x + rx - kx, y + h, x, y + h - ry + ky, x, y + h - ry);
                    s.op(LINE, x, y + ry);
                    s.op(CUBIC, x, y + ry - ky, x + rx - kx, y, x + rx, y);
                    s.op(CLOSE);
                }
                break;
            }
            case "line":
                s.op(MOVE, num(a.get("x1"), 0f), num(a.get("y1"), 0f));
                s.op(LINE, num(a.get("x2"), 0f), num(a.get("y2"), 0f));
                break;
            default: {                               // polyline, polygon
                final float[] p = numbers(a.containsKey("points") ? a.get("points") : "");
                for (int k = 0; k + 1 < p.length; k += 2) s.op(k == 0 ? MOVE : LINE, p[k], p[k + 1]);
                if (p.length >= 4 && "polygon".equals(name)) s.op(CLOSE);
            }
        }
    }

    private static void ellipse(Shape s, float cx, float cy, float rx, float ry) {
        final float kx = K * rx, ky = K * ry;
        s.op(MOVE, cx + rx, cy);
        s.op(CUBIC, cx + rx, cy + ky, cx + kx, cy + ry, cx, cy + ry);
        s.op(CUBIC, cx - kx, cy + ry, cx - rx, cy + ky, cx - rx, cy);
        s.op(CUBIC, cx - rx, cy - ky, cx - kx, cy - ry, cx, cy - ry);
        s.op(CUBIC, cx + kx, cy - ry, cx + rx, cy - ky, cx + rx, cy);
        s.op(CLOSE);
    }

    // ---- path data ----------------------------------------------------------------------------------

    /** SVG path data: every command, absolute and relative, with implicit repeats; arcs and quadratics as cubics. */
    static void path(Shape s, String d) {
        final Scan sc = new Scan(d);
        float x = 0, y = 0, x0 = 0, y0 = 0;        // the current point, the subpath's start
        float qx = 0, qy = 0, cx2 = 0, cy2 = 0;    // the last quadratic control, the last cubic's second control
        char cmd = 0, last = 0;
        boolean open = false;
        while (true) {
            sc.skip();
            if (sc.end()) break;
            final char ch = sc.peek();
            if (Character.isLetter(ch) && ch != 'e' && ch != 'E') {
                cmd = ch;
                sc.i++;
            } else if (cmd == 0 || cmd == 'z' || cmd == 'Z') {
                break;                                // numbers with no command to repeat
            }
            final boolean rel = Character.isLowerCase(cmd);
            final float ox = rel ? x : 0, oy = rel ? y : 0;
            switch (Character.toUpperCase(cmd)) {
                case 'M':
                    x = ox + sc.num(); y = oy + sc.num();
                    x0 = x; y0 = y;
                    s.op(MOVE, x, y);
                    open = true;
                    cmd = rel ? 'l' : 'L';            // more pairs after a moveto are linetos
                    break;
                case 'L':
                    if (!open) { s.op(MOVE, x, y); open = true; }
                    x = ox + sc.num(); y = oy + sc.num();
                    s.op(LINE, x, y);
                    break;
                case 'H':
                    if (!open) { s.op(MOVE, x, y); open = true; }
                    x = (rel ? x : 0) + sc.num();
                    s.op(LINE, x, y);
                    break;
                case 'V':
                    if (!open) { s.op(MOVE, x, y); open = true; }
                    y = (rel ? y : 0) + sc.num();
                    s.op(LINE, x, y);
                    break;
                case 'C': {
                    if (!open) { s.op(MOVE, x, y); open = true; }
                    final float x1 = ox + sc.num(), y1 = oy + sc.num(), x2 = ox + sc.num(), y2 = oy + sc.num();
                    x = ox + sc.num(); y = oy + sc.num();
                    s.op(CUBIC, x1, y1, x2, y2, x, y);
                    cx2 = x2; cy2 = y2;
                    break;
                }
                case 'S': {
                    if (!open) { s.op(MOVE, x, y); open = true; }
                    final boolean after = last == 'C' || last == 'S';
                    final float x1 = after ? 2 * x - cx2 : x, y1 = after ? 2 * y - cy2 : y;
                    final float x2 = ox + sc.num(), y2 = oy + sc.num();
                    x = ox + sc.num(); y = oy + sc.num();
                    s.op(CUBIC, x1, y1, x2, y2, x, y);
                    cx2 = x2; cy2 = y2;
                    break;
                }
                case 'Q': {
                    if (!open) { s.op(MOVE, x, y); open = true; }
                    qx = ox + sc.num(); qy = oy + sc.num();
                    final float ex = ox + sc.num(), ey = oy + sc.num();
                    quad(s, x, y, qx, qy, ex, ey);
                    x = ex; y = ey;
                    break;
                }
                case 'T': {
                    if (!open) { s.op(MOVE, x, y); open = true; }
                    final boolean after = last == 'Q' || last == 'T';
                    qx = after ? 2 * x - qx : x;
                    qy = after ? 2 * y - qy : y;
                    final float ex = ox + sc.num(), ey = oy + sc.num();
                    quad(s, x, y, qx, qy, ex, ey);
                    x = ex; y = ey;
                    break;
                }
                case 'A': {
                    if (!open) { s.op(MOVE, x, y); open = true; }
                    final float rx = sc.num(), ry = sc.num(), rot = sc.num();
                    final boolean large = sc.flag(), sweep = sc.flag();
                    final float ex = ox + sc.num(), ey = oy + sc.num();
                    arc(s, x, y, rx, ry, rot, large, sweep, ex, ey);
                    x = ex; y = ey;
                    break;
                }
                case 'Z':
                    s.op(CLOSE);
                    x = x0; y = y0;
                    open = false;
                    break;
                default:
                    return;                           // an unknown command: what came before it stays
            }
            last = Character.toUpperCase(cmd);       // S and T look back at C/S and Q/T (a moveto counts as L)
        }
    }

    private static void quad(Shape s, float x0, float y0, float qx, float qy, float x, float y) {
        s.op(CUBIC, x0 + 2f / 3f * (qx - x0), y0 + 2f / 3f * (qy - y0),
                    x + 2f / 3f * (qx - x), y + 2f / 3f * (qy - y), x, y);
    }

    /** The endpoint arc as cubics, a quarter turn at most each (SVG 1.1 F.6.5–F.6.6). */
    static void arc(Shape s, float x1, float y1, float rxIn, float ryIn, float rotDeg, boolean large, boolean sweep,
                    float x2, float y2) {
        if (x1 == x2 && y1 == y2) return;
        double rx = Math.abs(rxIn), ry = Math.abs(ryIn);
        if (rx == 0 || ry == 0) { s.op(LINE, x2, y2); return; }
        final double phi = Math.toRadians(rotDeg), cos = Math.cos(phi), sin = Math.sin(phi);
        final double dx = (x1 - x2) / 2.0, dy = (y1 - y2) / 2.0;
        final double xp = cos * dx + sin * dy, yp = -sin * dx + cos * dy;
        final double lambda = xp * xp / (rx * rx) + yp * yp / (ry * ry);
        if (lambda > 1) { final double k = Math.sqrt(lambda); rx *= k; ry *= k; }
        final double rx2 = rx * rx, ry2 = ry * ry;
        final double den = rx2 * yp * yp + ry2 * xp * xp;
        double co = den == 0 ? 0 : Math.sqrt(Math.max(0, (rx2 * ry2 - den) / den));
        if (large == sweep) co = -co;
        final double cxp = co * rx * yp / ry, cyp = -co * ry * xp / rx;
        final double cx = cos * cxp - sin * cyp + (x1 + x2) / 2.0, cy = sin * cxp + cos * cyp + (y1 + y2) / 2.0;
        final double ux = (xp - cxp) / rx, uy = (yp - cyp) / ry, vx = (-xp - cxp) / rx, vy = (-yp - cyp) / ry;
        final double th1 = Math.atan2(uy, ux);
        double dth = Math.atan2(ux * vy - uy * vx, ux * vx + uy * vy);
        if (!sweep && dth > 0) dth -= 2 * Math.PI;
        else if (sweep && dth < 0) dth += 2 * Math.PI;
        final int segs = Math.max(1, (int) Math.ceil(Math.abs(dth) / (Math.PI / 2) - 1e-7));
        final double delta = dth / segs, t = 4.0 / 3.0 * Math.tan(delta / 4);
        for (int k = 0; k < segs; k++) {
            final double a = th1 + k * delta, b = a + delta;
            final double ca = Math.cos(a), sa = Math.sin(a), cb = Math.cos(b), sb = Math.sin(b);
            final double[] p = {ca - t * sa, sa + t * ca, cb + t * sb, sb - t * cb, cb, sb};
            final float[] q = new float[6];
            for (int j = 0; j < 6; j += 2) {
                final double px = rx * p[j], py = ry * p[j + 1];
                q[j] = (float) (cx + cos * px - sin * py);
                q[j + 1] = (float) (cy + sin * px + cos * py);
            }
            if (k == segs - 1) { q[4] = x2; q[5] = y2; }   // land exactly on the end point
            s.op(CUBIC, q);
        }
    }

    /** Path data tokens: numbers ("-5.2e-1", ".5.5" is two), and an arc's flags, which may be packed ("0012"). */
    private static final class Scan {
        final String d;
        int i;

        Scan(String d) { this.d = d; }

        boolean end() { return i >= d.length(); }

        char peek() { return d.charAt(i); }

        void skip() {
            while (i < d.length()) {
                final char c = d.charAt(i);
                if (c == ',' || Character.isWhitespace(c)) i++;
                else break;
            }
        }

        float num() {
            skip();
            final int st = i, n = d.length();
            if (i < n && (d.charAt(i) == '-' || d.charAt(i) == '+')) i++;
            boolean digits = false, dot = false;
            while (i < n) {
                final char c = d.charAt(i);
                if (c >= '0' && c <= '9') { digits = true; i++; }
                else if (c == '.' && !dot) { dot = true; i++; }
                else break;
            }
            if (i < n && (d.charAt(i) == 'e' || d.charAt(i) == 'E') && digits) {
                int j = i + 1;
                if (j < n && (d.charAt(j) == '-' || d.charAt(j) == '+')) j++;
                if (j < n && Character.isDigit(d.charAt(j))) {
                    i = j;
                    while (i < n && Character.isDigit(d.charAt(i))) i++;
                }
            }
            if (!digits) throw new IllegalArgumentException("number expected at " + st);
            return Float.parseFloat(d.substring(st, i));
        }

        boolean flag() {
            skip();
            if (i >= d.length()) throw new IllegalArgumentException("flag expected");
            final char c = d.charAt(i++);
            if (c != '0' && c != '1') throw new IllegalArgumentException("flag expected");
            return c == '1';
        }
    }

    // ---- attributes ---------------------------------------------------------------------------------

    private static final Pattern ATTR = Pattern.compile("([A-Za-z_:][-\\w:.]*)\\s*=\\s*(?:\"([^\"]*)\"|'([^']*)')");
    private static final Pattern NUM = Pattern.compile("[-+]?(?:\\d+\\.?\\d*|\\.\\d+)(?:[eE][-+]?\\d+)?");
    private static final Pattern FUNC = Pattern.compile("(matrix|translate|scale|rotate|skewX|skewY)\\s*\\(([^)]*)\\)");

    private static int tagEnd(String s, int lt) {
        if (s.startsWith("<!--", lt)) {
            final int e = s.indexOf("-->", lt + 4);
            return e < 0 ? -1 : e + 2;
        }
        char q = 0;
        for (int i = lt + 1; i < s.length(); i++) {
            final char c = s.charAt(i);
            if (q != 0) { if (c == q) q = 0; }
            else if (c == '"' || c == '\'') q = c;
            else if (c == '>') return i;
        }
        return -1;
    }

    private static String tagName(String tag) {
        int i = tag.startsWith("</") ? 2 : 1;
        while (i < tag.length() && Character.isWhitespace(tag.charAt(i))) i++;
        final int st = i;
        while (i < tag.length() && (Character.isLetterOrDigit(tag.charAt(i)) || tag.charAt(i) == '-'
                                    || tag.charAt(i) == ':' || tag.charAt(i) == '_' || tag.charAt(i) == '.')) i++;
        String name = tag.substring(st, i);
        final int colon = name.indexOf(':');
        if (colon >= 0) name = name.substring(colon + 1);   // svg:circle
        return name.toLowerCase(Locale.ROOT);
    }

    private static Map<String, String> attrs(String tag) {
        final Map<String, String> a = new HashMap<>();
        final Matcher m = ATTR.matcher(tag);
        while (m.find()) a.put(m.group(1), decode(m.group(2) != null ? m.group(2) : m.group(3)));
        final String style = a.get("style");
        if (style != null)                         // style="fill:#fff;stroke-width:4" wins over the attributes
            for (String decl : style.split(";")) {
                final int c = decl.indexOf(':');
                if (c > 0) a.put(decl.substring(0, c).trim(), decl.substring(c + 1).trim());
            }
        return a;
    }

    static String decode(String s) {
        if (s.indexOf('&') < 0) return s;
        final StringBuilder b = new StringBuilder(s.length());
        int i = 0;
        while (i < s.length()) {
            final char c = s.charAt(i);
            final int semi = c == '&' ? s.indexOf(';', i) : -1;
            if (semi > i && semi - i <= 10) {
                final String e = s.substring(i + 1, semi);
                String r = null;
                switch (e) {
                    case "amp": r = "&"; break;
                    case "lt": r = "<"; break;
                    case "gt": r = ">"; break;
                    case "quot": r = "\""; break;
                    case "apos": r = "'"; break;
                    case "nbsp": r = "\u00A0"; break;
                    default:
                        try {
                            if (e.startsWith("#x") || e.startsWith("#X")) r = new String(Character.toChars(Integer.parseInt(e.substring(2), 16)));
                            else if (e.startsWith("#")) r = new String(Character.toChars(Integer.parseInt(e.substring(1))));
                        } catch (RuntimeException ignored) {
                        }
                }
                if (r != null) { b.append(r); i = semi + 1; continue; }
            }
            b.append(c);
            i++;
        }
        return b.toString();
    }

    private static String trim(String v) { return v == null ? null : v.trim(); }

    private static float clamp01(float v) { return v < 0f ? 0f : (v > 1f ? 1f : v); }

    /** A length or a number: "4", "4px", "50%" (taken as a plain number), "" → def. */
    static float num(String v, float def) {
        if (v == null) return def;
        final Matcher m = NUM.matcher(v);
        if (!m.find()) return def;
        try {
            return Float.parseFloat(m.group());
        } catch (NumberFormatException e) {
            return def;
        }
    }

    private static float first(String v) { return num(v, 0f); }

    private static float[] numbers(String v) {
        final ArrayList<Float> l = new ArrayList<>();
        final Matcher m = NUM.matcher(v);
        while (m.find()) l.add(Float.parseFloat(m.group()));
        final float[] f = new float[l.size()];
        for (int i = 0; i < f.length; i++) f[i] = l.get(i);
        return f;
    }

    private static int alpha(int argb, float a) {
        final int al = Math.round(((argb >>> 24) & 0xFF) * clamp01(a));
        return (al << 24) | (argb & 0x00FFFFFF);
    }

    private static final Map<String, Integer> NAMED = new HashMap<>();
    static {
        final Object[] n = {"white", 0xFFFFFF, "black", 0x000000, "red", 0xFF0000, "green", 0x008000, "blue", 0x0000FF,
                "gray", 0x808080, "grey", 0x808080, "silver", 0xC0C0C0, "orange", 0xFFA500, "yellow", 0xFFFF00,
                "gold", 0xFFD700, "purple", 0x800080, "violet", 0xEE82EE, "pink", 0xFFC0CB, "brown", 0xA52A2A,
                "cyan", 0x00FFFF, "aqua", 0x00FFFF, "magenta", 0xFF00FF, "fuchsia", 0xFF00FF, "lime", 0x00FF00,
                "navy", 0x000080, "teal", 0x008080, "maroon", 0x800000, "olive", 0x808000, "beige", 0xF5F5DC,
                "tan", 0xD2B48C, "coral", 0xFF7F50, "salmon", 0xFA8072, "skyblue", 0x87CEEB, "lightblue", 0xADD8E6,
                "darkgreen", 0x006400, "lightgray", 0xD3D3D3, "lightgrey", 0xD3D3D3, "darkgray", 0xA9A9A9,
                "darkgrey", 0xA9A9A9};
        for (int i = 0; i < n.length; i += 2) NAMED.put((String) n[i], (Integer) n[i + 1]);
    }

    /** ARGB; 0 for none; `current` for currentColor or anything not understood (it stays as inherited). */
    static int color(String v, int current) {
        v = v.trim().toLowerCase(Locale.ROOT);
        if (v.isEmpty() || "inherit".equals(v) || "currentcolor".equals(v)) return current;
        if ("none".equals(v) || "transparent".equals(v)) return 0;
        try {
            if (v.startsWith("#")) {
                final String h = v.substring(1);
                if (h.length() == 3 || h.length() == 4) {
                    final int r = Character.digit(h.charAt(0), 16), g = Character.digit(h.charAt(1), 16),
                              b = Character.digit(h.charAt(2), 16), a = h.length() == 4 ? Character.digit(h.charAt(3), 16) : 15;
                    if ((r | g | b | a) < 0) return current;
                    return (a * 17 << 24) | (r * 17 << 16) | (g * 17 << 8) | b * 17;
                }
                if (h.length() == 6) return 0xFF000000 | Integer.parseInt(h, 16);
                if (h.length() == 8) {
                    final long x = Long.parseLong(h, 16);
                    return (int) (((x & 0xFF) << 24) | (x >>> 8));
                }
                return current;
            }
            if (v.startsWith("rgb")) {
                final float[] p = numbers(v);
                if (p.length < 3) return current;
                final boolean pct = v.contains("%");
                final int r = Math.round(Math.max(0, Math.min(255, pct ? p[0] * 2.55f : p[0])));
                final int g = Math.round(Math.max(0, Math.min(255, pct ? p[1] * 2.55f : p[1])));
                final int b = Math.round(Math.max(0, Math.min(255, pct ? p[2] * 2.55f : p[2])));
                final int a = p.length >= 4 ? Math.round(clamp01(p[3] > 1f ? p[3] / 100f : p[3]) * 255) : 255;
                return (a << 24) | (r << 16) | (g << 8) | b;
            }
        } catch (RuntimeException e) {
            return current;
        }
        final Integer named = NAMED.get(v);
        return named == null ? current : 0xFF000000 | named;
    }

    /** a b c d e f of a transform list, composed left to right. */
    static float[] transform(String v) {
        float[] m = {1, 0, 0, 1, 0, 0};
        final Matcher f = FUNC.matcher(v);
        while (f.find()) {
            final float[] p = numbers(f.group(2));
            float[] t = null;
            switch (f.group(1)) {
                case "matrix":
                    if (p.length >= 6) t = new float[] {p[0], p[1], p[2], p[3], p[4], p[5]};
                    break;
                case "translate":
                    if (p.length >= 1) t = new float[] {1, 0, 0, 1, p[0], p.length >= 2 ? p[1] : 0};
                    break;
                case "scale":
                    if (p.length >= 1) t = new float[] {p[0], 0, 0, p.length >= 2 ? p[1] : p[0], 0, 0};
                    break;
                case "rotate":
                    if (p.length >= 1) {
                        final double r = Math.toRadians(p[0]);
                        final float c = (float) Math.cos(r), s = (float) Math.sin(r);
                        t = new float[] {c, s, -s, c, 0, 0};
                        if (p.length >= 3) t = mul(mul(new float[] {1, 0, 0, 1, p[1], p[2]}, t),
                                                   new float[] {1, 0, 0, 1, -p[1], -p[2]});
                    }
                    break;
                case "skewX":
                    if (p.length >= 1) t = new float[] {1, 0, (float) Math.tan(Math.toRadians(p[0])), 1, 0, 0};
                    break;
                default:   // skewY
                    if (p.length >= 1) t = new float[] {1, (float) Math.tan(Math.toRadians(p[0])), 0, 1, 0, 0};
            }
            if (t != null) m = mul(m, t);
        }
        return m;
    }

    static float[] mul(float[] p, float[] q) {
        return new float[] {
            p[0] * q[0] + p[2] * q[1], p[1] * q[0] + p[3] * q[1],
            p[0] * q[2] + p[2] * q[3], p[1] * q[2] + p[3] * q[3],
            p[0] * q[4] + p[2] * q[5] + p[4], p[1] * q[4] + p[3] * q[5] + p[5]};
    }
}
