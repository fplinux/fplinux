// SPDX-License-Identifier: GPL-2.0-only
package fplinux.fixtures.bluetooth;

import javax.bluetooth.LocalDevice;
import javax.bluetooth.RemoteDevice;
import javax.microedition.midlet.MIDlet;

/**
 * Normal two-thread regression for the Bluetooth WAIT_DESCRIPTOR race.
 *
 * Thread A performs a cold remote-name lookup while the delayed BlueZ
 * inventory is still pending. Thread B calls isPowerOn() in that same window.
 * The old shared native_waiting flag could be cleared by B after the adapter
 * became ready, leaving A blocked forever. Both ordinary Java threads must
 * finish within the bound.
 *
 * Run against the existing fake BlueZ peer in cold-name mode; this is a real
 * Java/native/D-Bus path, not a fabricated adapter state.
 */
public final class BluetoothWaitRaceMIDlet extends MIDlet {
    private static final class Peer extends RemoteDevice {
        Peer() {
            super("AABBCCDDEEFF");
        }
    }

    private static final class Result implements Runnable {
        volatile String name;
        volatile Throwable failure;

        public void run() {
            try {
                name = new Peer().getFriendlyName(false);
            } catch (Throwable failure) {
                this.failure = failure;
            }
        }
    }

    private static final class Power implements Runnable {
        volatile boolean power;
        volatile Throwable failure;

        public void run() {
            try {
                power = LocalDevice.isPowerOn();
            } catch (Throwable failure) {
                this.failure = failure;
            }
        }
    }

    private static void join(Thread thread) {
        long deadline = System.currentTimeMillis() + 5000;
        while (thread.isAlive() && System.currentTimeMillis() < deadline) {
            pause(10);
        }
        if (thread.isAlive()) {
            throw new IllegalStateException("thread blocked after adapter ready");
        }
        try {
            thread.join();
        } catch (InterruptedException failure) {
            throw new IllegalStateException("join interrupted");
        }
    }

    private static void pause(long milliseconds) {
        try {
            Thread.sleep(milliseconds);
        } catch (InterruptedException ignored) {
        }
    }

    protected void startApp() {
        try {
            Result result = new Result();
            Power power = new Power();
            Thread nameThread = new Thread(result);
            Thread powerThread = new Thread(power);
            nameThread.start();
            pause(20);
            powerThread.start();
            join(nameThread);
            join(powerThread);
            if (result.failure != null) {
                throw new IllegalStateException(result.failure.toString());
            }
            if (power.failure != null) {
                throw new IllegalStateException(power.failure.toString());
            }
            if (!"Nearby phone".equals(result.name)) {
                throw new IllegalStateException("cold name " + result.name);
            }
            if (!power.power) {
                throw new IllegalStateException("power state");
            }
            System.out.println("PM-BT-WAIT-RACE pass");
        } catch (RuntimeException failure) {
            failure.printStackTrace();
        } finally {
            notifyDestroyed();
        }
    }

    protected void pauseApp() {
    }

    protected void destroyApp(boolean unconditional) {
    }
}
