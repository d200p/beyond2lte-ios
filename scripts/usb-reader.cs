// SPDX-License-Identifier: BSD-2-Clause
using System;
using System.IO;
using System.Threading;
// The port read by a thread of its own: Windows keeps little of what nobody takes, and drops the rest without a word. While
// usb-remote.ps1 went through a burst of the log line by line, six packets out of the middle of a picture were gone, and
// usb-console.ps1 lost pieces of the log.
public class B2LReader {
    readonly Stream from; readonly object gate = new object();
    byte[] held = new byte[4 << 20]; int count; volatile bool stop; string why; readonly Thread thread;
    public B2LReader(Stream s) { from = s; thread = new Thread(Run) { IsBackground = true, Priority = ThreadPriority.Highest }; thread.Start(); }
    void Run() {
        var b = new byte[1 << 18];
        while (!stop) {
            int n;
            try { n = from.Read(b, 0, b.Length); } catch (TimeoutException) { continue; } catch (Exception e) { if (!stop) why = e.Message; return; }
            lock (gate) {
                if (count + n > held.Length) Array.Resize(ref held, Math.Max(held.Length * 2, count + n));
                Buffer.BlockCopy(b, 0, held, count, n); count += n;
            }
        }
    }
    public byte[] Take() {
        lock (gate) {
            if (count == 0 && why != null) throw new IOException(why);
            var all = new byte[count]; Buffer.BlockCopy(held, 0, all, 0, count); count = 0; return all;
        }
    }
    public void Stop() { stop = true; thread.Join(1000); }
}
