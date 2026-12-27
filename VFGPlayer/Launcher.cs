using System;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Windows.Forms;

[assembly: AssemblyTitle("VFG Player")]
[assembly: AssemblyProduct("VFG Player")]
[assembly: AssemblyDescription("Movie playback with mpv and Maxine VFG")]

class Launcher {
    static string FindOnPath(string exeName) {
        string pathEnv = Environment.GetEnvironmentVariable("PATH") ?? "";
        foreach (string dir in pathEnv.Split(';')) {
            if (string.IsNullOrWhiteSpace(dir)) continue;
            try {
                string candidate = Path.Combine(dir.Trim(), exeName);
                if (File.Exists(candidate)) return candidate;
            } catch {
                // Ignore malformed PATH entries.
            }
        }
        return null;
    }

    static Tuple<string, string> ResolvePythonW() {
        string localVenv = Path.Combine(AppDomain.CurrentDomain.BaseDirectory, @".venv\Scripts\pythonw.exe");
        if (File.Exists(localVenv)) {
            return Tuple.Create(localVenv, "");
        }

        string onPath = FindOnPath("pythonw.exe");
        if (onPath != null) {
            return Tuple.Create(onPath, "");
        }

        string localPrograms = Path.Combine(
            Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
            @"Programs\Python");
        if (Directory.Exists(localPrograms)) {
            var match = Directory.GetDirectories(localPrograms, "Python3*")
                .OrderByDescending(d => d, StringComparer.OrdinalIgnoreCase)
                .Select(d => Path.Combine(d, "pythonw.exe"))
                .FirstOrDefault(File.Exists);
            if (match != null) {
                return Tuple.Create(match, "");
            }
        }

        string pyw = FindOnPath("pyw.exe");
        if (pyw != null) {
            return Tuple.Create(pyw, "-3 ");
        }

        throw new FileNotFoundException(
            "Could not find 64-bit pythonw.exe. Install Python 3.12+ x64 and ensure it is on PATH.");
    }

    [STAThread]
    static void Main(string[] args) {
        try {
            string root = AppDomain.CurrentDomain.BaseDirectory;
            string action = "settings";
            if (args.Length > 0) {
                string movie = Path.GetFullPath(args[0]);
                if (!File.Exists(movie) || movie.Contains("\"")) {
                    throw new IOException("Choose an existing local movie file.");
                }
                action = "play \"" + movie + "\"";
            }

            Tuple<string, string> python = ResolvePythonW();
            var start = new ProcessStartInfo(
                python.Item1,
                python.Item2 + "-I player.py " + action);
            start.WorkingDirectory = root;
            start.UseShellExecute = false;
            Process.Start(start);
        } catch (Exception ex) {
            MessageBox.Show(ex.Message, "VFG Player");
        }
    }
}
