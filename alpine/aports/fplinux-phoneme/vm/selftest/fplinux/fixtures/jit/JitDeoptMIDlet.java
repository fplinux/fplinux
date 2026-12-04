// SPDX-License-Identifier: GPL-2.0-only
package fplinux.fixtures.jit;

import javax.microedition.midlet.MIDlet;

// A compiled do-while loop calls a method that has no override yet, so the
// call is direct. Another thread then loads an override, which deoptimizes
// the loop's frame while it waits at the timer check of its backward
// conditional branch. The interpreter must continue at the loop start,
// without running the branch, which has already used its operands, again.
public final class JitDeoptMIDlet extends MIDlet implements Runnable {
    private static final int LIMIT = 30000000;

    private static class Base {
        int f(int x) {
            return (x & 1) + 1;
        }
    }

    private static final class Override extends Base {
        int f(int x) {
            return 2;
        }
    }

    private static volatile boolean started;
    private static volatile boolean done;
    private static volatile int result;

    private static int loop(Base base, int limit) {
        int i = 0, sum = 0;
        do {
            sum += base.f(i);
            i++;
        } while (i < limit);
        return sum;
    }

    public void run() {
        for (int k = 0; k < 40; k++) {
            loop(new Base(), 20000);
        }
        started = true;
        result = loop(new Base(), LIMIT);
        done = true;
    }

    protected void startApp() {
        new Thread(this).start();
        while (!started) {
            Thread.yield();
        }
        long until = System.currentTimeMillis() + 100;
        while (System.currentTimeMillis() < until) {
            Thread.yield();
        }
        Base loaded = new Override();
        while (!done) {
            try {
                Thread.sleep(5);
            } catch (InterruptedException e) {
            }
        }
        // (i & 1) + 1 over 0 .. LIMIT - 1: LIMIT plus the odd count.
        int expected = LIMIT + LIMIT / 2;
        System.out.println("PM-JIT-DEOPT override=" + loaded.f(1) + " sum " +
                           (result == expected ? "ok" : "wrong " + result));
        notifyDestroyed();
    }

    protected void pauseApp() {
    }

    protected void destroyApp(boolean unconditional) {
    }
}
