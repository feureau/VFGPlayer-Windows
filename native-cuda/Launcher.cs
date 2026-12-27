using System;
using System.Diagnostics;
using System.IO;
using System.Windows.Forms;
using System.Web.Script.Serialization;
using System.Collections.Generic;

static class Launcher {
    [STAThread]
    static int Main(string[] args) {
        try {
            string root = AppDomain.CurrentDomain.BaseDirectory;
            string exe = Path.Combine(root, @"build\mpv\mpv.exe");
            string[] paths = File.ReadAllLines(Path.Combine(root, @"build\runtime.txt"));
            if (!File.Exists(exe) || !File.Exists(Path.Combine(root, @"build\mpv\vfg_cuda.dll"))
                || !File.Exists(Path.Combine(root, @"build\mpv\libass-9.dll"))
                || !File.Exists(Path.Combine(paths[0], "nvVFXVideoFrameGeneration.dll")))
                throw new IOException("Native player or Maxine runtime missing. Run build.ps1.");
            string movie = null;
            int target = 60;
            string quality = "medium";
            string prefs = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                                        @"VFGPlayer\preferences.json");
            if (File.Exists(prefs)) {
                var config = new JavaScriptSerializer().Deserialize<Dictionary<string,object>>(File.ReadAllText(prefs));
                object v;
                if (config.TryGetValue("target", out v) && Convert.ToString(v) == "120") target = 120;
                if (config.TryGetValue("quality", out v)) {
                    string q = Convert.ToString(v).ToLowerInvariant();
                    if (q == "low" || q == "high") quality = q;
                }
            }
            foreach (string arg in args) {
                if (arg == "--60") target = 60;
                else if (arg == "--120") target = 120;
                else if (arg == "--low" || arg == "--medium" || arg == "--high") quality = arg.Substring(2);
                else if (movie == null) movie = Path.GetFullPath(arg);
                else throw new ArgumentException("Choose one local movie at a time.");
            }
            if (movie == null) {
                using (var picker = new OpenFileDialog()) {
                    picker.Filter = "Video files|*.mkv;*.mp4;*.mov;*.webm;*.m4v|All files|*.*";
                    picker.RestoreDirectory = true;
                    if (picker.ShowDialog() != DialogResult.OK) return 0;
                    movie = picker.FileName;
                }
            }
            if (!File.Exists(movie) || movie.Contains("\"")) throw new IOException("Choose an existing movie.");
            var info = new ProcessStartInfo(exe) {
                UseShellExecute = false, CreateNoWindow = true, WorkingDirectory = root,
                Arguments = "--no-config --load-scripts=no --no-terminal --vo=gpu-next --gpu-api=vulkan " +
                    "--hwdec=nvdec --vf=vfg_cuda=target=" + target + ":quality=" + quality +
                    " --video-sync=display-resample --hr-seek=yes --interpolation=no --framedrop=vo -- \"" + movie + "\""
            };
            info.EnvironmentVariables["PATH"] = paths[0] + ";" +
                Path.Combine(root, @"build\deps\ucrt64\bin") + ";" + paths[1] + ";" + Environment.GetEnvironmentVariable("PATH");
            using (Process mpv = Process.Start(info)) {
                mpv.WaitForExit();
                if (mpv.ExitCode != 0)
                    throw new InvalidOperationException("Native mpv exited with code 0x" + mpv.ExitCode.ToString("X8") +
                        ". Try the standard VFGPlayer launcher for this file.");
            }
            return 0;
        } catch (Exception ex) {
            MessageBox.Show(ex.Message, "VFG Native CUDA", MessageBoxButtons.OK, MessageBoxIcon.Error);
            return 1;
        }
    }
}
