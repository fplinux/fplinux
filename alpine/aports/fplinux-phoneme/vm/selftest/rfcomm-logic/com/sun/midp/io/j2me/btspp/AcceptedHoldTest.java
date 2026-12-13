// SPDX-License-Identifier: GPL-2.0-only
package com.sun.midp.io.j2me.btspp;

import java.io.IOException;
import java.io.InputStream;
import java.io.InterruptedIOException;
import java.io.OutputStream;

/**
 * Host oracle for the accepted-child RFCOMM hold and the Protocol close path.
 *
 * <p>The native fake models the kernel rule installed by the linked patch:
 * closing a listener does not release a channel while an accepted child fd is
 * still open; closing the child releases it. The real Protocol owns stream
 * lifetime, logical close and the single native close.</p>
 */
public final class AcceptedHoldTest {
    private static int pass;
    private static int fail;

    private AcceptedHoldTest() {
    }

    public static void main(String[] args) {
        listenerCloseKeepsChildHold();
        concurrentStreamCloseClosesOnce();
        sameStreamCloseReleasesLast(false);
        sameStreamCloseReleasesLast(true);
        duplicateCallbacksReleaseLastStream(false);
        duplicateCallbacksReleaseLastStream(true);
        handoffCloseWinsClosesRealFd();
        handoffWinsKeepsRealFd();

        System.out.println("PM-BT-ACCEPTED-HOLD pass=" + pass
                + " fail=" + fail);
        if (fail != 0) {
            throw new RuntimeException("accepted-hold failures");
        }
    }

    private static void duplicateCallbacksReleaseLastStream(boolean output) {
        NativeRfcomm.reset();
        try {
            HandoffNotifier notifier = new HandoffNotifier();
            Protocol connection = notifier.accept();
            int accepted = NativeRfcomm.lastAccepted;
            int channel = notifier.channel();
            connection.openInputStream();
            connection.openOutputStream();
            notifier.close();
            connection.close();
            if (output) {
                connection.closeOutputStream();
                connection.closeOutputStream();
                connection.closeInputStream();
            } else {
                connection.closeInputStream();
                connection.closeInputStream();
                connection.closeOutputStream();
            }
            check("duplicate callbacks release the accepted fd once",
                    NativeRfcomm.closeCountFor(accepted) == 1);
            HandoffNotifier next = new HandoffNotifier();
            check("duplicate callbacks release the channel",
                    next.channel() == channel);
            next.close();
        } catch (Throwable failure) {
            failed("duplicate-callbacks", failure);
        }
    }

    /**
     * The notifier close removes the listener, but the numeric channel stays
     * held by the accepted fd. A logical close with open streams keeps the
     * fd; the channel is reissued only after the last stream closes.
     */
    private static void listenerCloseKeepsChildHold() {
        NativeRfcomm.reset();
        try {
            HandoffNotifier first = new HandoffNotifier();
            int channel = first.channel();
            Protocol connection = first.accept();
            int accepted = NativeRfcomm.lastAccepted;
            InputStream input = connection.openInputStream();
            OutputStream output = connection.openOutputStream();

            first.close();
            check("listener close does not close the accepted fd",
                    !NativeRfcomm.isClosed(accepted));

            HandoffNotifier blocked = new HandoffNotifier();
            check("held channel is not reissued to a new listener",
                    blocked.channel() != channel);
            blocked.close();

            connection.close();
            check("logical close with open streams keeps the fd",
                    !NativeRfcomm.isClosed(accepted));
            check("logical close does not call native close",
                    NativeRfcomm.closeCountFor(accepted) == 0);

            input.close();
            check("one open stream still keeps the fd",
                    !NativeRfcomm.isClosed(accepted));
            output.close();
            check("last stream close closes the accepted fd once",
                    NativeRfcomm.closeCountFor(accepted) == 1);

            HandoffNotifier released = new HandoffNotifier();
            check("released channel is reissued", released.channel() == channel);
            released.close();
        } catch (Throwable failure) {
            failed("listener-close", failure);
        }
    }

    /**
     * ConnectionBaseAdapter.closeCommon() can call disconnect() from two
     * streams closing at the same time. The accepted fd must be closed once.
     */
    private static void concurrentStreamCloseClosesOnce() {
        NativeRfcomm.reset();
        try {
            HandoffNotifier notifier = new HandoffNotifier();
            final Protocol connection = notifier.accept();
            final int accepted = NativeRfcomm.lastAccepted;
            final InputStream input = connection.openInputStream();
            final OutputStream output = connection.openOutputStream();
            notifier.close();
            connection.close();

            NativeRfcomm.blockStreamClose = true;
            NativeRfcomm.blockClose = true;
            final Throwable[] failures = new Throwable[2];
            Thread in = new Thread(new Runnable() {
                public void run() {
                    try {
                        input.close();
                    } catch (Throwable failure) {
                        failures[0] = failure;
                    }
                }
            });
            Thread out = new Thread(new Runnable() {
                public void run() {
                    try {
                        output.close();
                    } catch (Throwable failure) {
                        failures[1] = failure;
                    }
                }
            });
            in.start();
            out.start();
            long deadline = System.currentTimeMillis() + 5000L;
            synchronized (NativeRfcomm.streamBarrier) {
                while (NativeRfcomm.streamCloseEntered < 1) {
                    long remaining = deadline - System.currentTimeMillis();
                    if (remaining <= 0L) {
                        break;
                    }
                    try {
                        NativeRfcomm.streamBarrier.wait(remaining);
                    } catch (InterruptedException ignored) {
                        // The test controls the barrier.
                    }
                }
            }
            check("a stream close reaches the native boundary",
                    NativeRfcomm.streamCloseEntered >= 1);
            NativeRfcomm.releaseStreamClose();
            waitForThread(in, 5000L);
            waitForThread(out, 5000L);
            check("stream closes complete", !in.isAlive() && !out.isAlive());
            check("input close did not fail", failures[0] == null);
            check("output close did not fail", failures[1] == null);
            check("simultaneous stream close closes the fd exactly once",
                    NativeRfcomm.closeCountFor(accepted) == 1);
        } catch (Throwable failure) {
            failed("concurrent-close", failure);
        }
    }

    private static void sameStreamCloseReleasesLast(final boolean output) {
        NativeRfcomm.reset();
        try {
            HandoffNotifier notifier = new HandoffNotifier();
            final Protocol connection = notifier.accept();
            int accepted = NativeRfcomm.lastAccepted;
            int channel = notifier.channel();
            final InputStream input = connection.openInputStream();
            final OutputStream out = connection.openOutputStream();
            notifier.close();
            connection.close();
            NativeRfcomm.blockStreamClose = true;
            final Throwable[] errors = new Throwable[2];
            Thread[] threads = new Thread[2];
            for (int i = 0; i < 2; i++) {
                final int index = i;
                threads[i] = new Thread(new Runnable() {
                    public void run() {
                        try {
                            if (output) {
                                out.close();
                            } else {
                                input.close();
                            }
                        } catch (Throwable failure) {
                            errors[index] = failure;
                        }
                    }
                });
            }
            threads[0].start();
            long deadline = System.currentTimeMillis() + 5000L;
            synchronized (NativeRfcomm.streamBarrier) {
                while (NativeRfcomm.streamCloseEntered == 0) {
                    long remaining = deadline - System.currentTimeMillis();
                    if (remaining <= 0L) {
                        break;
                    }
                    NativeRfcomm.streamBarrier.wait(remaining);
                }
            }
            check("first stream close reaches native boundary",
                    NativeRfcomm.streamCloseEntered == 1);
            threads[1].start();
            waitForThread(threads[1], 100L);
            check("second close waits for the first", threads[1].isAlive());
            NativeRfcomm.releaseStreamClose();
            waitForThread(threads[0], 5000L);
            waitForThread(threads[1], 5000L);
            check("same-stream closes complete",
                    !threads[0].isAlive() && !threads[1].isAlive()
                    && errors[0] == null && errors[1] == null);
            check("other stream retains the endpoint",
                    NativeRfcomm.closeCountFor(accepted) == 0);
            NativeRfcomm.blockStreamClose = false;
            if (output) {
                input.close();
            } else {
                out.close();
            }
            check("last stream releases endpoint once",
                    NativeRfcomm.closeCountFor(accepted) == 1);
            HandoffNotifier next = new HandoffNotifier();
            check("last stream releases channel", next.channel() == channel);
            next.close();
        } catch (Throwable failure) {
            NativeRfcomm.releaseStreamClose();
            failed("same-stream-close", failure);
        }
    }

    /**
     * Close wins while the accept thread is inside NativeRfcomm.peer after a
     * real accepted fd was issued. The accepted fd is closed and the accept
     * ends with InterruptedIOException.
     */
    private static void handoffCloseWinsClosesRealFd() {
        NativeRfcomm.reset();
        try {
            final HandoffNotifier notifier = new HandoffNotifier();
            NativeRfcomm.blockPeer = true;
            final Throwable[] failure = new Throwable[1];
            Thread accept = new Thread(new Runnable() {
                public void run() {
                    try {
                        notifier.accept();
                    } catch (Throwable thrown) {
                        failure[0] = thrown;
                    }
                }
            });
            accept.start();
            long deadline = System.currentTimeMillis() + 5000L;
            synchronized (NativeRfcomm.peerBarrier) {
                while (!NativeRfcomm.peerEntered) {
                    long remaining = deadline - System.currentTimeMillis();
                    if (remaining <= 0L) {
                        break;
                    }
                    try {
                        NativeRfcomm.peerBarrier.wait(remaining);
                    } catch (InterruptedException ignored) {
                        // The test controls the barrier.
                    }
                }
            }
            notifier.close();
            NativeRfcomm.releasePeer();
            accept.join();
            check("close before handoff ends interrupted",
                    failure[0] instanceof InterruptedIOException);
            check("close before handoff closes the real accepted fd",
                    NativeRfcomm.isClosed(NativeRfcomm.lastAccepted));
            check("close before handoff closes the fd once",
                    NativeRfcomm.closeCountFor(NativeRfcomm.lastAccepted) == 1);
        } catch (Throwable failure) {
            failed("handoff-close-wins", failure);
        }
    }

    /** Handoff wins; the accepted fd survives the listener close. */
    private static void handoffWinsKeepsRealFd() {
        NativeRfcomm.reset();
        try {
            HandoffNotifier notifier = new HandoffNotifier();
            Protocol connection = notifier.accept();
            int accepted = NativeRfcomm.lastAccepted;
            notifier.close();
            check("handoff keeps the accepted fd after listener close",
                    !NativeRfcomm.isClosed(accepted));
            connection.close();
            check("closing the handed-off connection closes the fd",
                    NativeRfcomm.isClosed(accepted));
            check("handed-off connection closes the fd once",
                    NativeRfcomm.closeCountFor(accepted) == 1);
        } catch (Throwable failure) {
            failed("handoff-wins", failure);
        }
    }

    private static void waitForThread(Thread thread, long timeout)
            throws InterruptedException {
        long deadline = System.currentTimeMillis() + timeout;
        synchronized (thread) {
            while (thread.isAlive()) {
                long remaining = deadline - System.currentTimeMillis();
                if (remaining <= 0L) {
                    break;
                }
                thread.wait(remaining);
            }
        }
    }

    private static synchronized void check(String name, boolean value) {
        if (value) {
            pass++;
        } else {
            fail++;
            System.out.println("PM-BT-ACCEPTED-HOLD FAIL " + name);
        }
    }

    private static void failed(String name, Throwable failure) {
        fail++;
        System.out.println("PM-BT-ACCEPTED-HOLD FAIL " + name + " "
                + failure);
    }
}
