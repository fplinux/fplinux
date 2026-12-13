// SPDX-License-Identifier: GPL-2.0-only
package com.sun.midp.io.j2me.btl2cap;

import javax.bluetooth.DataElement;
import javax.bluetooth.L2CAPConnection;
import javax.bluetooth.ServiceRecord;
import org.fplinux.phoneme.bluetooth.SdpRecords;
import org.fplinux.phoneme.bluetooth.sdp.ServiceEndpoint;

/**
 * Host contract check for the local L2CAP listener PSM.
 *
 * <p>The server URL has no PSM: the Java notifier asks the native listener
 * for the kernel-assigned value and publishes exactly that value in the
 * ProtocolDescriptorList and the connection URL. The test drives two native
 * values. 0x1003 is the per-adapter allocation that follows from binding the
 * listener to the BlueZ adapter; 0x1001 is the value the old wildcard bind
 * shared with the system Object Push service. Neither value is hardcoded in
 * the Java record.</p>
 */
public final class L2capPsmFollowTest {
    private static int checks;
    private static int failures;

    private L2capPsmFollowTest() {
    }

    public static void main(String[] args) throws Exception {
        checkMirror(0x1003, "per-adapter allocation");
        checkMirror(0x1001, "old wildcard allocation");
        System.out.println("L2CAP-PSM-FOLLOW-TESTS pass=" + (checks - failures)
                + " fail=" + failures);
        if (failures != 0) {
            throw new RuntimeException("L2CAP PSM follow tests failed");
        }
    }

    private static void checkMirror(int psm, String label) throws Exception {
        L2capUrl url = L2capUrl.parse("//localhost:"
                + "8F3A6C2E1B4D4C7A9E2F0A1B2C3D4E5F"
                + ";name=FPLinux L2CAP Rx;ReceiveMTU=600;TransmitMTU=47");
        L2capNotifier notifier;

        SdpRecords.reset();
        NativeL2cap.reset();
        NativeL2cap.listenResult = 0;
        NativeL2cap.psmResult = psm;
        NativeL2cap.acceptResult = 0;
        NativeL2cap.receiveMtuResult = 600;
        NativeL2cap.transmitMtuResult = 47;
        NativeL2cap.peerValue = "001122334455";

        notifier = new L2capNotifier(url);
        notifier.getServiceRecord().setDeviceServiceClasses(0x00040000);
        check(NativeL2cap.listenCalls == 1, label + ": one native listen");
        check(NativeL2cap.lastListenPsm == 0,
                label + ": server asks the kernel for a PSM");
        check(NativeL2cap.lastListenReceiveMtu == 600,
                label + ": requested receive MTU reaches native");
        check(NativeL2cap.lastListenTransmitMtu == 47,
                label + ": requested transmit MTU reaches native");
        check(NativeL2cap.lastListenTransmitSet,
                label + ": explicit transmit cap reaches native");

        L2CAPConnection connection = notifier.acceptAndOpen();
        check(NativeL2cap.psmCalls == 1,
                label + ": notifier reads the kernel PSM");
        check(SdpRecords.registerCalls == 1,
                label + ": one local SDP record published");
        check(SdpRecords.lastServiceClasses == 0x00040000,
                label + ": registration carries service class");
        notifier.getServiceRecord().setDeviceServiceClasses(0x00200000);
        notifier.updateServiceRecord(notifier.getServiceRecord());
        check(SdpRecords.updateCalls == 1 &&
                SdpRecords.lastServiceClasses == 0x00200000,
                label + ": update carries changed service class");
        check(recordPsm(notifier.getServiceRecord()) == psm,
                label + ": typed record carries the native PSM");
        check(indexOf(SdpRecords.lastRecord, pdlBytes(psm)) >= 0,
                label + ": published bytes carry the native PSM");
        if (psm != 0x1001) {
            check(indexOf(SdpRecords.lastRecord, pdlBytes(0x1001)) < 0,
                    label + ": published bytes do not retain object push PSM");
        }
        String text = notifier.getServiceRecord().getConnectionURL(
                ServiceRecord.NOAUTHENTICATE_NOENCRYPT, false);
        check(text != null && text.indexOf(":"
                + Integer.toHexString(psm).toUpperCase() + ";") > 0,
                label + ": connection URL carries the native PSM");

        connection.close();
        notifier.close();
        check(SdpRecords.removeCalls == 1,
                label + ": one local SDP record removed");

        NativeL2cap.reset();
    }

    private static int recordPsm(ServiceRecord record) {
        ServiceEndpoint endpoint = ServiceEndpoint.fromProtocolDescriptorList(
                record.getAttributeValue(0x0004));
        return endpoint == null ? -1 : endpoint.getL2capPsm();
    }

    private static byte[] pdlBytes(int psm) {
        return new byte[] {
            0x09, 0x00, 0x04, 0x35, 0x08, 0x35, 0x06,
            0x19, 0x01, 0x00, 0x09,
            (byte) (psm >> 8), (byte) psm
        };
    }

    private static int indexOf(byte[] haystack, byte[] needle) {
        if (haystack == null) {
            return -1;
        }
        for (int i = 0; i + needle.length <= haystack.length; i++) {
            boolean match = true;
            for (int j = 0; j < needle.length; j++) {
                if (haystack[i + j] != needle[j]) {
                    match = false;
                    break;
                }
            }
            if (match) {
                return i;
            }
        }
        return -1;
    }

    private static void check(boolean value, String what) {
        checks++;
        if (!value) {
            failures++;
            System.out.println("FAIL " + what);
        }
    }
}
