using System;
using System.Diagnostics;
using System.IO;
using System.Windows.Forms;
using System.Reflection;
[assembly: AssemblyTitle("VFG Player")]
[assembly: AssemblyProduct("VFG Player")]
[assembly: AssemblyDescription("Movie playback with mpv and Maxine VFG")]
class Launcher {
    [STAThread]
    static void Main(string[] args) {
        try {
            string root = AppDomain.CurrentDomain.BaseDirectory;
            string action = "settings";
            if (args.Length > 0) {
                string movie = Path.GetFullPath(args[0]);
                if (!File.Exists(movie) || movie.Contains("\""))
                    throw new IOException("Choose an existing local movie file.");
                action = "play \"" + movie + "\"";
            }
            var start = new ProcessStartInfo(Path.Combine(root, @".venv\Scripts\pythonw.exe"),
                                             "-I player.py " + action);
            start.WorkingDirectory = root;
            start.UseShellExecute = false;
            Process.Start(start);
        } catch (Exception ex) {
            MessageBox.Show(ex.Message, "VFG Player");
        }
    }
}
