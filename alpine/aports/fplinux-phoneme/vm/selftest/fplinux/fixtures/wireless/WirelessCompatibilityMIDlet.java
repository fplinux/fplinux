// SPDX-License-Identifier: GPL-2.0-only
package fplinux.fixtures.wireless;

import java.io.IOException;
import java.util.Enumeration;
import javax.bluetooth.BluetoothConnectionException;
import javax.bluetooth.BluetoothStateException;
import javax.bluetooth.DataElement;
import javax.bluetooth.DeviceClass;
import javax.bluetooth.LocalDevice;
import javax.bluetooth.RemoteDevice;
import javax.bluetooth.UUID;
import javax.microedition.io.Connection;
import javax.microedition.io.ConnectionNotFoundException;
import javax.microedition.io.Connector;
import javax.microedition.midlet.MIDlet;
import javax.wireless.messaging.MessageConnection;

public class WirelessCompatibilityMIDlet extends MIDlet {
    private static class Peer extends RemoteDevice {
        Peer(String address) {
            super(address);
        }
    }

    private static void require(boolean condition, String check) {
        if (!condition) {
            throw new IllegalStateException(check);
        }
    }

    private static void checkUuids() {
        UUID serialPort = new UUID(0x1101L);
        UUID expanded = new UUID("0000110100001000800000805f9b34fb", false);
        require(serialPort.equals(expanded), "expanded serial port UUID");
        require(serialPort.hashCode() == expanded.hashCode(), "equal UUID hash");
        require(serialPort.equals(new UUID("00001101", true)), "short UUID leading zeros");
        require("110100001000800000805F9B34FB".equals(serialPort.toString()), "full UUID text");
        require(serialPort.equals(new UUID(serialPort.toString(), false)), "UUID text round trip");
        require("FFFFFFFF00001000800000805F9B34FB"
                .equals(new UUID(0xFFFFFFFFL).toString()), "32-bit unsigned UUID");
        require("DEAD0000BEEF0000123456789ABCDEF0"
                .equals(new UUID("dead0000beef0000123456789abcdef0", false).toString()),
                "128-bit UUID");
        require("0".equals(new UUID("0000", false).toString()), "zero UUID");
        try {
            new UUID("0x1101", true);
            throw new IllegalStateException("UUID accepted a prefix");
        } catch (NumberFormatException expected) {
            System.out.println("PM-WIRELESS UUID values");
        }
    }

    private static void requireNoObjectValue(DataElement element) {
        try {
            element.getValue();
            throw new IllegalStateException("object getter accepted a primitive or NULL");
        } catch (ClassCastException expected) {
        }
    }

    private static void checkWideInteger(int type, int length) {
        byte[] input = new byte[length];
        input[0] = (byte) 0xFE;
        input[length - 1] = 7;
        DataElement element = new DataElement(type, input);
        input[0] = 0;
        byte[] output = (byte[]) element.getValue();
        require(output.length == length && output[0] == (byte) 0xFE && output[length - 1] == 7,
                "wide SDP integer value");
        output[length - 1] = 0;
        require(((byte[]) element.getValue())[length - 1] == 7, "wide SDP integer copy");
    }

    private static void checkDataElements() {
        DataElement unsigned = new DataElement(DataElement.U_INT_4, 4294967295L);
        DataElement signed = new DataElement(DataElement.INT_8, Long.MIN_VALUE);
        DataElement flag = new DataElement(true);
        require(unsigned.getDataType() == 10 && unsigned.getLong() == 4294967295L,
                "unsigned SDP integer");
        require(signed.getDataType() == 19 && signed.getLong() == -9223372036854775808L,
                "signed SDP integer");
        require(flag.getDataType() == 40 && flag.getBoolean(), "SDP boolean");
        requireNoObjectValue(unsigned);
        requireNoObjectValue(flag);
        requireNoObjectValue(new DataElement(DataElement.NULL));

        checkWideInteger(DataElement.U_INT_8, 8);
        checkWideInteger(DataElement.U_INT_16, 16);
        checkWideInteger(DataElement.INT_16, 16);
        try {
            new DataElement(DataElement.U_INT_1, 256L);
            throw new IllegalStateException("out-of-range SDP integer");
        } catch (IllegalArgumentException expected) {
        }
        try {
            new DataElement(DataElement.STRING, null);
            throw new IllegalStateException("null SDP string");
        } catch (IllegalArgumentException expected) {
        }

        DataElement name = new DataElement(DataElement.STRING, "hands-free");
        DataElement alternative = new DataElement(DataElement.DATALT);
        alternative.addElement(name);
        DataElement sequence = new DataElement(DataElement.DATSEQ);
        sequence.addElement(alternative);
        sequence.insertElementAt(flag, 0);
        sequence.addElement(flag);
        require(sequence.getSize() == 3 && sequence.removeElement(flag), "SDP sequence mutation");
        require(!sequence.removeElement(new DataElement(true)), "SDP sequence element identity");
        Enumeration elements = (Enumeration) sequence.getValue();
        require(sequence.getSize() == 2 && elements.nextElement() == alternative
                && elements.nextElement() == flag && !elements.hasMoreElements(), "SDP sequence order");
        Enumeration alternatives = (Enumeration) alternative.getValue();
        require(alternatives.nextElement() == name && !alternatives.hasMoreElements()
                && "hands-free".equals(name.getValue()), "nested SDP alternative");
        System.out.println("PM-WIRELESS SDP values");
    }

    private static void checkBluetoothIdentity() {
        DeviceClass device = new DeviceClass(0x5A020F);
        require(device.getServiceClasses() == 0x5A0000 && device.getMajorDeviceClass() == 0x0200
                && device.getMinorDeviceClass() == 0x0C, "Bluetooth class masks");
        Peer lower = new Peer("0023afaa2233");
        Peer upper = new Peer("0023AFAA2233");
        require(upper.getBluetoothAddress().equals(lower.getBluetoothAddress())
                && lower.equals(upper) && lower.hashCode() == upper.hashCode(), "peer identity");
        BluetoothConnectionException failure = new BluetoothConnectionException(
                BluetoothConnectionException.UNACCEPTABLE_PARAMS, "parameters");
        require(failure.getStatus() == 6 && "parameters".equals(failure.getMessage()),
                "Bluetooth connection exception");
        System.out.println("PM-WIRELESS Bluetooth identity");
    }

    private static void requireNoConnection(String url) {
        try {
            Connection connection = Connector.open(url);
            connection.close();
            throw new IllegalStateException("wireless transport opened: " + url);
        } catch (ConnectionNotFoundException expected) {
        } catch (IOException unexpected) {
            throw new IllegalStateException(unexpected.toString());
        }
    }

    private static void requireBtgoepRadioFailure(String url) {
        try {
            Connector.open(url).close();
            throw new IllegalStateException("btgoep opened without radio: " + url);
        } catch (ConnectionNotFoundException unexpected) {
            throw new IllegalStateException("btgoep handler is missing: " + url);
        } catch (BluetoothStateException expected) {
        } catch (BluetoothConnectionException expected) {
            /* The RFCOMM-backed GOEP handler currently reports a Bluetooth
             * connection failure for an absent radio; either Bluetooth
             * failure proves the handler exists and did not silently open. */
        } catch (IOException unexpected) {
            throw new IllegalStateException(unexpected.toString());
        }
    }

    private static void requireBtl2capState(String url) {
        try {
            Connector.open(url).close();
            throw new IllegalStateException("btl2cap opened without radio: " + url);
        } catch (BluetoothStateException expected) {
        } catch (IOException unexpected) {
            throw new IllegalStateException(unexpected.toString());
        }
    }

    private static void requireInvalidBtl2cap(String url) {
        try {
            Connector.open(url).close();
            throw new IllegalStateException("btl2cap accepted invalid URL: " + url);
        } catch (IllegalArgumentException expected) {
        } catch (IOException unexpected) {
            throw new IllegalStateException(unexpected.toString());
        }
    }

    private static void requireBtl2capStatus(String url, int status) {
        try {
            Connector.open(url).close();
            throw new IllegalStateException("btl2cap accepted invalid options: " + url);
        } catch (BluetoothConnectionException expected) {
            if (expected.getStatus() != status) {
                throw new IllegalStateException("btl2cap status " +
                        expected.getStatus() + " expected " + status +
                        ": " + url);
            }
        } catch (IOException unexpected) {
            throw new IllegalStateException(unexpected.toString());
        }
    }

    private static void requireInvalidBtspp(String url) {
        try {
            Connector.open(url).close();
            throw new IllegalStateException("btspp accepted invalid URL: " + url);
        } catch (IllegalArgumentException expected) {
        } catch (IOException unexpected) {
            throw new IllegalStateException(unexpected.toString());
        }
    }

    private static void requireBtsppStatus(String url, int status) {
        try {
            Connector.open(url).close();
            throw new IllegalStateException("btspp opened without radio: " + url);
        } catch (BluetoothConnectionException expected) {
            if (expected.getStatus() != status) {
                throw new IllegalStateException("btspp status " +
                        expected.getStatus() + " expected " + status +
                        ": " + url);
            }
        } catch (IOException unexpected) {
            throw new IllegalStateException(unexpected.toString());
        }
    }

    private static void checkBluetoothAvailability() {
        require(!LocalDevice.isPowerOn(), "Bluetooth is powered off when absent");
        require("1.1.1".equals(LocalDevice.getProperty("bluetooth.api.version"))
                && "1.1.1".equals(
                        System.getProperty("bluetooth.api.version")),
                "Bluetooth API version property");
        require("1.1.1".equals(System.getProperty("obex.api.version")),
                "OBEX API version property");
        require("false".equals(
                LocalDevice.getProperty("bluetooth.master.switch"))
                && "false".equals(
                        System.getProperty("bluetooth.master.switch")),
                "Bluetooth master switch property");
        require("65535".equals(
                LocalDevice.getProperty("bluetooth.l2cap.receiveMTU.max"))
                && "65535".equals(
                        System.getProperty("bluetooth.l2cap.receiveMTU.max")),
                "Bluetooth L2CAP receive MTU property");
        require("1".equals(LocalDevice.getProperty("bluetooth.sd.trans.max"))
                && "1".equals(
                        System.getProperty("bluetooth.sd.trans.max")),
                "Bluetooth SDP transaction property");
        require("59".equals(
                LocalDevice.getProperty("bluetooth.sd.attr.retrievable.max"))
                && "59".equals(
                        System.getProperty(
                                "bluetooth.sd.attr.retrievable.max")),
                "Bluetooth SDP attribute property");
        require(LocalDevice.getProperty("bluetooth.unknown") == null,
                "unknown Bluetooth property");
        try {
            LocalDevice.getProperty(null);
            throw new IllegalStateException("null Bluetooth property accepted");
        } catch (NullPointerException expected) {
        }
        System.out.println("PM-WIRELESS Bluetooth properties available");
        try {
            LocalDevice.getLocalDevice();
            throw new IllegalStateException("local Bluetooth device became available");
        } catch (BluetoothStateException expected) {
        }
        requireBtsppStatus(
                "btspp://localhost:0000110100001000800000805f9b34fb;name=x",
                BluetoothConnectionException.FAILED_NOINFO);
        requireInvalidBtspp("btspp://0023AFAA223:1");
        requireInvalidBtspp("btspp://0023AFAA223Z:1");
        requireInvalidBtspp("btspp://0023AFAA2233:0");
        requireInvalidBtspp("btspp://0023AFAA2233:31");
        requireInvalidBtspp("btspp://0023AFAA2233:3;name=x");
        requireInvalidBtspp("btspp://0023AFAA2233:3;bogus=true");
        requireInvalidBtspp("btspp://0023AFAA2233:3;encrypt=true;encrypt=false");
        requireInvalidBtspp("btspp://0023AFAA2233:3;authenticate=maybe");
        requireInvalidBtspp(
                "btspp://0023AFAA2233:00000000000000000000000000000001");
        requireBtsppStatus("btspp://0023AFAA2233:1",
                BluetoothConnectionException.FAILED_NOINFO);
        requireBtsppStatus("btspp://0023AFAA2233:01",
                BluetoothConnectionException.FAILED_NOINFO);
        requireBtsppStatus(
                "btspp://0023AFAA2233:1;authenticate=true;encrypt=true;master=false",
                BluetoothConnectionException.FAILED_NOINFO);
        requireBtsppStatus("btspp://0023AFAA2233:1;master=true",
                BluetoothConnectionException.UNACCEPTABLE_PARAMS);
        requireBtsppStatus("btspp://0023AFAA2233:1;authorize=true",
                BluetoothConnectionException.UNACCEPTABLE_PARAMS);
        requireBtsppStatus(
                "btspp://0023AFAA2233:1;authenticate=false;encrypt=true",
                BluetoothConnectionException.UNACCEPTABLE_PARAMS);
        requireBtsppStatus("btspp://localhost:1101;name=server",
                BluetoothConnectionException.FAILED_NOINFO);
        requireBtsppStatus(
                "btspp://localhost:8A2F5C1D7E3B4A96B8C0D2E4F6071829;"
                + "name=server",
                BluetoothConnectionException.FAILED_NOINFO);
        requireBtsppStatus(
                "btspp://localhost:110112;name=server;authorize=true",
                BluetoothConnectionException.FAILED_NOINFO);
        requireBtsppStatus(
                "btspp://localhost:123456789;name=server;authorize=true",
                BluetoothConnectionException.FAILED_NOINFO);
        requireBtsppStatus(
                "btspp://localhost:123456789ABCDEF0123456789ABCDEF;"
                + "name=server;authorize=true",
                BluetoothConnectionException.FAILED_NOINFO);
        requireBtsppStatus("btspp://localhost:1101;name=server;authorize=true",
                BluetoothConnectionException.FAILED_NOINFO);
        requireBtsppStatus("btspp://localhost:1101;name=server;master=true",
                BluetoothConnectionException.UNACCEPTABLE_PARAMS);
        requireInvalidBtspp("btspp://localhost:1101;name=bad!");
        requireInvalidBtspp("btspp://localhost:1101;name=a;name=b");
        requireInvalidBtspp("btspp://localhost:1101;name=a;unknown=x");
        requireBtl2capState("btl2cap://0023AFAA2233:1001");
        requireBtl2capState("btl2cap://0023AFAA2233:1001;TransmitMTU=0");
        requireBtl2capState("btl2cap://localhost:ABCD;name=server");
        requireInvalidBtl2cap("btl2cap://0023AFAA2233:1002");
        requireInvalidBtl2cap("btl2cap://0023AFAA2233:100");
        requireBtl2capStatus("btl2cap://0023AFAA2233:1001;ReceiveMTU=0",
                BluetoothConnectionException.UNACCEPTABLE_PARAMS);
        requireBtl2capStatus("btl2cap://0023AFAA2233:1001;ReceiveMTU=47",
                BluetoothConnectionException.UNACCEPTABLE_PARAMS);
        requireBtl2capStatus("btl2cap://0023AFAA2233:1001;master=true",
                BluetoothConnectionException.UNACCEPTABLE_PARAMS);
        requireBtgoepRadioFailure("btgoep://0023AFAA2233:1");
        System.out.println("PM-WIRELESS Bluetooth transports need radio");
    }

    private static void checkMessagingAvailability() {
        try {
            Class.forName("javax.wireless.messaging.Message");
            Class.forName("javax.wireless.messaging.BinaryMessage");
            Class.forName("javax.wireless.messaging.TextMessage");
            Class.forName("javax.wireless.messaging.MessageListener");
        } catch (ClassNotFoundException missing) {
            throw new IllegalStateException(missing.toString());
        }
        try {
            MessageConnection connection = (MessageConnection) Connector.open("sms://+15551234567");
            connection.close();
            throw new IllegalStateException("SMS transport opened");
        } catch (ConnectionNotFoundException expected) {
        } catch (IOException unexpected) {
            throw new IllegalStateException(unexpected.toString());
        }
        requireNoConnection("sms://:5000");
        requireNoConnection("cbs://:50");
        System.out.println("PM-WIRELESS SMS and CBS unavailable");
    }

    protected void startApp() {
        checkUuids();
        checkDataElements();
        checkBluetoothIdentity();
        checkBluetoothAvailability();
        checkMessagingAvailability();
        notifyDestroyed();
    }

    protected void pauseApp() { }

    protected void destroyApp(boolean unconditional) { }
}
