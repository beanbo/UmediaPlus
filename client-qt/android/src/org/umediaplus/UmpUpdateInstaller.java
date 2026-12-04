package org.umediaplus;

import android.app.Activity;
import android.content.ActivityNotFoundException;
import android.content.ClipData;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.pm.Signature;
import android.content.res.Configuration;
import android.net.Uri;
import android.os.Build;

import androidx.core.content.FileProvider;

import java.io.File;
import java.io.IOException;
import java.util.Arrays;
import java.util.HashSet;

public final class UmpUpdateInstaller {
    private UmpUpdateInstaller() {}

    // Give the system installer temporary read access to a single file in the update cache.
    public static final class Files extends FileProvider {}

    public static boolean prefersArmv7(Context context) {
        if (Build.SUPPORTED_64_BIT_ABIS.length != 0 || Build.SUPPORTED_ABIS.length == 0
                || !"armeabi-v7a".equals(Build.SUPPORTED_ABIS[0])) {
            return false;
        }
        int deviceMode = context.getResources().getConfiguration().uiMode & Configuration.UI_MODE_TYPE_MASK;
        return deviceMode == Configuration.UI_MODE_TYPE_TELEVISION
                || context.getPackageManager().hasSystemFeature(PackageManager.FEATURE_LEANBACK);
    }

    private static File apk(Context context, String path) throws IOException {
        File dir = new File(context.getCacheDir(), "updates").getCanonicalFile();
        File file = new File(path).getCanonicalFile();
        if (!dir.equals(file.getParentFile()) || !file.getName().matches("[a-f0-9]{64}\\.apk") || !file.isFile())
            throw new IOException("Missing update file");
        return file;
    }

    /** Called on a worker thread after the GitHub asset digest has been checked. */
    public static String inspect(Context context, String path, String expectedVersion) {
        try {
            PackageManager pm = context.getPackageManager();
            PackageInfo installed = pm.getPackageInfo(context.getPackageName(), PackageManager.GET_SIGNING_CERTIFICATES);
            PackageInfo next = pm.getPackageArchiveInfo(apk(context, path).getPath(), PackageManager.GET_SIGNING_CERTIFICATES);
            if (next == null || !installed.packageName.equals(next.packageName))
                return "В скачанном файле другое приложение или повреждённый APK.";
            if (!expectedVersion.equals(next.versionName) || next.getLongVersionCode() <= installed.getLongVersionCode())
                return "Версия в APK не соответствует новому релизу.";
            Signature[] original = installed.signingInfo == null ? null : installed.signingInfo.getApkContentsSigners();
            Signature[] candidate = next.signingInfo == null ? null : next.signingInfo.getApkContentsSigners();
            if (original == null || candidate == null || original.length == 0 ||
                    !new HashSet<>(Arrays.asList(original)).equals(new HashSet<>(Arrays.asList(candidate))))
                return "Подпись APK отличается от установленного Umedia+.";
            return "";
        } catch (IOException | PackageManager.NameNotFoundException | RuntimeException e) {
            return "Android не смог проверить пакет обновления.";
        }
    }

    /** Called on Android's main thread only for an update the viewer requested. */
    public static String open(Context context, String path, String origin) {
        if (!(context instanceof Activity) || !UmpActivity.resumed())
            return "Обновление скачано. Для продолжения нажмите «Установить».";
        try {
            File file = apk(context, path);
            // Android's installer owns the per-source permission screen and final confirmation.
            boolean approvedSource = context.getPackageManager().canRequestPackageInstalls();
            Uri uri = FileProvider.getUriForFile(context, context.getPackageName() + ".updates", file);
            Intent install = new Intent(Intent.ACTION_VIEW);
            install.setDataAndType(uri, "application/vnd.android.package-archive");
            install.setClipData(ClipData.newRawUri("Umedia+ update", uri));
            install.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
            install.putExtra(Intent.EXTRA_ORIGINATING_URI, Uri.parse(origin));
            context.startActivity(install);
            return approvedSource ? "Подтвердите обновление в системном установщике Android."
                    : "Android может попросить разрешить установку из Umedia+. Если потребуется, вернитесь и нажмите «Установить» снова.";
        } catch (ActivityNotFoundException e) {
            return "На устройстве не найден системный установщик APK.";
        } catch (IOException | RuntimeException e) {
            return "Android не открыл установщик. Проверьте разрешение на установку для Umedia+.";
        }
    }
}
