// SPDX-License-Identifier: GPL-2.0-only
package fplinux.fixtures.jit;

import javax.microedition.midlet.MIDlet;

// Patterns that compiled code once got wrong: integer stores next to cached
// float constants, float and double values at branch merges, constants
// across a float remainder, conditional double zeros, an inlined arraycopy
// inside try, instanceof used as a boolean and a field load cached across a
// store that compilation resolved. Every check counts wrong results.
public final class JitRegressionMIDlet extends MIDlet {
    private static final int ROUNDS = 20000;

    private float speed, position;
    private int frame;

    private static final class Holder {
        float value;
        int state;
    }

    private static class Base {
        int x;
    }

    private static final class Derived extends Base {
        // Compiled while its branch has never run, so the store to the
        // field of the parameter is still unresolved then.
        int alias(Base other, boolean store) {
            if (store) {
                int read = x;
                other.x = read + 1;
                return x;
            }
            return 0;
        }
    }

    private static final int[] ARRAY = new int[16];
    private boolean flag;

    private void step(float delta) {
        speed = speed * 0.9f - delta;
        if (speed < 0f) {
            speed = 0f;
            frame = 0;
        }
        position = position + speed;
    }

    private static void update(Holder holder, float value) {
        holder.value = value * 0.9f;
        if (value < 0f) {
            holder.state = 0;
        }
    }

    private static float magnitude(float x) {
        return x > 0f ? x : -x;
    }

    private static double magnitude(double x) {
        return x >= 0 ? x : -x;
    }

    private static float pick(int k, float x, float y) {
        float v;
        if (k == 0) {
            v = x;
        } else if (k == 1) {
            v = 1.5f;
        } else {
            v = y * 2f;
        }
        return v * 0.5f;
    }

    private static float remainder(float x, float y, float z) {
        float a = x * 2.5f;
        float b = y % z;
        return a + b * 2.5f;
    }

    private static double zeroOrOneAndAHalf(boolean zero) {
        return zero ? 0.0 : 1.5;
    }

    private static double mixed(float p, float x, double y) {
        float a = x * 2.0f;
        double b = y * 2.0;
        return b + a + p;
    }

    private static int copiedExpected(int p, int q) {
        return p * 3 + q * 15 + (p ^ q) * 5 + (p + q) * 7 + (p - q) * 11 +
            ((p * 3) ^ (q * 5)) * 13;
    }

    // The static type proves the subtype; only null gives false.
    private static int isString(String value) {
        boolean result = value instanceof String;
        int r = 0;
        if (result == true) {
            r = 1;
        }
        return r;
    }

    private static int storeIsString(JitRegressionMIDlet target, String value) {
        target.flag = value instanceof String;
        return target.flag ? 1 : 0;
    }

    protected void startApp() {
        int[] bad = new int[10];
        Holder holder = new Holder();
        Derived derived = new Derived();
        String text = new String("x");
        int copiedCalls = 0, copiedValid = 0, copiedInvalid = 0;
        for (int i = 0; i < ROUNDS; i++) {
            speed = i & 3;
            frame = 5;
            step(1f);
            if (frame != (((i & 3) * 0.9f - 1f) < 0f ? 0 : 5)) bad[0]++;
            holder.state = 7;
            update(holder, (i & 1) - 0.5f);
            if (holder.state != ((i & 1) == 0 ? 0 : 7)) bad[1]++;
            float f = i - ROUNDS / 2;
            if (magnitude(f) != Math.abs(f)) bad[2]++;
            double d = i - ROUNDS / 2;
            if (magnitude(d) != Math.abs(d)) bad[3]++;
            int k = i % 3;
            if (pick(k, i, 3f) != (k == 0 ? i * 0.5f : k == 1 ? 0.75f : 3f)) bad[4]++;
            if (remainder(2f, 7f, 4f) != 2f * 2.5f + 3f * 2.5f) bad[5]++;
            if (zeroOrOneAndAHalf((i & 1) == 0) != ((i & 1) == 0 ? 0.0 : 1.5)) bad[6]++;
            if (mixed(0.125f, 3f, 5.0) != 10.0 + 6.0 + 0.125) bad[6]++;
            if ((i & 7) == 0) {
                // Keep the arraycopy in startApp: the trace requires this
                // method to be compiled, while a short separate callee can
                // finish without a compiler tick sampling it. n cycles 1..4;
                // only n=1 is valid for destination 15 of a 16-element array.
                if (i == ROUNDS - 32) {
                    System.out.println("PM-JIT-REGRESSION copy-tail");
                }
                int p = i, q = i + 7;
                int n = 1 + ((i >>> 3) & 3);
                int source = 0x1000 + i;
                ARRAY[7] = source;
                ARRAY[15] = 0x7fff;
                copiedCalls++;
                int u = p * 3, v = q * 5, w = p ^ q, x = p + q, y = p - q, z = u ^ v;
                try {
                    System.arraycopy(ARRAY, 7, ARRAY, 15, n);
                    copiedValid++;
                    if (n != 1 || ARRAY[15] != source) bad[7]++;
                } catch (IndexOutOfBoundsException e) {
                    copiedInvalid++;
                    if (n == 1 || ARRAY[15] != 0x7fff) bad[7]++;
                }
                if (u + v * 3 + w * 5 + x * 7 + y * 11 + z * 13 !=
                        copiedExpected(p, q)) {
                    bad[7]++;
                }
            }
            if (isString(text) != 1 || storeIsString(this, text) != 1 ||
                    isString(null) != 0) {
                bad[8]++;
            }
            derived.alias(derived, false);
        }
        System.out.println("PM-JIT-REGRESSION loop-done");
        System.out.println("PM-JIT-REGRESSION copies=" + copiedCalls +
            " valid=" + copiedValid + " invalid=" + copiedInvalid);
        derived.x = 10;
        if (derived.alias(derived, true) != 11) bad[9]++;
        int total = 0;
        for (int i = 0; i < bad.length; i++) {
            if (bad[i] != 0) System.out.println("PM-JIT-REGRESSION check " + i + " bad=" + bad[i]);
            total += bad[i];
        }
        System.out.println("PM-JIT-REGRESSION bad=" + total);
        notifyDestroyed();
    }

    protected void pauseApp() {
    }

    protected void destroyApp(boolean unconditional) {
    }
}
