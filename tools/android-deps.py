"""Fetch the binary dependencies of the TV build. Run with Python 3.11+."""
from hashlib import file_digest, sha256
from pathlib import Path
from shutil import copyfileobj
from tempfile import TemporaryDirectory
from urllib.request import urlopen
from zipfile import ZipFile

ROOT = Path(__file__).resolve().parents[1]
ABIS = ("armeabi-v7a", "arm64-v8a", "x86_64")
OPENSSL = "https://raw.githubusercontent.com/KDAB/android_openssl/b71f1470962019bd89534a2919f5925f93bc5779/ssl_3/"
HASHES = {
    "armeabi-v7a": ("a9d5352e52600e1c1c05d12e3112a479af7a2a3287760e3fcde432a423266b19", "a1a9fda0b13d93a30cf103f993c080eafc6e1dee249e1a29d68cd7616dc052a4"),
    "arm64-v8a": ("1e6c12ae0c2dadfe9d178d7f80f0ab248a1877a234066098bf5594e5205e5740", "01d2bd0baac626efd3309f35f99c4b826dd9b885a7e4d14d5b12b3603d3a407f"),
    "x86_64": ("bc4bdd31835659e639c2dc8f0a722342f51230074c23ee3dd6d1fa2353d72db1", "2af32571317adf90fb7a007756a17dd15cd2469da9ebbd4e973883f8753369c1"),
}

def download(url, output, digest):
    with urlopen(url, timeout=90) as response, output.open("wb") as target:
        copyfileobj(response, target)
    with output.open("rb") as source:
        if file_digest(source, "sha256").hexdigest() != digest:
            raise ValueError(f"SHA-256 mismatch for {output.name}")

def place(path, body):
    path.parent.mkdir(parents=True, exist_ok=True)
    if path.exists() and sha256(path.read_bytes()).digest() == sha256(body).digest():
        return
    temp = path.with_suffix(path.suffix + ".new")
    temp.write_bytes(body)
    temp.replace(path)

with TemporaryDirectory() as work:
    bundle = Path(work) / "libvlc.aar"
    download("https://repo.maven.apache.org/maven2/org/videolan/android/libvlc-all/3.6.0/libvlc-all-3.6.0.aar",
             bundle, "cd1855371bc0008e89ef7ec1fcb0042e740ee185d79408193f02d3824c88cb61")
    with ZipFile(bundle) as archive:
        place(ROOT / "client-qt/android/libs/libvlc-classes-3.6.0.jar", archive.read("classes.jar"))
        for abi in ABIS:
            for lib in ("libvlc.so", "libvlcjni.so"):
                place(ROOT / "third_party/vlc-android" / abi / lib, archive.read(f"jni/{abi}/{lib}"))
    for abi in ABIS:
        for lib, digest in zip(("libcrypto_3.so", "libssl_3.so"), HASHES[abi]):
            path = Path(work) / lib
            download(OPENSSL + abi + "/" + lib, path, digest)
            place(ROOT / "third_party/android_openssl" / abi / lib, path.read_bytes())
print("Android dependencies verified.")
