using System;
using System.Collections;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Net;
using System.Reflection;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;
using System.Web.Script.Serialization;

internal sealed class GatewayRelease {
    public readonly Version Version;
    public readonly Uri Url;
    public readonly long Size;
    public readonly string Digest;

    public GatewayRelease(Version version, Uri url, long size, string digest) {
        Version = version;
        Url = url;
        Size = size;
        Digest = digest;
    }
}

internal sealed class GatewayUpdate {
    const string api = "https://api.github.com/repos/beanbo/UmediaPlus/releases/";
    const string assets = "https://github.com/beanbo/UmediaPlus/releases/download/";
    const string archiveName = "UmediaPlus-Gateway-Windows-x64.zip";
    const string packageDirectory = "UmediaPlus-Gateway/";
    const string manifestName = "gateway-release.json";
    const string runnerName = "gateway-update-runner.exe";
    internal const string Executable = "UmediaGateway.exe";
    const long maxArchive = 64 * 1024 * 1024;
    const long maxExpanded = 256 * 1024 * 1024;
    const int maxMetadata = 1024 * 1024;
    static readonly Regex tagPattern = new Regex(@"^v(0|[1-9][0-9]{0,5})\.(0|[1-9][0-9]{0,5})\.(0|[1-9][0-9]{0,5})\z");
    static readonly Regex shaPattern = new Regex(@"^[a-f0-9]{64}\z", RegexOptions.IgnoreCase);
    static readonly Regex slotPattern = new Regex(@"^v[0-9]{1,6}\.[0-9]{1,6}\.[0-9]{1,6}-[a-f0-9]{32}\z");
    static readonly Regex pathPart = new Regex(@"^[a-zA-Z0-9_+-]+(?:\.[a-zA-Z0-9_+-]+)*\z");
    static readonly Regex reserved = new Regex(@"^(?:con|prn|aux|nul|com[0-9]|lpt[0-9])(?:\.|$)", RegexOptions.IgnoreCase);
    static readonly string[] required = { Executable, "ump_server.exe", "libgcc_s_seh-1.dll",
        "libstdc++-6.dll", "libwinpthread-1.dll", "data/catalog.json", "data/catalog_facts.json" };
    readonly string releases;
    readonly string pending;

    public GatewayUpdate(string userDir) {
        releases = Path.GetFullPath(Path.Combine(userDir, "releases"));
        pending = Path.Combine(userDir, "gateway-update-pending.txt");
    }

    internal static Version VersionOf(string exe) {
        var version = AssemblyName.GetAssemblyName(exe).Version;
        return new Version(version.Major, version.Minor, version.Build);
    }

    static string Hash(string file) {
        using (var stream = File.OpenRead(file))
        using (var sha = SHA256.Create())
            return BitConverter.ToString(sha.ComputeHash(stream)).Replace("-", "").ToLowerInvariant();
    }

    internal static GatewayRelease ParseRelease(string json) {
        var obj = new JavaScriptSerializer().Deserialize<Dictionary<string, object>>(json);
        object draft, prerelease, name, items;
        if (obj == null || !obj.TryGetValue("draft", out draft) || !Equals(draft, false)
            || !obj.TryGetValue("prerelease", out prerelease) || !Equals(prerelease, false)
            || !obj.TryGetValue("tag_name", out name) || !(name is string) || !tagPattern.IsMatch((string)name)
            || !obj.TryGetValue("assets", out items) || !(items is IList))
            throw new InvalidDataException("У GitHub нет проверяемого основного релиза.");
        string tag = (string)name;
        var expected = assets + tag + "/" + archiveName;
        GatewayRelease release = null;
        foreach (var entry in (IList)items) {
            var value = entry as Dictionary<string, object>;
            object assetName, state, url, hash, size;
            if (value == null || !value.TryGetValue("name", out assetName) || !Equals(assetName, archiveName)) continue;
            if (release != null || !value.TryGetValue("state", out state) || !Equals(state, "uploaded")
                || !value.TryGetValue("browser_download_url", out url) || !Equals(url, expected)
                || !value.TryGetValue("digest", out hash) || !(hash is string) || !((string)hash).StartsWith("sha256:", StringComparison.Ordinal)
                || !value.TryGetValue("size", out size) || !(size is int || size is long))
                throw new InvalidDataException("GitHub вернул неподходящий архив шлюза.");
            string digest = ((string)hash).Substring(7).ToLowerInvariant();
            long length = Convert.ToInt64(size);
            if (!shaPattern.IsMatch(digest) || length <= 0 || length > maxArchive)
                throw new InvalidDataException("У архива шлюза нет корректного размера или контрольной суммы.");
            release = new GatewayRelease(new Version(tag.Substring(1)), new Uri(expected), length, digest);
        }
        return release;
    }

    static bool IsDownloadHost(Uri uri) {
        return uri.Scheme == "https" && uri.IsDefaultPort && uri.UserInfo.Length == 0 &&
            (uri.Host == "github.com" || uri.Host == "release-assets.githubusercontent.com" ||
            uri.Host == "objects.githubusercontent.com" || uri.Host == "github-releases.githubusercontent.com");
    }

    static HttpWebResponse Get(Uri uri, bool allowRedirects) {
        ServicePointManager.SecurityProtocol |= SecurityProtocolType.Tls12;
        for (int redirects = 0; redirects < 5; redirects++) {
            var request = (HttpWebRequest)WebRequest.Create(uri);
            request.UserAgent = "UmediaPlus-Gateway";
            request.Accept = allowRedirects ? "application/octet-stream" : "application/vnd.github+json";
            request.AllowAutoRedirect = false;
            request.Timeout = 15000;
            request.ReadWriteTimeout = 15000;
            var response = (HttpWebResponse)request.GetResponse();
            if (response.StatusCode == HttpStatusCode.OK) return response;
            using (response) {
                var location = response.Headers["Location"];
                Uri target;
                if (!allowRedirects || (int)response.StatusCode < 300 || (int)response.StatusCode >= 400
                    || !Uri.TryCreate(uri, location, out target) || !IsDownloadHost(target))
                    throw new InvalidDataException("GitHub вернул неподходящий адрес загрузки.");
                uri = target;
            }
        }
        throw new InvalidDataException("GitHub перенаправил загрузку слишком много раз.");
    }

    static long CopyLimited(Stream from, Stream to, long limit) {
        var buffer = new byte[65536];
        long total = 0;
        for (int n; (n = from.Read(buffer, 0, buffer.Length)) != 0;) {
            if (n > limit - total) throw new InvalidDataException("Размер загруженных данных превышает ожидаемый.");
            to.Write(buffer, 0, n);
            total += n;
        }
        return total;
    }

    static GatewayRelease Fetch(string route) {
        using (var response = Get(new Uri(api + route), false))
        using (var stream = response.GetResponseStream())
        using (var data = new MemoryStream()) {
            CopyLimited(stream, data, maxMetadata);
            return ParseRelease(Encoding.UTF8.GetString(data.ToArray()));
        }
    }

    public GatewayRelease Check(Version installed, string installDir) {
        var release = Fetch("latest");
        if (release == null || release.Version <= installed) return null;
        var slot = ReadStamp(installDir);
        if (slot != null && slot.Digest == release.Digest) return null;
        try {
            var current = Fetch("tags/v" + installed.ToString(3));
            if (current != null && current.Digest == release.Digest) return null;
        } catch (WebException e) {
            using (var response = e.Response as HttpWebResponse) {
                if (response == null || response.StatusCode != HttpStatusCode.NotFound) throw;
            }
        }
        return release;
    }

    internal static void Extract(string archive, string destination) {
        var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        long expanded = 0;
        using (var zip = ZipFile.OpenRead(archive)) {
            if (zip.Entries.Count > 1000) throw new InvalidDataException("В архиве шлюза слишком много файлов.");
            foreach (var entry in zip.Entries) {
                if (entry.FullName == packageDirectory) continue;
                if (!entry.FullName.StartsWith(packageDirectory, StringComparison.Ordinal))
                    throw new InvalidDataException("В архиве найден файл вне папки шлюза.");
                string path = entry.FullName.Substring(packageDirectory.Length);
                bool directory = path.EndsWith("/", StringComparison.Ordinal);
                path = path.TrimEnd('/');
                var parts = path.Split('/');
                if (parts.Any(p => !pathPart.IsMatch(p) || reserved.IsMatch(p)))
                    throw new InvalidDataException("В архиве найден недопустимый путь.");
                var target = Path.Combine(destination, Path.Combine(parts));
                if (directory) {
                    if (entry.Length != 0) throw new InvalidDataException("Повреждённая папка в архиве шлюза.");
                    Directory.CreateDirectory(target);
                    continue;
                }
                if (!ManagedFile(path) || !seen.Add(path) || entry.Length > maxExpanded - expanded)
                    throw new InvalidDataException("В архиве обнаружены повторяющиеся файлы или превышен лимит размера.");
                Directory.CreateDirectory(Path.GetDirectoryName(target));
                using (var from = entry.Open())
                using (var to = new FileStream(target, FileMode.CreateNew, FileAccess.Write, FileShare.None)) {
                    if (CopyLimited(from, to, entry.Length) != entry.Length)
                        throw new InvalidDataException("Файл в архиве шлюза скачан не полностью.");
                }
                expanded += entry.Length;
            }
        }
        if (required.Any(file => !seen.Contains(file))) throw new InvalidDataException("Архив не содержит все файлы шлюза.");
    }

    public string Prepare(GatewayRelease release, Version installed) {
        Directory.CreateDirectory(releases);
        if (IsReparse(releases)) throw new IOException("Папка обновлений шлюза перенаправлена.");
        string stage = Path.Combine(releases, ".stage-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(stage);
        try {
            string archive = Path.Combine(stage, "download.zip");
            using (var response = Get(release.Url, true))
            using (var from = response.GetResponseStream())
            using (var to = new FileStream(archive, FileMode.CreateNew, FileAccess.Write, FileShare.None)) {
                if (CopyLimited(from, to, release.Size) != release.Size)
                    throw new InvalidDataException("Размер ZIP не совпадает с данными релиза.");
            }
            return StageVerified(release, installed, archive, Path.Combine(stage, "unpacked"));
        } finally {
            if (Directory.Exists(stage) && Path.GetDirectoryName(Path.GetFullPath(stage)) == releases && !IsReparse(stage)) {
                try { Directory.Delete(stage, true); } catch (IOException) { } catch (UnauthorizedAccessException) { }
            }
        }
    }

    internal string StageVerified(GatewayRelease release, Version installed, string archive, string unpacked) {
        if (new FileInfo(archive).Length != release.Size || Hash(archive) != release.Digest)
            throw new InvalidDataException("Контрольная сумма ZIP не совпала с релизом GitHub.");
        Extract(archive, unpacked);
        string exe = Path.Combine(unpacked, Executable);
        Version version = VersionOf(exe);
        if (version <= installed) return null;
        if (version > release.Version) throw new InvalidDataException("Версия шлюза в ZIP не соответствует релизу.");
        string slotName = "v" + version.ToString(3) + "-" + Guid.NewGuid().ToString("N");
        File.WriteAllText(Path.Combine(unpacked, manifestName),
            new JavaScriptSerializer().Serialize(new Slot { Version = version.ToString(3),
                Digest = release.Digest, Launcher = Hash(exe) }), Encoding.UTF8);
        string dest = Path.Combine(releases, slotName);
        Directory.Move(unpacked, dest);
        return dest;
    }

    sealed class Slot {
        public string Version { get; set; }
        public string Digest { get; set; }
        public string Launcher { get; set; }
    }

    static bool IsReparse(string path) {
        return (File.GetAttributes(path) & FileAttributes.ReparsePoint) != 0;
    }

    static bool ManagedFile(string path) {
        if (required.Contains(path, StringComparer.OrdinalIgnoreCase) || path == manifestName ||
            path == "LICENSE" || path == "START-HERE.txt" || path == "Start-Gateway.cmd" ||
            path == "Enable-Preparation.cmd" || path == "tools/prepare_episode.py") return true;
        var parts = path.Split('/');
        return parts.Length == 2 && pathPart.IsMatch(parts[1]) && !reserved.IsMatch(parts[1]) &&
            ((parts[0] == "licenses" && parts[1].EndsWith(".txt", StringComparison.OrdinalIgnoreCase)) ||
             (parts[0] == "docs" && parts[1].EndsWith(".md", StringComparison.OrdinalIgnoreCase)) ||
             (parts[0] == "tools" && parts[1].EndsWith(".py", StringComparison.OrdinalIgnoreCase)));
    }

    static Slot ReadStamp(string path) {
        string root = Path.GetFullPath(path).TrimEnd(Path.DirectorySeparatorChar);
        string marker = Path.Combine(root, manifestName);
        if (!File.Exists(marker)) return null;
        try {
            if (IsReparse(root) || IsReparse(marker) || new FileInfo(marker).Length > 4096) return null;
            var slot = new JavaScriptSerializer().Deserialize<Slot>(File.ReadAllText(marker));
            if (slot == null || slot.Digest == null || !shaPattern.IsMatch(slot.Digest) ||
                slot.Launcher == null || !shaPattern.IsMatch(slot.Launcher)
                || !required.All(file => File.Exists(Path.Combine(root, file)))) return null;
            string exe = Path.Combine(root, Executable);
            if (IsReparse(exe) || Hash(exe) != slot.Launcher || VersionOf(exe).ToString(3) != slot.Version) return null;
            return slot;
        } catch (IOException) { return null; }
          catch (UnauthorizedAccessException) { return null; }
          catch (ArgumentException) { return null; }
          catch (InvalidOperationException) { return null; }
          catch (BadImageFormatException) { return null; }
    }

    bool IsSlot(string directory) {
        directory = Path.GetFullPath(directory).TrimEnd(Path.DirectorySeparatorChar);
        return string.Equals(Path.GetDirectoryName(directory), releases, StringComparison.OrdinalIgnoreCase)
            && slotPattern.IsMatch(Path.GetFileName(directory)) && Directory.Exists(directory)
            && !IsReparse(releases) && !IsReparse(directory);
    }

    sealed class Recipe {
        public string Install { get; set; }
        public bool Restart { get; set; }
        public string[] Files { get; set; }
        public string[] BackedUp { get; set; }
    }

    static void WriteAtomic(string file, string content) {
        string temp = file + "." + Guid.NewGuid().ToString("N");
        try {
            File.WriteAllText(temp, content, new UTF8Encoding(false));
            if (File.Exists(file)) File.Replace(temp, file, null);
            else File.Move(temp, file);
        } finally { if (File.Exists(temp)) File.Delete(temp); }
    }

    static string FileIn(string place, string path) {
        if (!ManagedFile(path)) throw new InvalidDataException("Недопустимый файл обновления шлюза.");
        var parts = path.Split('/');
        var current = place;
        foreach (string part in parts) {
            current = Path.Combine(current, part);
            if ((Directory.Exists(current) || File.Exists(current)) && IsReparse(current))
                throw new IOException("Один из файлов шлюза перенаправлен.");
        }
        return current;
    }

    static void ReplaceFile(string source, string destination) {
        Directory.CreateDirectory(Path.GetDirectoryName(destination));
        string temp = destination + "." + Guid.NewGuid().ToString("N");
        try {
            File.Copy(source, temp);
            if (File.Exists(destination)) File.Replace(temp, destination, null);
            else File.Move(temp, destination);
        } finally { if (File.Exists(temp)) File.Delete(temp); }
    }

    static void Launch(string executable, string args) {
        using (var process = Process.Start(new ProcessStartInfo(executable, args) {
            WorkingDirectory = Path.GetDirectoryName(executable), UseShellExecute = false
        })) {
            if (process == null) throw new IOException("Windows не запустила программу обновления.");
        }
    }

    internal string PrepareInstall(string slot, string install, bool restart) {
        if (!IsSlot(slot) || ReadStamp(slot) == null) throw new InvalidDataException("Подготовленный архив шлюза повреждён.");
        if (File.Exists(pending)) throw new IOException("Предыдущее обновление шлюза ещё не завершено.");
        install = Path.GetFullPath(install).TrimEnd(Path.DirectorySeparatorChar);
        if (IsReparse(install) || !File.Exists(Path.Combine(install, Executable)))
            throw new IOException("Папка шлюза недоступна для обновления.");
        var recipe = new Recipe { Install = install, Restart = restart };
        var runner = Path.Combine(slot, runnerName);
        File.Copy(Path.Combine(install, Executable), runner);
        WriteAtomic(Path.Combine(slot, "update.json"), new JavaScriptSerializer().Serialize(recipe));
        return runner;
    }

    public void StartInstall(string slot, string install, bool restart) {
        Launch(PrepareInstall(slot, install, restart), "--apply-update");
    }

    public bool ResumeInterrupted(string install) {
        if (!File.Exists(pending)) return false;
        string slotName = File.ReadAllText(pending).Trim();
        if (!slotPattern.IsMatch(slotName)) throw new InvalidDataException("Не удалось прочитать данные незавершённого обновления.");
        string slot = Path.Combine(releases, slotName);
        if (!IsSlot(slot)) throw new InvalidDataException("Копия для восстановления шлюза недоступна.");
        var recipe = ReadRecipe(slot);
        if (!string.Equals(Path.GetFullPath(install).TrimEnd(Path.DirectorySeparatorChar), recipe.Install, StringComparison.OrdinalIgnoreCase))
            throw new IOException("Для восстановления откройте шлюз из папки, где его обновляли.");
        Launch(Path.Combine(slot, runnerName), "--recover-update");
        return true;
    }

    static Recipe ReadRecipe(string slot) {
        var path = Path.Combine(slot, "update.json");
        if (IsReparse(path) || new FileInfo(path).Length > maxMetadata) throw new InvalidDataException("Повреждены данные обновления.");
        var recipe = new JavaScriptSerializer().Deserialize<Recipe>(File.ReadAllText(path));
        if (!Path.IsPathRooted(recipe.Install) || IsReparse(recipe.Install))
            throw new InvalidDataException("Недопустимая папка установки шлюза.");
        return recipe;
    }

    internal void ApplyFiles(string slot, bool recovery) {
        slot = Path.GetFullPath(slot).TrimEnd(Path.DirectorySeparatorChar);
        if (!IsSlot(slot) || ReadStamp(slot) == null) throw new InvalidDataException("Архив обновления шлюза повреждён.");
        if (recovery && (!File.Exists(pending) || File.ReadAllText(pending).Trim() != Path.GetFileName(slot)))
            throw new InvalidDataException("Для этого архива нет незавершённого обновления.");
        var recipe = ReadRecipe(slot);
        string backup = Path.Combine(slot, "backup");
        var serializer = new JavaScriptSerializer();
        bool journaled = recovery;
        try {
            if (!recovery) {
                if (File.Exists(pending)) throw new IOException("Уже есть незавершённое обновление.");
                if (VersionOf(Path.Combine(slot, Executable)) <= VersionOf(Path.Combine(recipe.Install, Executable)))
                    throw new InvalidDataException("Версия шлюза в архиве уже установлена.");
                recipe.Files = Directory.GetFiles(slot, "*", SearchOption.AllDirectories)
                    .Select(file => file.Substring(slot.Length + 1).Replace('\\', '/')).Where(ManagedFile)
                    .OrderBy(file => string.Equals(file, Executable, StringComparison.OrdinalIgnoreCase)).ToArray();
                recipe.BackedUp = recipe.Files.Where(file => File.Exists(FileIn(recipe.Install, file))).ToArray();
                Directory.CreateDirectory(backup);
                foreach (string file in recipe.BackedUp) ReplaceFile(FileIn(recipe.Install, file), FileIn(backup, file));
                WriteAtomic(Path.Combine(slot, "update.json"), serializer.Serialize(recipe));
                WriteAtomic(pending, Path.GetFileName(slot));
                journaled = true;
                foreach (string file in recipe.Files) ReplaceFile(FileIn(slot, file), FileIn(recipe.Install, file));
                File.Delete(pending);
                return;
            }
        } catch {
            if (!journaled) throw;
            Restore(recipe, backup);
            throw;
        }
        Restore(recipe, backup);
    }

    void Restore(Recipe recipe, string backup) {
        if (recipe.Files == null || recipe.BackedUp == null) throw new InvalidDataException("Резервная копия шлюза недоступна.");
        foreach (string file in recipe.Files) {
            string dest = FileIn(recipe.Install, file);
            if (recipe.BackedUp.Contains(file, StringComparer.OrdinalIgnoreCase)) {
                string original = FileIn(backup, file);
                if (!File.Exists(dest) || Hash(dest) != Hash(original)) ReplaceFile(original, dest);
            }
            else if (File.Exists(dest)) File.Delete(dest);
        }
        File.Delete(pending);
    }

    public void FinishInstall(string slot, bool recovery) {
        slot = Path.GetFullPath(slot).TrimEnd(Path.DirectorySeparatorChar);
        if (!IsSlot(slot)) throw new InvalidDataException("Папка подготовленного обновления недоступна.");
        var recipe = ReadRecipe(slot);
        bool updated = false;
        try {
            ApplyFiles(slot, recovery);
            updated = !recovery;
        } catch {
            if (File.Exists(pending)) throw;
        }
        Launch(Path.Combine(recipe.Install, Executable),
            "--wait-update " + (updated ? "--updated" : "--update-restored") + (recipe.Restart ? " --start" : ""));
    }
}
