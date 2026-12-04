// SPDX-License-Identifier: GPL-2.0-only
package fplinux.fixtures.rms;

import javax.microedition.midlet.MIDlet;
import javax.microedition.rms.RecordStore;
import javax.microedition.rms.RecordStoreException;

/**
 * First run: adds a record, leaves the store open and keeps running until the
 * process is stopped. Second run: prints what the first run left.
 */
public class RmsStopMIDlet extends MIDlet implements Runnable {
    protected void startApp() {
        try {
            RecordStore store = RecordStore.openRecordStore("stop", true);
            if (store.getNumRecords() > 0) {
                System.out.println("PM-RMS-STOP found " + new String(store.getRecord(1)));
                store.closeRecordStore();
                notifyDestroyed();
                return;
            }
            byte[] record = "level-7".getBytes();
            store.addRecord(record, 0, record.length);
            System.out.println("PM-RMS-STOP saved");
        } catch (RecordStoreException e) {
            System.out.println("PM-RMS-STOP error " + e);
            notifyDestroyed();
            return;
        }
        new Thread(this).start();
    }

    public void run() {
        for (;;) {
            try {
                Thread.sleep(1000);
            } catch (InterruptedException e) {
            }
        }
    }

    protected void pauseApp() {}

    protected void destroyApp(boolean unconditional) {
        System.out.println("PM-RMS-STOP destroyed");
    }
}
