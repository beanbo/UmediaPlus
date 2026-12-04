"""Check the merged manifest of the public, signed or unsigned Android package."""
import argparse
import re
import subprocess
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("apk", type=Path)
    parser.add_argument("--aapt", required=True, type=Path)
    args = parser.parse_args()
    manifest = subprocess.check_output(
        [str(args.aapt), "dump", "xmltree", str(args.apk), "AndroidManifest.xml"],
        encoding="utf-8", errors="replace"
    )
    values = set(re.findall(r'A: android:(?:name|permission)(?:\([^)]*\))?="([^"]+)"', manifest))
    if "android.permission.INTERNET" not in values:
        raise SystemExit("Cannot verify the app network permission in AndroidManifest.xml.")
    if "android.permission.REQUEST_INSTALL_PACKAGES" not in values:
        raise SystemExit("The user-confirmed self-update installer permission is missing.")
    excluded = {
        "android.permission.BIND_ACCESSIBILITY_SERVICE",
        "android.accessibilityservice.AccessibilityService",
        "android.permission.BIND_NOTIFICATION_LISTENER_SERVICE",
        "android.service.notification.NotificationListenerService",
        "android.permission.READ_SMS",
        "android.permission.RECEIVE_SMS",
        "android.permission.QUERY_ALL_PACKAGES",
        "android.permission.WRITE_EXTERNAL_STORAGE",
    }
    found = sorted(values & excluded)
    if found:
        raise SystemExit("Unexpected capabilities in the public APK:\n" + "\n".join(found))
    print("Public APK manifest check passed.")


if __name__ == "__main__":
    main()
