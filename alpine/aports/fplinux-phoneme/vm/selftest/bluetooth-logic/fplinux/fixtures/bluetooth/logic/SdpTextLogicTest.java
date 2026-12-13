// SPDX-License-Identifier: GPL-2.0-only
package fplinux.fixtures.bluetooth.logic;

import java.io.IOException;
import javax.bluetooth.DataElement;
import javax.bluetooth.DeviceClass;
import javax.bluetooth.DiscoveryAgent;
import javax.bluetooth.DiscoveryListener;
import javax.bluetooth.LocalDevice;
import javax.bluetooth.RemoteDevice;
import javax.bluetooth.ServiceRecord;
import javax.bluetooth.UUID;
import org.fplinux.phoneme.bluetooth.Bluetooth;
import org.fplinux.phoneme.bluetooth.sdp.remote.SdpValueMapper;

/**
 * Host check for the native compact language table. Java sends only the
 * application attribute set; the native request adds the internal 0x0006 and
 * the native result carries MIBenum/base pairs separately from the visible
 * attribute and value arrays.
 */
public final class SdpTextLogicTest {
    private static final int LANGUAGE_BASE = 0x0006;
    private static final int SERVICE_NAME = 0x0100;
    private static final int MIB_ISO_8859_1 = 4;

    private static final class Peer extends RemoteDevice {
        Peer(String address) {
            super(address);
        }
    }

    private static final class Listener implements DiscoveryListener {
        int completion = -1;
        int trans = -1;
        ServiceRecord[] records;

        public void deviceDiscovered(RemoteDevice device, DeviceClass cod) {
        }

        public synchronized void servicesDiscovered(int transID,
                ServiceRecord[] servRecord) {
            trans = transID;
            records = servRecord;
        }

        public synchronized void serviceSearchCompleted(int transID,
                int respCode) {
            completion = respCode;
            notifyAll();
        }

        public synchronized void inquiryCompleted(int discType) {
        }

        synchronized int await() throws InterruptedException {
            long deadline = System.currentTimeMillis() + 5000;
            while (completion < 0) {
                long remaining = deadline - System.currentTimeMillis();
                if (remaining <= 0) {
                    throw new IllegalStateException("SDP callback timed out");
                }
                wait(remaining);
            }
            return completion;
        }
    }

    private SdpTextLogicTest() {
    }

    public static void main(String[] args) throws Exception {
        LocalDevice local = LocalDevice.getLocalDevice();
        DiscoveryAgent agent = local.getDiscoveryAgent();
        Peer peer = new Peer("AABBCCDDEEFF");
        runSearch(agent, peer);
        runPopulate(agent, peer);
        System.out.println(
                "PM-BLUETOOTH-SDP-TEXT compact search=yes populate=yes");
        System.exit(0);
    }

    private static void runSearch(DiscoveryAgent agent, Peer peer)
            throws Exception {
        Listener listener = new Listener();
        int trans = begin(agent, peer, new int[] { SERVICE_NAME }, listener);
        ServiceRecord record = deliver(listener, trans,
                cafeResult(0x00010001, true, false, compact(2)));
        require(handle(record) == 0x00010001L, "search handle");
        require("Caf\u00e9".equals(name(record)), "search Latin-1 name");
        require(record.getAttributeValue(LANGUAGE_BASE) == null,
                "search hides the internal language base");
        require(!contains(Bluetooth.lastSearchAttrs, LANGUAGE_BASE),
                "Java leaves the internal language base to the native owner");
        require(contains(Bluetooth.lastSearchAttrs, SERVICE_NAME),
                "search keeps the application attribute");
        require(Bluetooth.lastSearchAttrs.length == 6,
                "search sends five defaults plus the application ID");

        search(agent, peer, new int[] { 0x0002 },
                handleOnlyResult(0x00010003));
        require(!contains(Bluetooth.lastSearchAttrs, LANGUAGE_BASE),
                "non-text search has no language base");
        require(Bluetooth.lastSearchAttrs.length == 5,
                "non-text search keeps the five defaults");
    }

    private static void runPopulate(DiscoveryAgent agent, Peer peer)
            throws Exception {
        Bluetooth.setServiceResult(2,
                cafeResult(0x00010001, false, false, compact(2)));
        Bluetooth.populateResult = 2;
        ServiceRecord record = search(agent, peer, new int[] { 0x0002 },
                handleOnlyResult(0x00010001));
        require(record.getAttributeValue(SERVICE_NAME) == null,
                "handle-only search has no name");
        require(record.getAttributeValue(LANGUAGE_BASE) == null,
                "handle-only search has no language context");
        require(record.populateRecord(new int[] { SERVICE_NAME }),
                "first populate updates the name");
        require("Caf\u00e9".equals(name(record)),
                "first populate exact Latin-1 name");
        require(handle(record) == 0x00010001L,
                "populate keeps the search record handle");
        require(record.getAttributeValue(LANGUAGE_BASE) == null,
                "populate hides the internal language base");
        require(!contains(Bluetooth.lastPopulateAttrs, LANGUAGE_BASE),
                "Java leaves the internal populate language base to native");
        require(contains(Bluetooth.lastPopulateAttrs, SERVICE_NAME),
                "populate keeps the application attribute");

        Bluetooth.setServiceResult(3, languageOnlyResult());
        Bluetooth.populateResult = 3;
        ServiceRecord noString = search(agent, peer, new int[] { 0x0002 },
                handleOnlyResult(0x00010001));
        require(!noString.populateRecord(new int[] { SERVICE_NAME }),
                "language-only response is false");
        require(noString.getAttributeValue(SERVICE_NAME) == null,
                "language-only response leaves the name absent");

        Bluetooth.setServiceResult(4,
                cafeResult(0x00010001, false, true, compact(2)));
        Bluetooth.populateResult = 4;
        ServiceRecord explicit = search(agent, peer, new int[] { 0x0002 },
                handleOnlyResult(0x00010001));
        require(explicit.populateRecord(
                new int[] { LANGUAGE_BASE, SERVICE_NAME }),
                "explicit language base populate");
        DataElement language = explicit.getAttributeValue(LANGUAGE_BASE);
        require(language != null
                && language.getDataType() == DataElement.DATSEQ
                && language.getSize() == 6,
                "explicit two-triplet language base is visible");
        require("Caf\u00e9".equals(name(explicit)),
                "explicit language base name");

        Bluetooth.setServiceResult(5,
                cafeResult(0x00010001, false, false, compact(20)));
        Bluetooth.populateResult = 5;
        ServiceRecord many = search(agent, peer, new int[] { 0x0002 },
                handleOnlyResult(0x00010001));
        require(many.populateRecord(new int[] { SERVICE_NAME }),
                "twenty-triplet language base accepted");
        require("Caf\u00e9".equals(name(many)),
                "no fixed language-count limit");

        byte[] malformed = new byte[] { 0x00, 0x04, 0x01 };
        Bluetooth.setServiceResult(6,
                cafeResult(0x00010001, false, false, malformed));
        Bluetooth.populateResult = 6;
        ServiceRecord bad = search(agent, peer, new int[] { 0x0002 },
                handleOnlyResult(0x00010001));
        try {
            bad.populateRecord(new int[] { SERVICE_NAME });
            throw new IllegalStateException("malformed table accepted");
        } catch (IOException expected) {
        }
        require(bad.getAttributeValue(SERVICE_NAME) == null,
                "malformed table leaves the name absent");
    }

    private static int begin(DiscoveryAgent agent, Peer peer, int[] attrs,
            Listener listener) throws Exception {
        return agent.searchServices(attrs,
                new UUID[] { new UUID(0x1101L) }, peer, listener);
    }

    private static ServiceRecord deliver(Listener listener, int trans,
            SdpValueMapper.Result result) throws Exception {
        Bluetooth.setServiceResult(1, result);
        Bluetooth.serviceRecords(trans, 1);
        Bluetooth.serviceCompleted(trans,
                DiscoveryListener.SERVICE_SEARCH_COMPLETED);
        require(listener.await()
                == DiscoveryListener.SERVICE_SEARCH_COMPLETED,
                "search completion");
        require(listener.trans == trans, "records transaction ID");
        require(listener.records != null && listener.records.length == 1,
                "one search record");
        return listener.records[0];
    }

    private static ServiceRecord search(DiscoveryAgent agent, Peer peer,
            int[] attrs, SdpValueMapper.Result result) throws Exception {
        Listener listener = new Listener();
        return deliver(listener, begin(agent, peer, attrs, listener), result);
    }

    private static void require(boolean condition, String check) {
        if (!condition) {
            throw new IllegalStateException(check);
        }
    }

    private static boolean contains(int[] values, int wanted) {
        if (values == null) {
            return false;
        }
        for (int i = 0; i < values.length; i++) {
            if (values[i] == wanted) {
                return true;
            }
        }
        return false;
    }

    private static long handle(ServiceRecord record) {
        DataElement value = record.getAttributeValue(0x0000);
        return value == null ? -1 : value.getLong();
    }

    private static String name(ServiceRecord record) {
        DataElement value = record.getAttributeValue(SERVICE_NAME);
        return value == null ? null : (String) value.getValue();
    }

    /** ISO-8859-1 "Caf\u00e9" with the native compact table above it. */
    private static SdpValueMapper.Result cafeResult(int handle,
            boolean withHandle, boolean visibleLanguage, byte[] language) {
        byte[] raw = new byte[] { 0x43, 0x61, 0x66, (byte) 0xE9 };
        Values values = new Values();
        int[] ids = new int[3];
        int[] indexes = new int[3];
        int count = 0;
        if (withHandle) {
            ids[count] = 0x0000;
            indexes[count++] = values.handle(handle);
        }
        if (visibleLanguage) {
            ids[count] = LANGUAGE_BASE;
            indexes[count++] = values.language(2, MIB_ISO_8859_1);
        }
        ids[count] = SERVICE_NAME;
        indexes[count++] = values.text(raw);
        return result(raw, values.array(), ids, indexes, count, handle,
                language);
    }

    private static SdpValueMapper.Result languageOnlyResult() {
        return result(new byte[0], new SdpValueMapper.Value[0],
                new int[0], new int[0], 0, 0x00010001, compact(2));
    }

    private static SdpValueMapper.Result handleOnlyResult(int handle) {
        Values values = new Values();
        int value = values.handle(handle);
        return result(new byte[0], values.array(),
                new int[] { 0x0000 }, new int[] { value }, 1, handle, null);
    }

    private static SdpValueMapper.Result result(byte[] raw,
            SdpValueMapper.Value[] values, int[] ids, int[] indexes, int count,
            int handle, byte[] language) {
        SdpValueMapper.Attribute[] attrs =
                new SdpValueMapper.Attribute[count];
        for (int i = 0; i < count; i++) {
            attrs[i] = new SdpValueMapper.Attribute(ids[i], indexes[i]);
        }
        SdpValueMapper.Record[] records = new SdpValueMapper.Record[] {
            new SdpValueMapper.Record(handle, true, 0, raw.length, 0, count,
                    language)
        };
        return new SdpValueMapper.Result(raw, values, attrs, records);
    }

    /** MIBenum/base pairs in the native compact representation. */
    private static byte[] compact(int triplets) {
        byte[] table = new byte[triplets * 4];
        for (int i = 0; i < triplets; i++) {
            int offset = i * 4;
            table[offset] = 0;
            table[offset + 1] = (byte) MIB_ISO_8859_1;
            int base = 0x0100 + i * 3;
            table[offset + 2] = (byte) (base >> 8);
            table[offset + 3] = (byte) base;
        }
        return table;
    }

    private static final class Values {
        private SdpValueMapper.Value[] values =
                new SdpValueMapper.Value[8];
        private int count;

        int add(SdpValueMapper.Value value) {
            if (count == values.length) {
                SdpValueMapper.Value[] grown =
                        new SdpValueMapper.Value[count * 2];
                System.arraycopy(values, 0, grown, 0, count);
                values = grown;
            }
            values[count] = value;
            return count++;
        }

        int handle(long handle) {
            return add(new SdpValueMapper.Value(SdpValueMapper.DE_UINT, 2,
                    false, true, handle, 0, 4, SdpValueMapper.NO_INDEX, 0,
                    SdpValueMapper.NO_INDEX));
        }

        int language(int triplets, int mib) {
            int language = add(new SdpValueMapper.Value(SdpValueMapper.DE_SEQ,
                    5, false, false, 0, 0, 0, count + 1, triplets * 3,
                    SdpValueMapper.NO_INDEX));
            for (int i = 0; i < triplets; i++) {
                add(new SdpValueMapper.Value(SdpValueMapper.DE_UINT, 1, false,
                        true, 0x656EL, 0, 2, SdpValueMapper.NO_INDEX, 0,
                        count + 1));
                add(new SdpValueMapper.Value(SdpValueMapper.DE_UINT, 1, false,
                        true, mib, 0, 2, SdpValueMapper.NO_INDEX, 0,
                        count + 1));
                add(new SdpValueMapper.Value(SdpValueMapper.DE_UINT, 1, false,
                        true, 0x0100L + i * 3, 0, 2,
                        SdpValueMapper.NO_INDEX, 0,
                        i == triplets - 1 ? SdpValueMapper.NO_INDEX
                                : count + 1));
            }
            return language;
        }

        int text(byte[] raw) {
            return add(new SdpValueMapper.Value(SdpValueMapper.DE_TEXT, 5,
                    false, false, 0, 0, raw.length,
                    SdpValueMapper.NO_INDEX, 0, SdpValueMapper.NO_INDEX));
        }

        SdpValueMapper.Value[] array() {
            SdpValueMapper.Value[] result =
                    new SdpValueMapper.Value[count];
            System.arraycopy(values, 0, result, 0, count);
            return result;
        }
    }
}
