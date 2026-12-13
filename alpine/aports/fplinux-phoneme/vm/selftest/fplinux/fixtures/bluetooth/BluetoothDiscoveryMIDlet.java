// SPDX-License-Identifier: GPL-2.0-only
package fplinux.fixtures.bluetooth;

import javax.bluetooth.DeviceClass;
import javax.bluetooth.DiscoveryAgent;
import javax.bluetooth.DiscoveryListener;
import javax.bluetooth.LocalDevice;
import javax.bluetooth.RemoteDevice;
import javax.microedition.midlet.MIDlet;

public class BluetoothDiscoveryMIDlet extends MIDlet {
    private void run() throws Exception {
        LocalDevice local = LocalDevice.getLocalDevice();
        BluetoothProbe.require(
                "665544332211".equals(local.getBluetoothAddress()),
                "local adapter address");
        BluetoothProbe.require("Test adapter".equals(local.getFriendlyName()),
                "local adapter name");
        BluetoothProbe.require(local.getDeviceClass() != null &&
                local.getDeviceClass().getMajorDeviceClass() == 0x0200,
                "local adapter class");
        BluetoothProbe.require(LocalDevice.isPowerOn(), "adapter powered");
        BluetoothProbe.require(local.getDiscoverable() ==
                DiscoveryAgent.NOT_DISCOVERABLE, "adapter discoverable mode");
        DiscoveryAgent agent = local.getDiscoveryAgent();
        BluetoothProbe.require(agent.retrieveDevices(DiscoveryAgent.CACHED)
                == null, "no cached device before inquiry");
        BluetoothProbe.require(agent.retrieveDevices(DiscoveryAgent.PREKNOWN)
                == null, "no preknown device facility");

        InquiryRecorder recorder = new InquiryRecorder();
        BluetoothProbe.require(agent.startInquiry(DiscoveryAgent.GIAC,
                recorder), "general inquiry starts");
        recorder.awaitCompletion();
        BluetoothProbe.require(recorder.completions == 1 &&
                recorder.result == DiscoveryListener.INQUIRY_COMPLETED,
                "inquiry completed");
        BluetoothProbe.require(recorder.devices.size() == 2,
                "two inquiry devices");
        RemoteDevice device = null;
        RemoteDevice aliasOnly = null;
        DeviceClass cod = null;
        for (int i = 0; i < recorder.devices.size(); i++) {
            RemoteDevice candidate = (RemoteDevice) recorder.devices.elementAt(i);
            if ("AABBCCDDEEFF".equals(candidate.getBluetoothAddress())) {
                device = candidate;
                cod = (DeviceClass) recorder.classes.elementAt(i);
            } else if ("00AABBCCDDEE".equals(candidate.getBluetoothAddress())) {
                aliasOnly = candidate;
            }
        }
        BluetoothProbe.require(device != null && aliasOnly != null,
                "inquiry peer addresses");
        BluetoothProbe.require(cod.getMajorDeviceClass() == 0x0200,
                "inquiry peer class");
        BluetoothProbe.require("Nearby phone".equals(
                device.getFriendlyName(false)), "cached peer name");
        BluetoothProbe.require("Renamed phone".equals(
                device.getFriendlyName(true)), "live peer name");
        // The fake sends no Name signal and answers RemoteName once.  This
        // call must use the resolver result cached by the previous one.
        BluetoothProbe.require("Renamed phone".equals(
                device.getFriendlyName(false)),
                "resolver name served from cache without a second request");
        BluetoothProbe.require("Resolved phone".equals(
                aliasOnly.getFriendlyName(false)),
                "cache miss resolves Name instead of Alias");

        RemoteDevice[] cached =
                agent.retrieveDevices(DiscoveryAgent.CACHED);
        BluetoothProbe.require(cached != null && cached.length == 2,
                "cached discovery results");
        boolean cachedTarget = false;
        boolean cachedAlias = false;
        for (int i = 0; i < cached.length; i++) {
            cachedTarget |= "AABBCCDDEEFF".equals(cached[i].getBluetoothAddress());
            cachedAlias |= "00AABBCCDDEE".equals(cached[i].getBluetoothAddress());
        }
        BluetoothProbe.require(cachedTarget && cachedAlias,
                "cached discovery addresses");
        System.out.println("PM-BLUETOOTH discovery AABBCCDDEEFF");
        System.out.println("PM-BLUETOOTH cached AABBCCDDEEFF");
        System.out.println("PM-BLUETOOTH completed 0");
    }

    protected void startApp() {
        try {
            run();
        } catch (Throwable failure) {
            failure.printStackTrace();
            System.out.println("PM-BLUETOOTH FAIL " + failure);
        }
        notifyDestroyed();
    }

    protected void pauseApp() {
    }

    protected void destroyApp(boolean unconditional) {
    }
}
