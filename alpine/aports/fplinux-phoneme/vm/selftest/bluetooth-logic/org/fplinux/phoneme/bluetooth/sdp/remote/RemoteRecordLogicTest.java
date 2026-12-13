// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.bluetooth.sdp.remote;

import java.io.IOException;
import javax.bluetooth.DataElement;
import javax.bluetooth.RemoteDevice;
import org.fplinux.phoneme.bluetooth.sdp.RemoteAttributes;
import org.fplinux.phoneme.bluetooth.sdp.ServiceRecordImpl;

/**
 * Host check that the contextual backend is the single language-context
 * owner: a successful populate with 0x0006 must update the context used by a
 * later populate that requests only 0x0101.
 */
public final class RemoteRecordLogicTest {
    private static final class Peer extends RemoteDevice {
        Peer(String address) {
            super(address);
        }
    }

    private static final class Backend implements ContextualBackend {
        SdpValueMapper.LanguageContext context =
                SdpValueMapper.LanguageContext.EMPTY;
        SdpValueMapper.LanguageContext pending;
        SdpValueMapper.LanguageContext observed;
        SdpValueMapper.Result langResult;
        SdpValueMapper.Result textResult;
        int calls;

        public void setContext(SdpValueMapper.LanguageContext value) {
            context = value.copy();
            pending = null;
        }

        public SdpValueMapper.LanguageContext commitContext() {
            if (pending != null) {
                context = pending;
                pending = null;
            }
            return context.copy();
        }

        public SdpValueMapper.LanguageContext currentContext() {
            return context.copy();
        }

        public RemoteAttributes fetch(RemoteDevice host, long recordHandle,
                int[] attributeIDs) throws IOException {
            calls++;
            if (calls == 1) {
                pending = SdpValueMapper.languageContext(langResult, 0);
                return new RemoteAttributes(new int[] { 0x0006 },
                        new DataElement[] {
                            SdpValueMapper.value(langResult, 0)
                        });
            }
            observed = context.copy();
            return SdpValueMapper.attributes(textResult, 0, context,
                    attributeIDs);
        }
    }

    private static void require(boolean condition, String check) {
        if (!condition) {
            throw new IllegalStateException(check);
        }
    }

    public static void main(String[] args) throws Exception {
        String expectedText =
                "\u041f\u0440\u0438\u0432\u0435\u0442";
        Backend backend = new Backend();
        backend.langResult = languageResult();
        backend.textResult = textResult(expectedText);
        ServiceRecordImpl delegate = ServiceRecordImpl.createRemote(
                new Peer("001122AABBCC"), 1, backend, 59);
        RemoteServiceRecord record = new RemoteServiceRecord(delegate, backend);

        require(record.populateRecord(new int[] { 0x0006 }),
                "language populate");
        require(record.populateRecord(new int[] { 0x0101 }),
                "second populate");
        require(backend.observed != null && backend.observed.size() == 1 &&
                backend.observed.baseAt(0) == 0x0100 &&
                backend.observed.mibAt(0) == 106,
                "committed context is used by the next populate");
        require(record.languageContext().baseAt(0) == 0x0100,
                "record exposes the same owner context");
        DataElement description = record.getAttributeValue(0x0101);
        require(description != null &&
                description.getDataType() == DataElement.STRING &&
                expectedText.equals(description.getValue()),
                "raw UTF-8 text used the committed context");
        System.out.println("PM-BLUETOOTH-SDP-CONTEXT single-owner inherit");
    }

    /** One 0x0101 STRING with raw UTF-8 bytes. */
    private static SdpValueMapper.Result textResult(String text)
            throws Exception {
        byte[] bytes = text.getBytes("UTF-8");
        SdpValueMapper.Value[] values = new SdpValueMapper.Value[] {
            new SdpValueMapper.Value(SdpValueMapper.DE_TEXT, 5, false, false,
                    0, 0, bytes.length, SdpValueMapper.NO_INDEX, 0,
                    SdpValueMapper.NO_INDEX)
        };
        SdpValueMapper.Attribute[] attrs = new SdpValueMapper.Attribute[] {
            new SdpValueMapper.Attribute(0x0101, 0)
        };
        SdpValueMapper.Record[] records = new SdpValueMapper.Record[] {
            new SdpValueMapper.Record(1, true, 0, bytes.length, 0, 1, null)
        };
        return new SdpValueMapper.Result(bytes, values, attrs, records);
    }

    /** One 0x0006 list: en, MIB 106, base 0x0100. */
    private static SdpValueMapper.Result languageResult() {
        SdpValueMapper.Value[] values = new SdpValueMapper.Value[] {
            new SdpValueMapper.Value(SdpValueMapper.DE_SEQ, 5, false, false, 0,
                    0, 0, 1, 3, SdpValueMapper.NO_INDEX),
            new SdpValueMapper.Value(SdpValueMapper.DE_UINT, 1, false, true,
                    0x656e, 0, 2, SdpValueMapper.NO_INDEX, 0, 2),
            new SdpValueMapper.Value(SdpValueMapper.DE_UINT, 1, false, true,
                    106, 0, 2, SdpValueMapper.NO_INDEX, 0, 3),
            new SdpValueMapper.Value(SdpValueMapper.DE_UINT, 1, false, true,
                    0x0100, 0, 2, SdpValueMapper.NO_INDEX, 0,
                    SdpValueMapper.NO_INDEX)
        };
        SdpValueMapper.Attribute[] attrs = new SdpValueMapper.Attribute[] {
            new SdpValueMapper.Attribute(0x0006, 0)
        };
        byte[] compact = new byte[] {
            0x00, 0x6a, 0x01, 0x00
        };
        SdpValueMapper.Record[] records = new SdpValueMapper.Record[] {
            new SdpValueMapper.Record(1, true, 0, 0, 0, 1, compact)
        };
        return new SdpValueMapper.Result(new byte[0], values, attrs, records);
    }
}
