package org.umediaplus;

import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.content.pm.ApplicationInfo;
import android.content.pm.ComponentInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.pm.PermissionInfo;
import android.content.pm.ProviderInfo;
import android.content.pm.ResolveInfo;
import android.content.pm.ServiceInfo;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.drawable.Drawable;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.File;
import java.io.FileOutputStream;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Set;

/**
 * The launcher side of the app: which other apps are installed on the TV, their tiles, and starting
 * them («Приложения» on Home, «Трой, открой YouTube»). Also two small window helpers the launcher
 * features need, and the one-off system probe that answers «can an app drive the TV's light?».
 *
 * Tiles: the TV banner (320x180) when the app ships one, its icon otherwise, rendered once to PNG in
 * the cache (keyed by package + version) so QML shows them as plain file images.
 */
public final class UmpApps {

    private static native void nativeNote(String line);

    private UmpApps() { }

    private static void note(String s) {
        try {
            nativeNote(s);
        } catch (Throwable ignored) {
        }
    }

    /** JSON array of launchable apps: [{pkg, label, tile, banner}], TV apps first, ours excluded. */
    public static String list(Context ctx) {
        JSONArray out = new JSONArray();
        try {
            PackageManager pm = ctx.getPackageManager();
            Set<String> seen = new HashSet<>();
            seen.add(ctx.getPackageName());
            String[] cats = {Intent.CATEGORY_LEANBACK_LAUNCHER, Intent.CATEGORY_LAUNCHER};
            File dir = new File(ctx.getCacheDir(), "apps");
            dir.mkdirs();
            for (String cat : cats) {
                Intent i = new Intent(Intent.ACTION_MAIN);
                i.addCategory(cat);
                List<ResolveInfo> hits = pm.queryIntentActivities(i, 0);
                if (hits == null) continue;
                for (ResolveInfo r : hits) {
                    String pkg = r.activityInfo.packageName;
                    if (seen.contains(pkg)) continue;
                    seen.add(pkg);
                    JSONObject o = new JSONObject();
                    o.put("pkg", pkg);
                    o.put("label", String.valueOf(r.loadLabel(pm)));
                    o.put("tv", cat.equals(Intent.CATEGORY_LEANBACK_LAUNCHER));
                    String tile = tile(pm, r.activityInfo, dir);
                    o.put("tile", tile == null ? "" : tile);
                    o.put("banner", tile != null && tile.endsWith("-b.png"));
                    out.put(o);
                }
            }
        } catch (Throwable t) {
            note("APPS list: " + t);
        }
        return out.toString();
    }

    private static String tile(PackageManager pm, ActivityInfo ai, File dir) {
        try {
            long ver = 0;
            try {
                PackageInfo pi = pm.getPackageInfo(ai.packageName, 0);
                ver = android.os.Build.VERSION.SDK_INT >= 28 ? pi.getLongVersionCode() : pi.versionCode;
            } catch (Throwable ignored) {
            }
            Drawable d = ai.loadBanner(pm);
            boolean banner = d != null;
            if (d == null) d = pm.getApplicationBanner(ai.packageName);
            if (d != null) banner = true;
            if (d == null) d = ai.loadIcon(pm);
            if (d == null) return null;
            File f = new File(dir, ai.packageName + "-" + ver + (banner ? "-b" : "-i") + ".png");
            if (f.exists()) return f.getAbsolutePath();
            int w = banner ? 320 : 192, h = banner ? 180 : 192;
            Bitmap bmp = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
            Canvas c = new Canvas(bmp);
            d.setBounds(0, 0, w, h);
            d.draw(c);
            FileOutputStream os = new FileOutputStream(f);
            bmp.compress(Bitmap.CompressFormat.PNG, 100, os);
            os.close();
            bmp.recycle();
            return f.getAbsolutePath();
        } catch (Throwable t) {
            note("APPS tile " + ai.packageName + ": " + t);
            return null;
        }
    }

    /** Starts an app by package. False when it has no launchable activity. */
    public static boolean launch(Context ctx, String pkg) {
        try {
            PackageManager pm = ctx.getPackageManager();
            Intent i = pm.getLeanbackLaunchIntentForPackage(pkg);
            if (i == null) i = pm.getLaunchIntentForPackage(pkg);
            if (i == null) return false;
            i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            ctx.startActivity(i);
            return true;
        } catch (Throwable t) {
            note("APPS launch " + pkg + ": " + t);
            return false;
        }
    }

    // ---- system probe ---------------------------------------------------------------------------

    private static final String[] HINTS = {"led", "light", "indicat", "glow", "lamp", "ring", "backlight",
                                           "illumin", "halo", "rgb", "aura", "lumin"};

    private static boolean hinted(String s) {
        String l = s.toLowerCase(Locale.ROOT);
        for (String h : HINTS) if (l.contains(h)) return true;
        return false;
    }

    private static String perm(ComponentInfo c) {
        String p = null;
        if (c instanceof ServiceInfo) p = ((ServiceInfo) c).permission;
        else if (c instanceof ActivityInfo) p = ((ActivityInfo) c).permission;
        else if (c instanceof ProviderInfo) p = ((ProviderInfo) c).readPermission;
        return p == null ? "-" : p;
    }

    private static String level(PackageManager pm, String p) {
        if (p == null || p.equals("-")) return "open";
        try {
            PermissionInfo pi = pm.getPermissionInfo(p, 0);
            int base = pi.protectionLevel & PermissionInfo.PROTECTION_MASK_BASE;
            return base == PermissionInfo.PROTECTION_NORMAL ? "normal"
                 : base == PermissionInfo.PROTECTION_DANGEROUS ? "dangerous"
                 : base == PermissionInfo.PROTECTION_SIGNATURE ? "signature" : "level" + pi.protectionLevel;
        } catch (Throwable t) {
            return "undeclared";
        }
    }

    /**
     * What the system's own Yandex packages publish to other apps: every EXPORTED component, the
     * permission guarding it and that permission's protection level, with the ones whose names hint
     * at lights flagged. Only reads package metadata — the answer to «is there a door an ordinary
     * app may use to drive the TV's light?».
     */
    public static void probe(final Context ctx) {
        new Thread(new Runnable() {
            @Override public void run() { probeNow(ctx); }
        }, "UmpProbe").start();
    }

    private static int probeLines;

    private static void pnote(String s) {
        note(s);
        if (++probeLines % 40 == 0) {   // the relay ships 500 lines per 2 s at most: pace the dump
            try { Thread.sleep(2500); } catch (InterruptedException ignored) { }
        }
    }

    private static void probeNow(Context ctx) {
        try {
            PackageManager pm = ctx.getPackageManager();
            List<PackageInfo> all = pm.getInstalledPackages(0);
            pnote("PROBE packages visible: " + (all == null ? 0 : all.size()));
            int flags = PackageManager.GET_SERVICES | PackageManager.GET_RECEIVERS
                      | PackageManager.GET_PROVIDERS | PackageManager.GET_ACTIVITIES | PackageManager.GET_PERMISSIONS;
            if (all == null) return;
            for (PackageInfo p0 : all) {
                String pkg = p0.packageName;
                if (!pkg.contains("yandex") && !hinted(pkg)) continue;
                PackageInfo p;
                try {
                    p = pm.getPackageInfo(pkg, flags);
                } catch (Throwable t) {
                    pnote("PROBE " + pkg + ": " + t);
                    continue;
                }
                boolean sys = (p.applicationInfo.flags & ApplicationInfo.FLAG_SYSTEM) != 0;
                int exported = 0, hints = 0;
                StringBuilder lines = new StringBuilder();
                ComponentInfo[][] groups = {p.services, p.receivers, p.providers, p.activities};
                String[] kinds = {"service", "receiver", "provider", "activity"};
                for (int g = 0; g < groups.length; g++) {
                    if (groups[g] == null) continue;
                    for (ComponentInfo c : groups[g]) {
                        if (!c.exported) continue;
                        exported++;
                        boolean h = hinted(c.name);
                        if (h) hints++;
                        if (h || g < 3) {   // activities only when hinted: there are many and few matter
                            String pr = perm(c);
                            lines.append("\n  ").append(h ? "* " : "  ").append(kinds[g]).append(' ')
                                 .append(c.name).append(" perm=").append(pr).append(" (").append(level(pm, pr)).append(')');
                        }
                    }
                }
                if (p.permissions != null)
                    for (PermissionInfo pi : p.permissions)
                        if (hinted(pi.name))
                            lines.append("\n  * defines permission ").append(pi.name).append(" level=").append(pi.protectionLevel);
                pnote("PROBE " + pkg + (sys ? " [system]" : "") + " v" + p.versionName + ": exported=" + exported
                     + " light-hints=" + hints);
                // One log line per component keeps tv_debug.log greppable.
                for (String l : lines.toString().split("\n"))
                    if (!l.trim().isEmpty()) pnote("PROBE " + pkg + " " + l.trim());
            }
            pnote("PROBE done");
        } catch (Throwable t) {
            pnote("PROBE failed: " + t);
        }
    }
}
