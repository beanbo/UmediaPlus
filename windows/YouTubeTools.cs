using System;
using System.IO;
using System.IO.Compression;
using System.Net;
using System.Security.Cryptography;
using System.Threading.Tasks;

internal static class YouTubeTools {
    internal static async Task Install(string dir) {
        Directory.CreateDirectory(dir);
        string temporary = Path.Combine(dir, Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(temporary);
        try {
            ServicePointManager.SecurityProtocol |= SecurityProtocolType.Tls12;
            await Download(temporary, "yt-dlp.exe", "https://github.com/yt-dlp/yt-dlp/releases/download/2026.11.23/yt-dlp.exe",
                "622ed48023cac1daa52a3bf3a6ac38f03514de214b5f0fa069389fd0f6d17e5c");
            await Download(temporary, "deno.zip", "https://github.com/denoland/deno/releases/download/v2.9.8/deno-x86_64-pc-windows-msvc.zip",
                "cba84b26e0df5ae7f74fc66b86a95b866872a86292ebd84fa1e959927edd93bf");
            using (var zip = ZipFile.OpenRead(Path.Combine(temporary,"deno.zip")))
                zip.GetEntry("deno.exe").ExtractToFile(Path.Combine(temporary,"deno.exe"));
            foreach (string name in new[]{"yt-dlp.exe","deno.exe"}) {
                var target=Path.Combine(dir,name); var file=Path.Combine(temporary,name);
                if (File.Exists(target)) File.Replace(file,target,null); else File.Move(file,target);
            }
        } finally {
            foreach (string name in new[]{"yt-dlp.exe","deno.zip","deno.exe"}) File.Delete(Path.Combine(temporary,name));
            Directory.Delete(temporary);
        }
    }
    static async Task Download(string dir,string name,string url,string expected) {
        var path = Path.Combine(dir,name);
        using (var client = new WebClient()) await client.DownloadFileTaskAsync(new Uri(url),path);
        using (var file = File.OpenRead(path)) using (var sha = SHA256.Create()) {
            string actual = BitConverter.ToString(sha.ComputeHash(file)).Replace("-","");
            if (!actual.Equals(expected,StringComparison.OrdinalIgnoreCase)) throw new InvalidDataException("Проверка SHA-256 не прошла для "+name);
        }
    }
}
