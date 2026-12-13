// SPDX-License-Identifier: GPL-2.0-only
package javax.obex;

/**
 * Holds a user name and password combination.
 */
public class PasswordAuthentication {

    private final byte[] userName;
    private final byte[] password;

    /**
     * Creates a new PasswordAuthentication.
     *
     * @param userName the user name, or null
     * @param password the password
     * @throws NullPointerException if password is null
     */
    public PasswordAuthentication(byte[] userName, byte[] password) {
        if (password == null) {
            throw new NullPointerException("password");
        }
        this.userName = userName;
        this.password = password;
    }

    /**
     * Returns the user name.
     *
     * @return the user name, or null
     */
    public byte[] getUserName() {
        return userName;
    }

    /**
     * Returns the password.
     *
     * @return the password
     */
    public byte[] getPassword() {
        return password;
    }
}
