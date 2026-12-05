using System;
using System.CodeDom.Compiler;
using System.Collections.Generic;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Security.Cryptography;
using System.Text;
using System.Web.Script.Serialization;
using System.Xml.Linq;
using Microsoft.CSharp;

internal static class GatewayUpdateTests {
    static readonly Version oldVersion = new Version(1, 45, 4);
    static readonly JavaScriptSerializer json = new JavaScriptSerializer();
    const string server = "ump_server.exe";

    static void Check(bool passed, string message) {
        if (!passed) throw new Exception(message);
    }

    static string Hash(string path) {
        using (var file = File.OpenRead(path))
        using (var sha = SHA256.Create())
            return BitConverter.ToString(sha.ComputeHash(file)).Replace("-", "").ToLowerInvariant();
    }

    static void Reject(Action action, string message) {
        try { action(); }
        catch (InvalidDataException) { return; }
        catch (IOException) { return; }
        catch (UnauthorizedAccessException) { return; }
        throw new Exception(message);
    }

    static GatewayRelease ReleaseFor(string archive, Version version) {
        string tag = "v" + version.ToString(3);
        var assets = new[] { new { name = "UmediaPlus-Gateway-Windows-x64.zip", state = "uploaded",
            size = new FileInfo(archive).Length, digest = "sha256:" + Hash(archive),
            browser_download_url = "https://github.com/beanbo/UmediaPlus/releases/download/" + tag + "/UmediaPlus-Gateway-Windows-x64.zip" } };
        string metadata = json.Serialize(new { tag_name = tag, draft = false, prerelease = false, assets = assets });
        Reject(() => GatewayUpdate.ParseRelease(metadata.Replace("https://github.com/", "https://example.com/")),
            "Foreign download host accepted.");
        Reject(() => GatewayUpdate.ParseRelease(metadata.Replace("\"draft\":false", "\"draft\":true")), "Draft release accepted.");
        return GatewayUpdate.ParseRelease(metadata);
    }

    static void SeedSettings(string path) {
        Func<string, string> protect = text => Convert.ToBase64String(ProtectedData.Protect(
            Encoding.UTF8.GetBytes(text), null, DataProtectionScope.CurrentUser));
        new XElement("gateway", new XElement("provider", "OpenAI"),
            new XElement("apiKey", protect("test-provider-key")), new XElement("tmdb", protect("test-tmdb-key")),
            new XElement("code", protect("01234567")), new XElement("mediaToken", protect("0123456789abcdef0123456789abcdef")),
            new XElement("auto", "1")).Save(path);
    }

    static string OldInstall(string root) {
        Directory.CreateDirectory(root);
        string exe = Path.Combine(root, GatewayUpdate.Executable);
        using (var compiler = new CSharpCodeProvider()) {
            var args = new CompilerParameters { GenerateExecutable = true, OutputAssembly = exe };
            var result = compiler.CompileAssemblyFromSource(args,
                "[assembly: System.Reflection.AssemblyVersion(\"1.45.4.0\")]" +
                "public static class OldGateway { public static void Main() {} }");
            Check(!result.Errors.HasErrors, "Could not build test launcher.");
        }
        File.WriteAllText(Path.Combine(root, server), "old server");
        File.WriteAllText(Path.Combine(root, "unrelated.txt"), "keep this file");
        return root;
    }

    static void LaunchTransactionTests(string sandbox, string archive) {
        string user = Path.Combine(sandbox, "profile");
        Directory.CreateDirectory(Path.Combine(user, "releases"));
        string settings = Path.Combine(user, "settings.xml");
        SeedSettings(settings);
        string untouched = Hash(settings);
        var updater = new GatewayUpdate(user);
        string sample = Path.Combine(sandbox, "candidate.exe");
        using (var zip = ZipFile.OpenRead(archive))
            zip.GetEntry("UmediaPlus-Gateway/UmediaGateway.exe").ExtractToFile(sample);
        var target = GatewayUpdate.VersionOf(sample);
        Check(target > oldVersion, "Use a gateway release newer than the test baseline.");
        var release = ReleaseFor(archive, target);
        Check(release != null && release.Version == target, "Valid release metadata did not parse.");

        var broken = new GatewayRelease(release.Version, release.Url, release.Size, new String('0', 64));
        Reject(() => updater.StageVerified(broken, oldVersion, archive, Path.Combine(sandbox, "wrong-hash")),
            "A ZIP with a wrong digest was accepted.");
        string invalidArchive = Path.Combine(sandbox, "bad-path.zip");
        using (var zip = ZipFile.Open(invalidArchive, ZipArchiveMode.Create))
            zip.CreateEntry("UmediaPlus-Gateway/../outside.txt");
        Reject(() => GatewayUpdate.Extract(invalidArchive, Path.Combine(sandbox, "extract")),
            "An escaping path was accepted.");

        string install = OldInstall(Path.Combine(sandbox, "portable"));
        string candidate = updater.StageVerified(release, oldVersion, archive, Path.Combine(sandbox, "unpacked"));
        updater.PrepareInstall(candidate, install, true);
        updater.ApplyFiles(candidate, false);
        Check(GatewayUpdate.VersionOf(Path.Combine(install, GatewayUpdate.Executable)) == release.Version,
            "New launcher was not installed.");
        Check(Hash(Path.Combine(install, server)) == Hash(Path.Combine(candidate, server)), "Server file did not update.");
        Check(File.ReadAllText(Path.Combine(install, "unrelated.txt")) == "keep this file", "An unrelated file changed.");
        Check(Hash(settings) == untouched, "The user's DPAPI settings changed after updating.");

        string denied = OldInstall(Path.Combine(sandbox, "locked"));
        string pending = Path.Combine(user, "gateway-update-pending.txt");
        string second = updater.StageVerified(release, oldVersion, archive, Path.Combine(sandbox, "unpacked-locked"));
        updater.PrepareInstall(second, denied, true);
        string lockedExe = Path.Combine(denied, GatewayUpdate.Executable);
        using (var hold = new FileStream(lockedExe, FileMode.Open, FileAccess.Read, FileShare.Read)) {
            Reject(() => updater.ApplyFiles(second, false), "A locked launcher did not cause an update failure.");
        }
        Check(File.ReadAllText(Path.Combine(denied, server)) == "old server", "The old server was not restored.");
        Check(GatewayUpdate.VersionOf(lockedExe) == oldVersion, "The old launcher was not restored.");
        Check(!File.Exists(pending), "Rollback left a pending transaction.");
        Check(Hash(settings) == untouched, "The user's DPAPI settings changed after rollback.");

        string interrupted = updater.StageVerified(release, oldVersion, archive, Path.Combine(sandbox, "unpacked-recovery"));
        updater.PrepareInstall(interrupted, denied, true);
        var backup = Directory.CreateDirectory(Path.Combine(interrupted, "backup"));
        File.Copy(Path.Combine(denied, server), Path.Combine(backup.FullName, server));
        File.Copy(Path.Combine(interrupted, server), Path.Combine(denied, server), true);
        File.WriteAllText(Path.Combine(interrupted, "update.json"), json.Serialize(new {
            Install = denied, Restart = true, Files = new[] { server }, BackedUp = new[] { server }
        }));
        File.WriteAllText(pending, Path.GetFileName(interrupted));
        updater.ApplyFiles(interrupted, true);
        Check(File.ReadAllText(Path.Combine(denied, server)) == "old server" && !File.Exists(pending),
            "Interruption recovery failed to restore the previous server.");
        Check(Hash(settings) == untouched, "The user's DPAPI settings changed after interruption recovery.");
        Console.WriteLine("Passed: release validation, stable-path update, rollback, recovery and encrypted settings.");
    }

    static int Main(string[] args) {
        string sandbox = Path.Combine(Path.GetTempPath(), "umedia-gateway-tests-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(sandbox);
        try {
            if (args[0] == "--live") {
                string user = Path.Combine(sandbox, "profile");
                Directory.CreateDirectory(user);
                string settings = Path.Combine(user, "settings.xml");
                SeedSettings(settings);
                string untouched = Hash(settings);
                string install = OldInstall(Path.Combine(sandbox, "portable"));
                var updater = new GatewayUpdate(user);
                var release = updater.Check(oldVersion, install);
                Check(release != null, "GitHub has no newer gateway than the test baseline.");
                string slot = updater.Prepare(release, oldVersion);
                Check(slot != null, "The GitHub archive contains no new launcher.");
                updater.PrepareInstall(slot, install, true);
                updater.ApplyFiles(slot, false);
                Check(GatewayUpdate.VersionOf(Path.Combine(install, GatewayUpdate.Executable)) > oldVersion &&
                    Hash(settings) == untouched, "Live update did not install the new version and preserve settings.");
                Console.WriteLine("Downloaded and installed the verified gateway archive from GitHub in the test profile.");
            } else {
                LaunchTransactionTests(sandbox, Path.GetFullPath(args[0]));
            }
            return 0;
        } finally { Directory.Delete(sandbox, true); }
    }
}
