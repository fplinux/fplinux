// SPDX-License-Identifier: GPL-2.0-only
package fplinux.fixtures.httpempty;

import java.io.IOException;
import java.io.InputStream;
import javax.microedition.io.Connector;
import javax.microedition.io.HttpConnection;
import javax.microedition.midlet.MIDlet;

public final class EmptyResponseMIDlet extends MIDlet implements Runnable {
    protected void startApp() {
        new Thread(this).start();
    }

    protected void pauseApp() {}
    protected void destroyApp(boolean unconditional) {}

    public void run() {
        try {
            check("GET", "/204", 204);
            check("GET", "/304", 304);
            check("GET", "/204-chunked", 204);
            check("GET", "/304-chunked", 304);
            check("HEAD", "/head", 200);
            System.out.println("PM-HTTP-EMPTY pass");
        } catch (Throwable error) {
            System.out.println("PM-HTTP-EMPTY failure: " + error);
            error.printStackTrace();
        } finally {
            notifyDestroyed();
        }
    }

    private void check(String method, String path, int status) throws IOException {
        HttpConnection connection = (HttpConnection)Connector.open(
            "http://127.0.0.1:" + getAppProperty("Test-Port") + path);
        try {
            connection.setRequestMethod(method);
            if (connection.getResponseCode() != status) {
                throw new IOException("Unexpected status for " + path);
            }
            InputStream input = connection.openInputStream();
            try {
                if (input.read() != -1) {
                    throw new IOException("Unexpected body for " + path);
                }
            } finally {
                input.close();
            }
        } finally {
            connection.close();
        }
    }
}
