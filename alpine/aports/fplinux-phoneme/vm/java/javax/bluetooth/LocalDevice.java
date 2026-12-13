// SPDX-License-Identifier: GPL-2.0-only
package javax.bluetooth;

import javax.microedition.io.Connection;
import org.fplinux.phoneme.bluetooth.Bluetooth;
import org.fplinux.phoneme.bluetooth.LocalService;
import org.fplinux.phoneme.bluetooth.LocalServiceRecord;

/**
 * The local Bluetooth device as BlueZ reports it. The adapter identity is
 * captured on the first successful access; power state and discoverability
 * stay live through the discovery agent.
 */
public class LocalDevice {
    private static LocalDevice instance;
    private static final Object LOCK = new Object();
    private static final Object DISCOVERABLE_LOCK = new Object();

    private final String address;
    private final String name;
    private final DiscoveryAgent discoveryAgent = new DiscoveryAgent();

    private LocalDevice(String address, String name) {
        this.address = address;
        this.name = name;
    }

    public static LocalDevice getLocalDevice() throws BluetoothStateException {
        synchronized (LOCK) {
            if (instance == null) {
                if (!Bluetooth.ensure0()) {
                    throw new BluetoothStateException("Bluetooth is unavailable");
                }
                String address = Bluetooth.address0();
                if (address == null) {
                    throw new BluetoothStateException(
                            "Bluetooth address is unavailable");
                }
                RemoteDevice.setLocalAddress(address);
                instance = new LocalDevice(address, Bluetooth.name0());
            }
            return instance;
        }
    }

    public static String getProperty(String property) {
        if (property == null) {
            throw new NullPointerException("property");
        }
        // The VM system properties are the single value owner; expose only
        // the names that JSR-82 defines.
        if (property.startsWith("bluetooth.")) {
            return System.getProperty(property);
        }
        return null;
    }

    public static boolean isPowerOn() {
        return Bluetooth.isPowerOn0();
    }

    public DiscoveryAgent getDiscoveryAgent() {
        return discoveryAgent;
    }

    public String getFriendlyName() {
        return name;
    }

    public DeviceClass getDeviceClass() {
        // The Class of Device is a live adapter property: a record add,
        // update or removal changes the major service bits on this same
        // LocalDevice object.
        int record = Bluetooth.class0();
        return record < 0 ? null : new DeviceClass(record);
    }

    public String getBluetoothAddress() {
        return address;
    }

    /**
     * Sets the discoverable mode requested by the application. GIAC, LIAC and
     * NOT_DISCOVERABLE are mapped to the BlueZ private mode interface; any
     * other assigned access code is reported as unsupported. BlueZ owns the
     * one-minute limited window and restores the previous mode, without
     * touching Pairable or disabling another owner's Connectable permission.
     */
    public boolean setDiscoverable(int mode) throws BluetoothStateException {
        if (mode != DiscoveryAgent.NOT_DISCOVERABLE &&
                (mode < DiscoveryAgent.LIAC ||
                 mode > DiscoveryAgent.LAST_ACCESS_CODE)) {
            throw new IllegalArgumentException("discoverable mode");
        }
        int nativeMode;
        if (mode == DiscoveryAgent.NOT_DISCOVERABLE) {
            nativeMode = 0;
        } else if (mode == DiscoveryAgent.GIAC) {
            nativeMode = 1;
        } else if (mode == DiscoveryAgent.LIAC) {
            nativeMode = 2;
        } else {
            // Assigned Numbers may define more access codes, but this device
            // and BlueZ support only general and limited discovery.
            return false;
        }
        synchronized (DISCOVERABLE_LOCK) {
            return Bluetooth.setDiscoverable0(
                    nativeMode, nativeMode == 2 ? 60 : 0);
        }
    }

    public int getDiscoverable() {
        return Bluetooth.discoverable0();
    }

    public ServiceRecord getRecord(Connection notifier) {
        if (notifier == null) {
            throw new NullPointerException("notifier");
        }
        if (notifier instanceof LocalService) {
            LocalService service = (LocalService) notifier;
            if (!service.isServiceClosed()) {
                return service.getServiceRecord();
            }
        }
        throw new IllegalArgumentException("not a Bluetooth service notifier");
    }

    public void updateRecord(ServiceRecord srvRecord) throws ServiceRegistrationException {
        if (srvRecord == null) {
            throw new NullPointerException("service record");
        }
        if (!(srvRecord instanceof LocalServiceRecord)) {
            throw new IllegalArgumentException("not a record of a local service");
        }
        LocalService owner = ((LocalServiceRecord) srvRecord).serviceOwner();
        if (owner == null) {
            throw new IllegalArgumentException("not a record of a local service");
        }
        if (owner.isServiceClosed()) {
            // A record issued before a successful close/removal is stale;
            // updating it is a no-op, not a registration error.
            return;
        }
        owner.updateServiceRecord(srvRecord);
    }
}
