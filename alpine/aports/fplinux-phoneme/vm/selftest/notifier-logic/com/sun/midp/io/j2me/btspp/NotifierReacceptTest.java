// SPDX-License-Identifier: GPL-2.0-only
package com.sun.midp.io.j2me.btspp;

import java.io.IOException;
import javax.bluetooth.DataElement;
import javax.bluetooth.ServiceRecord;
import javax.bluetooth.ServiceRegistrationException;
import javax.microedition.io.Connection;
import javax.microedition.io.StreamConnection;
import javax.obex.Authenticator;
import javax.obex.PasswordAuthentication;
import javax.obex.ServerRequestHandler;
import org.fplinux.phoneme.bluetooth.SdpRecords;

/**
 * Repeated acceptAndOpen checks for the real SPP and GOEP notifiers.
 *
 * <p>The native listener and SDP registry are the existing host seams. The
 * first accept publishes through the real notifier and returns a connection;
 * later accepts run against the same Java record. The tests cover the
 * mandatory pre-wait record check, encoding before the first connectable
 * request, the Authenticator overload and the absence of an implicit update
 * after an application setter.</p>
 */
public final class NotifierReacceptTest {
    private static final int PDL = 0x0004;
    private static final int LANGUAGE_BASE = 0x0006;
    private static final int SERVICE_NAME = 0x0100;
    private static final int HANDLE = 0x0000;
    private static int checks;
    private static int failures;

    private NotifierReacceptTest() {
    }

    public static void main(String[] args) throws Exception {
        sppRejectsPdlOnRepeatedAccept();
        sppFirstEncodeFailurePrecedesConnectable();
        sppRepeatedAcceptDoesNotUpdate();
        goepRejectsPdlOnRepeatedAccept();
        goepFirstEncodeFailurePrecedesConnectable();
        goepRepeatedAcceptDoesNotUpdate();
        goepAuthenticatorOverload();
        System.out.println("PM-BT-NOTIFIER-REACCEPT pass="
                + (checks - failures) + " fail=" + failures);
        if (failures != 0) {
            throw new RuntimeException("notifier reaccept checks failed");
        }
    }

    private static void sppRejectsPdlOnRepeatedAccept() throws Exception {
        prepare();
        BtsppNotifier notifier = sppNotifier();
        StreamConnection first = notifier.acceptAndOpen();
        check(SdpRecords.registerCalls == 1, "SPP first publish");
        check(NativeRfcomm.ensureConnectableCalls == 1,
                "SPP first connectable");
        notifier.getServiceRecord().setAttributeValue(PDL, null);
        try {
            notifier.acceptAndOpen();
            fail("SPP repeated accept returned after PDL removal");
        } catch (ServiceRegistrationException expected) {
            check(true, "SPP PDL removal is ServiceRegistrationException");
        } catch (IOException other) {
            fail("SPP PDL removal threw " + other);
        }
        check(NativeRfcomm.acceptCalls == 1,
                "SPP PDL removal before transport accept");
        check(SdpRecords.registerCalls == 1,
                "SPP PDL removal did not republish");
        first.close();
        notifier.close();
    }

    private static void sppFirstEncodeFailurePrecedesConnectable()
            throws Exception {
        prepare();
        BtsppNotifier notifier = sppNotifier();
        notifier.getServiceRecord().setAttributeValue(LANGUAGE_BASE,
                new DataElement(DataElement.STRING, "bad"));
        try {
            notifier.acceptAndOpen();
            fail("SPP invalid language base accepted");
        } catch (ServiceRegistrationException expected) {
            check(true, "SPP invalid language base is registration error");
        }
        check(NativeRfcomm.ensureConnectableCalls == 0,
                "SPP first encode failure before connectable");
        check(NativeRfcomm.acceptCalls == 0,
                "SPP first encode failure before transport");
        check(SdpRecords.registerCalls == 0,
                "SPP first encode failure not published");
        notifier.close();
    }

    private static void sppRepeatedAcceptDoesNotUpdate() throws Exception {
        prepare();
        BtsppNotifier notifier = sppNotifier();
        StreamConnection first = notifier.acceptAndOpen();
        ServiceRecord record = notifier.getServiceRecord();
        long handle = handleOf(record);
        record.setAttributeValue(SERVICE_NAME,
                new DataElement(DataElement.STRING, "Renamed"));
        StreamConnection second = notifier.acceptAndOpen();
        check(NativeRfcomm.ensureConnectableCalls == 2,
                "SPP each accept requests connectable");
        check(SdpRecords.registerCalls == 1,
                "SPP repeated accept does not register");
        check(SdpRecords.updateCalls == 0,
                "SPP repeated accept does not implicitly update");
        check(handleOf(record) == handle,
                "SPP repeated accept keeps the published handle");
        check("Renamed".equals(record.getAttributeValue(SERVICE_NAME)
                .getValue()), "SPP Java setter kept the new name");
        first.close();
        second.close();
        notifier.close();
    }

    private static void goepRejectsPdlOnRepeatedAccept() throws Exception {
        prepare();
        ObexRfcommNotifier notifier = goepNotifier();
        Connection first = notifier.acceptAndOpen(new Handler());
        int firstHandle = NativeRfcomm.lastAccepted;
        check(SdpRecords.registerCalls == 1, "GOEP first publish");
        check(NativeRfcomm.ensureConnectableCalls == 1,
                "GOEP first connectable");
        notifier.getServiceRecord().setAttributeValue(PDL, null);
        try {
            notifier.acceptAndOpen(new Handler());
            fail("GOEP repeated accept returned after PDL removal");
        } catch (ServiceRegistrationException expected) {
            check(true, "GOEP PDL removal is ServiceRegistrationException");
        } catch (IOException other) {
            fail("GOEP PDL removal threw " + other);
        }
        check(NativeRfcomm.acceptCalls == 1,
                "GOEP PDL removal before transport accept");
        check(SdpRecords.registerCalls == 1,
                "GOEP PDL removal did not republish");
        first.close();
        awaitClosed(firstHandle);
        notifier.close();
    }

    private static void goepFirstEncodeFailurePrecedesConnectable()
            throws Exception {
        prepare();
        ObexRfcommNotifier notifier = goepNotifier();
        notifier.getServiceRecord().setAttributeValue(LANGUAGE_BASE,
                new DataElement(DataElement.STRING, "bad"));
        try {
            notifier.acceptAndOpen(new Handler());
            fail("GOEP invalid language base accepted");
        } catch (ServiceRegistrationException expected) {
            check(true, "GOEP invalid language base is registration error");
        }
        check(NativeRfcomm.ensureConnectableCalls == 0,
                "GOEP first encode failure before connectable");
        check(NativeRfcomm.acceptCalls == 0,
                "GOEP first encode failure before transport");
        check(SdpRecords.registerCalls == 0,
                "GOEP first encode failure not published");
        notifier.close();
    }

    private static void goepRepeatedAcceptDoesNotUpdate() throws Exception {
        prepare();
        ObexRfcommNotifier notifier = goepNotifier();
        Connection first = notifier.acceptAndOpen(new Handler());
        int firstHandle = NativeRfcomm.lastAccepted;
        ServiceRecord record = notifier.getServiceRecord();
        long handle = handleOf(record);
        record.setAttributeValue(SERVICE_NAME,
                new DataElement(DataElement.STRING, "Renamed"));
        Connection second = notifier.acceptAndOpen(new Handler());
        int secondHandle = NativeRfcomm.lastAccepted;
        check(NativeRfcomm.ensureConnectableCalls == 2,
                "GOEP each accept requests connectable");
        check(SdpRecords.registerCalls == 1,
                "GOEP repeated accept does not register");
        check(SdpRecords.updateCalls == 0,
                "GOEP repeated accept does not implicitly update");
        check(handleOf(record) == handle,
                "GOEP repeated accept keeps the published handle");
        check("Renamed".equals(record.getAttributeValue(SERVICE_NAME)
                .getValue()), "GOEP Java setter kept the new name");
        first.close();
        second.close();
        awaitClosed(firstHandle);
        awaitClosed(secondHandle);
        notifier.close();
    }

    private static void goepAuthenticatorOverload() throws Exception {
        prepare();
        ObexRfcommNotifier notifier = goepNotifier();
        Authenticator auth = new Auth();
        Connection first = notifier.acceptAndOpen(new Handler(), auth);
        int firstHandle = NativeRfcomm.lastAccepted;
        ServiceRecord record = notifier.getServiceRecord();
        long handle = handleOf(record);
        record.setAttributeValue(SERVICE_NAME,
                new DataElement(DataElement.STRING, "Renamed"));
        Connection second = notifier.acceptAndOpen(new Handler(), auth);
        int secondHandle = NativeRfcomm.lastAccepted;
        check(NativeRfcomm.ensureConnectableCalls == 2,
                "GOEP Authenticator accept requests connectable");
        check(SdpRecords.registerCalls == 1,
                "GOEP Authenticator accept does not register");
        check(SdpRecords.updateCalls == 0,
                "GOEP Authenticator accept does not update");
        check(handleOf(record) == handle,
                "GOEP Authenticator accept keeps the handle");
        record.setAttributeValue(PDL, null);
        try {
            notifier.acceptAndOpen(new Handler(), auth);
            fail("GOEP Authenticator accept returned after PDL removal");
        } catch (ServiceRegistrationException expected) {
            check(true, "GOEP Authenticator PDL removal is registration error");
        }
        check(NativeRfcomm.acceptCalls == 2,
                "GOEP Authenticator PDL removal before transport");
        first.close();
        second.close();
        awaitClosed(firstHandle);
        awaitClosed(secondHandle);
        notifier.close();
    }

    private static BtsppNotifier sppNotifier() throws IOException {
        return new BtsppNotifier(RfcommUrl.parse(
                "//localhost:ABCD;name=Chat"));
    }

    private static ObexRfcommNotifier goepNotifier() throws IOException {
        return new ObexRfcommNotifier(RfcommUrl.parse(
                "//localhost:ABCD;name=Chat"));
    }

    private static void prepare() {
        synchronized (NativeRfcomm.class) {
            int nextHandle = NativeRfcomm.nextHandle;
            NativeRfcomm.reset();
            NativeRfcomm.nextHandle = nextHandle;
        }
        NativeRfcomm.readResult = -1;
        SdpRecords.reset();
    }

    private static void awaitClosed(int handle) throws Exception {
        long deadline = System.currentTimeMillis() + 5000L;
        while (!NativeRfcomm.isClosed(handle)) {
            if (System.currentTimeMillis() >= deadline) {
                throw new RuntimeException("timed out closing RFCOMM handle "
                        + handle);
            }
            Thread.sleep(10L);
        }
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

    private static final class Handler extends ServerRequestHandler {
    }

    private static final class Auth implements Authenticator {
        public PasswordAuthentication onAuthenticationChallenge(
                String description, boolean isUserIdRequired,
                boolean isFullAccess) {
            return null;
        }

        public byte[] onAuthenticationResponse(byte[] userName) {
            return null;
        }
    }
}
