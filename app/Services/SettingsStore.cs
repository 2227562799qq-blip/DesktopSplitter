using System.IO;
using System.Text.Json;
using DesktopSplitter.Models;

namespace DesktopSplitter.Services;

/// <summary>Reads/writes %APPDATA%\DesktopSplitter\settings.json (last applied UI state).</summary>
public static class SettingsStore
{
    private static readonly JsonSerializerOptions Options = new()
    {
        WriteIndented = true,
    };

    public static string Directory =>
        Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData), "DesktopSplitter");

    public static string FilePath => Path.Combine(Directory, "settings.json");

    public static AppSettings? Load()
    {
        try
        {
            if (!File.Exists(FilePath)) return null;
            using var stream = new FileStream(FilePath, FileMode.Open, FileAccess.Read,
                                               FileShare.Read | FileShare.Delete);
            return JsonSerializer.Deserialize<AppSettings>(stream, Options);
        }
        catch
        {
            // A corrupt settings file must never stop the app from starting.
            return null;
        }
    }

    public static void Save(AppSettings settings)
    {
        System.IO.Directory.CreateDirectory(Directory);
        string temporary = Path.Combine(Directory, $"settings-{Guid.NewGuid():N}.tmp");
        try
        {
            using (var stream = new FileStream(temporary, FileMode.CreateNew, FileAccess.Write))
            {
                JsonSerializer.Serialize(stream, settings, Options);
                stream.Flush(flushToDisk: true);
            }
            File.Move(temporary, FilePath, overwrite: true);
        }
        finally
        {
            File.Delete(temporary);
        }
    }
}
