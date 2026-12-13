// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.bluetooth;

/**
 * BCC service identity and approval owned by one exact accepted endpoint.
 *
 * <p>There is no strong global service or approval table. Closing the
 * endpoint releases this state; an ALLOW that arrives after release is not
 * recorded, so a late dialog answer cannot resurrect an approval.</p>
 */
public final class BccState {
    private BccService service;
    private int decision;
    private boolean released;
    private boolean cancelled;

    public synchronized BccService service() {
        return released ? null : service;
    }

    public synchronized void setService(BccService value) {
        if (!released) {
            service = value;
        }
    }

    public synchronized int decision() {
        return released ? 0 : decision;
    }

    public synchronized boolean isReleased() {
        return released;
    }

    public synchronized void clearDecision() {
        if (!released) {
            decision = 0;
        }
    }

    public synchronized void cancel() {
        if (!released) {
            cancelled = true;
        }
    }

    public synchronized boolean isCancelled() {
        return cancelled;
    }

    /**
     * Records an approval only while the endpoint is still open and not
     * released. The check and store are atomic with respect to release().
     */
    public synchronized boolean approveIfOpen(boolean open) {
        if (released || cancelled || !open) {
            return false;
        }
        decision = 1;
        return true;
    }

    public synchronized void denyIfOpen(boolean open) {
        if (!released && !cancelled && open) {
            decision = -1;
        }
    }

    public synchronized void release() {
        released = true;
        service = null;
        decision = 0;
        cancelled = false;
    }
}
