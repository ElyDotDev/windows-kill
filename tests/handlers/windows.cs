// WinForms and WPF probe, a real GUI program. Usage: probe-windows.exe forms|wpf
// run.ps1 compiles it with Windows PowerShell's own C# 5 compiler.
using System;
using System.IO;

static class Program
{
    static readonly string Path = Environment.GetEnvironmentVariable("PROBE_LOG");

    static void Log(string text) { File.AppendAllText(Path, text + "\n"); }
    static void Ready() { File.WriteAllText(Path + ".ready", ""); }

    [STAThread]
    static void Main(string[] args)
    {
        using (new System.Threading.Timer(_ => { Log("slept to the end"); Environment.Exit(3); }, null, 15000, -1))
        {
            if (args[0] == "forms")
            {
                var form = new System.Windows.Forms.Form();
                form.Shown += (s, e) => Ready();
                form.FormClosing += (s, e) => Log("FormClosing " + e.CloseReason);
                System.Windows.Forms.Application.Run(form);
            }
            else
            {
                var window = new System.Windows.Window { Width = 300, Height = 200, Content = "probe" }; // ContentRendered needs content
                window.ContentRendered += (s, e) => Ready();
                window.Closing += (s, e) => Log("Closing");
                new System.Windows.Application().Run(window);
            }
        }
    }
}
