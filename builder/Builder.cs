// Shoot Many Robots Recomp - Builder.
// A window around build_game.bat: pick the extracted game folder and an output folder, then
// it runs the script, shows its progress and log, and offers to start the game at the end.
// Build with build_builder.bat (uses the C# compiler that ships with Windows / .NET Framework 4).
using System;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.RegularExpressions;
using System.Windows.Forms;

[assembly: System.Reflection.AssemblyTitle("Shoot Many Robots Recomp Builder")]
[assembly: System.Reflection.AssemblyProduct("Shoot Many Robots Recomp")]
[assembly: System.Reflection.AssemblyVersion("0.1.0.0")]
[assembly: System.Reflection.AssemblyFileVersion("0.1.0.0")]

namespace SmrBuilder
{
    static class Program
    {
        [DllImport("user32.dll")]
        static extern bool SetProcessDPIAware();

        [STAThread]
        static void Main()
        {
            try { SetProcessDPIAware(); } catch { }
            Application.EnableVisualStyles();
            Application.SetCompatibleTextRenderingDefault(false);
            Application.Run(new BuilderForm());
        }
    }

    class BuilderForm : Form
    {
        const string Version = "0.1";
        const int Steps = 6;

        readonly string baseDir = AppDomain.CurrentDomain.BaseDirectory.TrimEnd('\\');
        readonly string script;
        readonly string logPath;

        TextBox gameBox, outBox, logBox;
        Button gameBrowse, outBrowse, buildButton, cancelButton, launchButton, openButton;
        Label stepLabel;
        ProgressBar progress;
        Process proc;
        StreamWriter logFile;
        int step;
        bool cancelled;
        string lastError;
        static readonly Regex StepRx = new Regex(@"^\[(\d)/" + Steps + @"\]\s*(.*)$");
        static readonly Regex NinjaRx = new Regex(@"^\[(\d+)/(\d+)\]");

        public BuilderForm()
        {
            script = FindScript();
            logPath = Path.Combine(baseDir, "builder_log.txt");

            Text = "Shoot Many Robots Recomp - Builder v" + Version;
            try { Icon = Icon.ExtractAssociatedIcon(Application.ExecutablePath); } catch { }
            Font = new Font("Segoe UI", 9f);
            AutoScaleMode = AutoScaleMode.Dpi;
            ClientSize = new Size(760, 560);
            MinimumSize = new Size(600, 440);
            StartPosition = FormStartPosition.CenterScreen;

            var layout = new TableLayoutPanel { Dock = DockStyle.Fill, Padding = new Padding(12), ColumnCount = 3, RowCount = 7 };
            layout.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            layout.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));
            layout.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            for (int i = 0; i < 6; i++)
                layout.RowStyles.Add(new RowStyle(SizeType.AutoSize));
            layout.RowStyles.Add(new RowStyle(SizeType.Percent, 100));
            Controls.Add(layout);

            var intro = new Label
            {
                AutoSize = true,
                MaximumSize = new Size(720, 0),
                Margin = new Padding(3, 0, 3, 10),
                Text = "Builds ShootManyRobots.exe from your own copy of the Xbox 360 game. Choose the extracted game " +
                       "folder (the one that contains default.xex and Data). Needs Visual Studio 2022 Build Tools with " +
                       "\"Desktop development with C++\" (incl. C++ Clang tools) and Python 3 - see README.md.",
            };
            layout.Controls.Add(intro, 0, 0);
            layout.SetColumnSpan(intro, 3);

            layout.Controls.Add(MakeLabel("Game folder:"), 0, 1);
            gameBox = new TextBox { Dock = DockStyle.Fill };
            layout.Controls.Add(gameBox, 1, 1);
            gameBrowse = new Button { Text = "Browse...", AutoSize = true };
            gameBrowse.Click += delegate { Browse(gameBox, "Choose the extracted game folder (contains default.xex and Data)"); };
            layout.Controls.Add(gameBrowse, 2, 1);

            layout.Controls.Add(MakeLabel("Output folder:"), 0, 2);
            outBox = new TextBox { Dock = DockStyle.Fill, Text = Path.Combine(baseDir, "ShootManyRobots") };
            layout.Controls.Add(outBox, 1, 2);
            outBrowse = new Button { Text = "Browse...", AutoSize = true };
            outBrowse.Click += delegate { Browse(outBox, "Choose where ShootManyRobots.exe should go"); };
            layout.Controls.Add(outBrowse, 2, 2);

            var buttons = new FlowLayoutPanel { AutoSize = true, Dock = DockStyle.Fill, Margin = new Padding(0, 8, 0, 4) };
            buildButton = new Button { Text = "Build", AutoSize = true, Padding = new Padding(16, 2, 16, 2) };
            buildButton.Click += delegate { StartBuild(); };
            cancelButton = new Button { Text = "Cancel", AutoSize = true, Enabled = false };
            cancelButton.Click += delegate { CancelBuild(); };
            launchButton = new Button { Text = "Play", AutoSize = true, Visible = false };
            launchButton.Click += delegate { Launch(); };
            openButton = new Button { Text = "Open output folder", AutoSize = true, Visible = false };
            openButton.Click += delegate { Process.Start("explorer.exe", "\"" + outBox.Text + "\""); };
            buttons.Controls.AddRange(new Control[] { buildButton, cancelButton, launchButton, openButton });
            layout.Controls.Add(buttons, 0, 3);
            layout.SetColumnSpan(buttons, 3);

            stepLabel = new Label { AutoSize = true, Text = "Ready.", Margin = new Padding(3, 4, 3, 4) };
            layout.Controls.Add(stepLabel, 0, 4);
            layout.SetColumnSpan(stepLabel, 3);

            progress = new ProgressBar { Dock = DockStyle.Fill, Maximum = 1000, Height = 18 };
            layout.Controls.Add(progress, 0, 5);
            layout.SetColumnSpan(progress, 3);

            logBox = new TextBox
            {
                Dock = DockStyle.Fill,
                Multiline = true,
                ReadOnly = true,
                ScrollBars = ScrollBars.Both,
                WordWrap = false,
                Font = new Font("Consolas", 9f),
                BackColor = SystemColors.Window,
            };
            layout.Controls.Add(logBox, 0, 6);
            layout.SetColumnSpan(logBox, 3);

            if (script == null)
            {
                AppendLog("Could not find source\\build_game.bat next to Builder.exe. Keep Builder.exe in the folder it was released in.");
                buildButton.Enabled = false;
            }
            FormClosing += OnClosing;
        }

        static Label MakeLabel(string text)
        {
            return new Label { Text = text, AutoSize = true, Anchor = AnchorStyles.Left, Margin = new Padding(3, 7, 3, 3) };
        }

        string FindScript()
        {
            foreach (var candidate in new[] { Path.Combine(baseDir, "source", "build_game.bat"), Path.Combine(baseDir, "build_game.bat"),
                                              Path.Combine(Path.GetDirectoryName(baseDir) ?? baseDir, "build_game.bat") })
                if (File.Exists(candidate))
                    return candidate;
            return null;
        }

        void Browse(TextBox box, string description)
        {
            using (var dlg = new FolderBrowserDialog { Description = description, ShowNewFolderButton = box == outBox })
            {
                if (Directory.Exists(box.Text))
                    dlg.SelectedPath = box.Text;
                if (dlg.ShowDialog(this) == DialogResult.OK)
                    box.Text = dlg.SelectedPath;
            }
        }

        void SetRunning(bool running)
        {
            buildButton.Enabled = !running;
            cancelButton.Enabled = running;
            gameBox.Enabled = outBox.Enabled = gameBrowse.Enabled = outBrowse.Enabled = !running;
            if (running)
                launchButton.Visible = openButton.Visible = false;
        }

        void StartBuild()
        {
            string game = gameBox.Text.Trim().Trim('"').TrimEnd('\\');
            string output = outBox.Text.Trim().Trim('"').TrimEnd('\\');
            if (!File.Exists(Path.Combine(game, "default.xex")))
            {
                MessageBox.Show(this, "default.xex was not found in that folder.\n\nChoose the extracted game folder: the one that contains default.xex and the Data folder.",
                                Text, MessageBoxButtons.OK, MessageBoxIcon.Warning);
                return;
            }
            if (output.Length == 0)
            {
                MessageBox.Show(this, "Choose an output folder.", Text, MessageBoxButtons.OK, MessageBoxIcon.Warning);
                return;
            }
            gameBox.Text = game;
            outBox.Text = output;

            logBox.Clear();
            try { logFile = new StreamWriter(logPath, false, new UTF8Encoding(false)) { AutoFlush = true }; } catch { logFile = null; }
            step = 0;
            cancelled = false;
            lastError = null;
            progress.Value = 0;
            stepLabel.Text = "Starting...";
            SetRunning(true);

            var psi = new ProcessStartInfo("cmd.exe", "/d /c \"\"" + script + "\" \"" + game + "\" \"" + output + "\"\"")
            {
                UseShellExecute = false,
                CreateNoWindow = true,
                RedirectStandardOutput = true,
                RedirectStandardError = true,
                WorkingDirectory = Path.GetDirectoryName(script),
            };
            proc = new Process { StartInfo = psi, EnableRaisingEvents = true };
            proc.OutputDataReceived += (s, e) => { if (e.Data != null) BeginInvoke(new Action<string>(OnLine), e.Data); };
            proc.ErrorDataReceived += (s, e) => { if (e.Data != null) BeginInvoke(new Action<string>(OnLine), e.Data); };
            proc.Exited += (s, e) => BeginInvoke(new Action(OnExited));
            try
            {
                proc.Start();
                proc.BeginOutputReadLine();
                proc.BeginErrorReadLine();
            }
            catch (Exception ex)
            {
                AppendLog("Could not start the build: " + ex.Message);
                SetRunning(false);
            }
        }

        void OnLine(string line)
        {
            AppendLog(line);
            var m = StepRx.Match(line);
            if (m.Success)
            {
                step = int.Parse(m.Groups[1].Value);
                stepLabel.Text = "Step " + step + " of " + Steps + ": " + m.Groups[2].Value;
                SetProgress(step - 1, 0);
                return;
            }
            if (line.StartsWith("ERROR:"))
                lastError = lastError == null ? line.Substring(6).Trim() : lastError;
            var n = NinjaRx.Match(line);
            if (n.Success && (step == 3 || step == 5))
            {
                double done = double.Parse(n.Groups[1].Value), total = double.Parse(n.Groups[2].Value);
                if (total > 0)
                    SetProgress(step - 1, done / total);
            }
        }

        // Steps weigh differently: compiling the game (5) is most of the time.
        static readonly double[] Weights = { 0.01, 0.01, 0.06, 0.07, 0.84, 0.01 };

        void SetProgress(int finishedSteps, double fraction)
        {
            double v = 0;
            for (int i = 0; i < finishedSteps && i < Weights.Length; i++)
                v += Weights[i];
            if (finishedSteps < Weights.Length)
                v += Weights[finishedSteps] * Math.Max(0, Math.Min(1, fraction));
            progress.Value = Math.Max(progress.Value, (int)(v * 1000));
        }

        void OnExited()
        {
            int code = proc.ExitCode;
            proc.Dispose();
            proc = null;
            SetRunning(false);
            if (logFile != null) { logFile.Dispose(); logFile = null; }
            string exe = Path.Combine(outBox.Text, "ShootManyRobots.exe");
            if (cancelled)
            {
                stepLabel.Text = "Cancelled.";
            }
            else if (code == 0 && File.Exists(exe))
            {
                progress.Value = progress.Maximum;
                stepLabel.Text = "Done: " + exe;
                launchButton.Visible = openButton.Visible = true;
                MessageBox.Show(this, "ShootManyRobots.exe is ready in:\n" + outBox.Text, Text, MessageBoxButtons.OK, MessageBoxIcon.Information);
            }
            else
            {
                stepLabel.Text = "The build failed" + (step > 0 ? " at step " + step + " of " + Steps : "") + ".";
                MessageBox.Show(this, (lastError ?? "The build failed.") + "\n\nThe full log is in builder_log.txt next to Builder.exe.",
                                Text, MessageBoxButtons.OK, MessageBoxIcon.Error);
            }
        }

        void CancelBuild()
        {
            if (proc == null)
                return;
            cancelled = true;
            try
            {
                // Ends cmd.exe and everything it started (cmake, ninja, the compilers).
                var kill = Process.Start(new ProcessStartInfo("taskkill.exe", "/T /F /PID " + proc.Id) { UseShellExecute = false, CreateNoWindow = true });
                if (kill != null)
                    kill.WaitForExit(10000);
            }
            catch { }
        }

        void Launch()
        {
            string exe = Path.Combine(outBox.Text, "ShootManyRobots.exe");
            try { Process.Start(new ProcessStartInfo(exe) { WorkingDirectory = outBox.Text }); }
            catch (Exception ex) { MessageBox.Show(this, ex.Message, Text, MessageBoxButtons.OK, MessageBoxIcon.Error); }
        }

        void AppendLog(string line)
        {
            if (logFile != null)
                logFile.WriteLine(line);
            if (logBox.TextLength > 2000000)
                logBox.Text = logBox.Text.Substring(logBox.TextLength - 1000000);
            logBox.AppendText(line + Environment.NewLine);
        }

        void OnClosing(object sender, FormClosingEventArgs e)
        {
            if (proc == null)
                return;
            if (MessageBox.Show(this, "A build is running. Stop it and close?", Text, MessageBoxButtons.YesNo, MessageBoxIcon.Question) != DialogResult.Yes)
            {
                e.Cancel = true;
                return;
            }
            CancelBuild();
        }
    }
}
