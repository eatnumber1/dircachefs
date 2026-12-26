// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Wakes the thread that writes TLC's queue to disk with nothing to write, as
// Object.wait may at any time, and says whether it waits again or has ended.
import java.lang.management.ManagementFactory;
import java.lang.management.ThreadInfo;
import java.lang.management.ThreadMXBean;
import tlc2.util.StatePoolWriter;

public class StrayWake {
  // How often `thread` has waited, or -1 once it has ended.
  private static long waits(Thread thread) {
    ThreadMXBean threads = ManagementFactory.getThreadMXBean();
    ThreadInfo info = threads.getThreadInfo(thread.threadId());
    return info == null ? -1 : info.getWaitedCount();
  }

  public static void main(String[] args) {
    StatePoolWriter writer = new StatePoolWriter(1);
    writer.setDaemon(true);
    writer.start();
    while (waits(writer) == 0) Thread.yield();
    synchronized (writer) {
      writer.notifyAll();
    }
    long now = waits(writer);
    while (now == 1) {
      Thread.yield();
      now = waits(writer);
    }
    System.out.println(now == -1 ? "the writer ended" : "the writer waits");
  }
}
