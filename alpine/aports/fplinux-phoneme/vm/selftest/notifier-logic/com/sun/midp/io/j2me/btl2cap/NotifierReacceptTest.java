// SPDX-License-Identifier: GPL-2.0-only
package com.sun.midp.io.j2me.btl2cap;

import java.io.IOException;
import javax.bluetooth.DataElement;
import javax.bluetooth.L2CAPConnection;
import javax.bluetooth.ServiceRecord;
import javax.bluetooth.ServiceRegistrationException;
import org.fplinux.phoneme.bluetooth.SdpRecords;

/**
 * Repeated acceptAndOpen checks for the real L2CAP notifier using the
 * existing host L2CAP and SDP seams.
 */
public final class NotifierReacceptTest {
    private static final int PDL = 0x0004;
    private static final int SERVICE_NAME = 0x0100;
    private static final int HANDLE = 0x0000;
    private static int checks;
    private static int failures;

    private NotifierReacceptTest() {
    }

    public static void main(String[] args) throws Exception {
        rejectsPdlOnRepeatedAccept();
        repeatedAcceptDoesNotUpdate();
        System.out.println("PM-BT-L2CAP-REACCEPT pass="
                + (checks - failures) + " fail=" + failures);
        if (failures != 0) {
            throw new RuntimeException("L2CAP reaccept checks failed");
        }
    }

    private static void rejectsPdlOnRepeatedAccept() throws Exception {
        prepare();
        L2capNotifier notifier = notifier();
        L2CAPConnection first = notifier.acceptAndOpen();
        check(SdpRecords.registerCalls == 1, "first publish");
        check(NativeL2cap.ensureConnectableCalls == 1, "first connectable");
        notifier.getServiceRecord().setAttributeValue(PDL, null);
        try {
            notifier.acceptAndOpen();
            fail("repeated accept returned after PDL removal");
        } catch (ServiceRegistrationException expected) {
            check(true, "PDL removal is ServiceRegistrationException");
        } catch (IOException other) {
            fail("PDL removal threw " + other);
        }
        check(NativeL2cap.acceptCalls == 1,
                "PDL removal before transport accept");
        check(SdpRecords.registerCalls == 1,
                "PDL removal did not republish");
        first.close();
        notifier.close();
    }

    private static void repeatedAcceptDoesNotUpdate() throws Exception {
        prepare();
        L2capNotifier notifier = notifier();
        L2CAPConnection first = notifier.acceptAndOpen();
        ServiceRecord record = notifier.getServiceRecord();
        long handle = handleOf(record);
        record.setAttributeValue(SERVICE_NAME,
                new DataElement(DataElement.STRING, "Renamed"));
        L2CAPConnection second = notifier.acceptAndOpen();
        check(NativeL2cap.ensureConnectableCalls == 2,
                "each accept requests connectable");
        check(SdpRecords.registerCalls == 1,
                "repeated accept does not register");
        check(SdpRecords.updateCalls == 0,
                "repeated accept does not implicitly update");
        check(handleOf(record) == handle,
                "repeated accept keeps the published handle");
        check("Renamed".equals(record.getAttributeValue(SERVICE_NAME)
                .getValue()), "Java setter kept the new name");
        first.close();
        second.close();
        notifier.close();
    }

    private static L2capNotifier notifier() throws IOException {
        return new L2capNotifier(L2capUrl.parse(
                "//localhost:ABCD;name=Chat"));
    }

    private static void prepare() {
        NativeL2cap.reset();
        SdpRecords.reset();
    }

    private static long handleOf(ServiceRecord record) {
        DataElement handle = record.getAttributeValue(HANDLE);
        if (handle == null || handle.getDataType() != DataElement.U_INT_4) {
            fail("published handle missing");
        }
        return handle.getLong();
    }

    private static void check(boolean value, String what) {
        checks++;
        if (!value) {
            failures++;
            System.out.println("FAIL: " + what);
        }
    }

    private static void fail(String what) {
        check(false, what);
    }
}
