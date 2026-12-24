// .NET probe. Usage: dotnet Probe.dll cancelkey|posix|host
using System.Runtime.InteropServices;
using Microsoft.Extensions.Hosting;

var path = Environment.GetEnvironmentVariable("PROBE_LOG")!;
var gate = new object();
void Log(string text)
{
    lock (gate) File.AppendAllText(path, text + "\n");
}

AppDomain.CurrentDomain.ProcessExit += (_, _) => Log("ProcessExit");
var registrations = new List<PosixSignalRegistration>();
switch (args[0])
{
    case "cancelkey":
        Console.CancelKeyPress += (_, e) => Log("CancelKeyPress " + e.SpecialKey);
        break;
    case "posix":
        foreach (var signal in new[] { PosixSignal.SIGINT, PosixSignal.SIGQUIT, PosixSignal.SIGTERM, PosixSignal.SIGHUP })
            registrations.Add(PosixSignalRegistration.Create(signal, c => Log("PosixSignal " + c.Signal)));
        break;
    case "host":
        using (var host = Host.CreateDefaultBuilder().Build())
        {
            var life = (IHostApplicationLifetime)host.Services.GetService(typeof(IHostApplicationLifetime))!;
            life.ApplicationStarted.Register(() => File.WriteAllText(path + ".ready", ""));
            life.ApplicationStopping.Register(() => Log("ApplicationStopping"));
            life.ApplicationStopped.Register(() => Log("ApplicationStopped"));
            using var end = new Timer(_ => { Log("slept to the end"); Environment.Exit(3); }, null, 15000, -1);
            host.Run();
        }
        return;
}
File.WriteAllText(path + ".ready", "");
Thread.Sleep(15000);
Log("slept to the end");
GC.KeepAlive(registrations);
