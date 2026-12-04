"""Build the Qt 6.7.3 Java bridge with the API 26 focus call guarded on Android 6."""
from argparse import ArgumentParser
from hashlib import sha256
from os import pathsep
from pathlib import Path
from subprocess import run
from tempfile import TemporaryDirectory
from urllib.request import urlopen
from zipfile import ZIP_DEFLATED, ZipFile


QT_WINDOW = "org/qtproject/qt/android/QtWindow"
SOURCE_URL = (
    "https://raw.githubusercontent.com/qt/qtbase/v6.7.3/src/android/jar/src/"
    f"{QT_WINDOW}.java"
)
SOURCE_SHA256 = "97af6b7b634722a3f522fed4b35c10305900b49dbc6fba37c7f1f54d5de7bb87"


def main():
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("--qt", required=True, type=Path)
    parser.add_argument("--sdk", required=True, type=Path)
    parser.add_argument("--jdk", required=True, type=Path)
    args = parser.parse_args()
    bridge = args.qt / "android_armv7/jar/Qt6Android.jar"
    android_sdk = args.sdk / "platforms/android-36/android.jar"
    root = Path(__file__).resolve().parents[1]
    result = root / "client-qt/android/libs/Qt6AndroidApi23.jar"
    result.parent.mkdir(parents=True, exist_ok=True)

    with urlopen(SOURCE_URL, timeout=30) as reply:
        original = reply.read()
    if sha256(original).hexdigest() != SOURCE_SHA256:
        raise ValueError("Unexpected Qt 6.7.3 QtWindow.java")
    source = original.decode("utf-8")
    old = "        setDefaultFocusHighlightEnabled(false);"
    if source.count(old) != 1:
        raise ValueError("Cannot apply the Android 6 QtWindow guard")
    source = source.replace(
        old,
        "        if (android.os.Build.VERSION.SDK_INT >= android.os.Build.VERSION_CODES.O)\n"
        "            setDefaultFocusHighlightEnabled(false);",
    )

    with TemporaryDirectory() as work:
        staging = Path(work)
        java = staging / "QtWindow.java"
        classes = staging / "classes"
        java.write_text(source, encoding="utf-8")
        run(
            [
                str(args.jdk / "bin/javac.exe"), "-encoding", "UTF-8", "--release", "8",
                "-classpath", pathsep.join((str(bridge), str(android_sdk))),
                "-d", str(classes), str(java),
            ],
            check=True,
        )
        patched = result.with_suffix(".tmp")
        with ZipFile(bridge) as stock, ZipFile(patched, "w", ZIP_DEFLATED) as out:
            for entry in stock.infolist():
                if entry.filename == f"{QT_WINDOW}.class" or entry.filename.startswith(f"{QT_WINDOW}$"):
                    continue
                out.writestr(entry, stock.read(entry))
            for compiled in classes.rglob("*.class"):
                out.write(compiled, compiled.relative_to(classes).as_posix())
        patched.replace(result)
    print("Qt 6.7.3 Android bridge ready for API 23.")


if __name__ == "__main__":
    main()
