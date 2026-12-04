// SPDX-License-Identifier: GPL-2.0-only
package fplinux.fixtures.canvas;

import com.nokia.mid.ui.DirectUtils;
import javax.microedition.lcdui.Graphics;
import javax.microedition.lcdui.Image;
import javax.microedition.midlet.MIDlet;

public class ImageAlphaMIDlet extends MIDlet {
    private static final int RED = 0xffff0000;
    private static final int GREEN = 0xff00ff00;
    private static final int BLUE = 0xff0000ff;
    private static final int YELLOW = 0xffffff00;
    private static final int CYAN = 0xff00ffff;
    private static final int MAGENTA = 0xffff00ff;

    private int failures;

    private void checkPixel(String scenario, int actual, int expected) {
        if (actual != expected) {
            failures++;
            System.out.println("PM-IMAGE " + scenario +
                " actual=0x" + Integer.toHexString(actual) +
                " expected=0x" + Integer.toHexString(expected));
        }
    }

    private void checkImage(String scenario, Image image, int[] expected) {
        int width = image.getWidth();
        int height = image.getHeight();
        int[] pixels = new int[width * height];
        image.getRGB(pixels, 0, width, 0, 0, width, height);
        for (int i = 0; i < pixels.length; i++) {
            checkPixel(scenario + " pixel " + i, pixels[i], expected[i]);
        }
    }

    private void drawRows(boolean alphaTarget) {
        String target = alphaTarget ? "Nokia image" : "opaque Image";
        int background = alphaTarget ? 0x40000000 : 0xff000000;
        Image image = alphaTarget ? DirectUtils.createImage(4, 3, background) :
            Image.createImage(4, 3);
        Graphics g = image.getGraphics();
        if (!alphaTarget) {
            g.setColor(0);
            g.fillRect(0, 0, 4, 3);
        }
        g.translate(1, 0);
        g.setClip(0, 0, 2, 3);

        // The clip removes the first column before drawing the same row three times.
        g.drawRGB(new int[] { RED, GREEN, BLUE, YELLOW }, 1, 0,
                  -1, 0, 3, 3, false);
        checkImage(target + " zero scan length", image, new int[] {
            background, BLUE, YELLOW, background,
            background, BLUE, YELLOW, background,
            background, BLUE, YELLOW, background,
        });

        g.drawRGB(new int[] { RED, GREEN, BLUE, YELLOW, CYAN, MAGENTA },
                  4, -2, 0, 0, 2, 3, true);
        checkImage(target + " negative scan length", image, new int[] {
            background, CYAN, MAGENTA, background,
            background, BLUE, YELLOW, background,
            background, RED, GREEN, background,
        });

        g.drawRGB(new int[] { RED, GREEN, BLUE, YELLOW }, 0, 1,
                  0, 0, 2, 3, false);
        checkImage(target + " overlapping rows", image, new int[] {
            background, RED, GREEN, background,
            background, GREEN, BLUE, background,
            background, BLUE, YELLOW, background,
        });
    }

    private static int pixel(Image image, int x, int y) {
        int[] rgb = new int[1];
        image.getRGB(rgb, 0, 1, x, y, 1, 1);
        return rgb[0];
    }

    private static int overWhite(Image image, int x, int y) {
        Image white = Image.createImage(16, 16);
        Graphics g = white.getGraphics();
        g.setColor(0xffffff);
        g.fillRect(0, 0, 16, 16);
        g.drawImage(image, 0, 0, Graphics.TOP | Graphics.LEFT);
        return pixel(white, x, y);
    }

    private void alphaAndCopy() {
        Image target = Image.createImage(8, 4);
        Graphics g = target.getGraphics();
        g.setColor(0xffffff);
        g.fillRect(0, 0, 8, 4);
        g.drawRGB(new int[] { 0x80000000 }, 0, 1, 0, 0, 1, 1, true);
        int red = (pixel(target, 0, 0) >> 16) & 0xff;
        // Half of white, within one RGB565 red step.
        if (red < 119 || red > 135) {
            failures++;
            System.out.println("PM-IMAGE drawRGB alpha red=" + red);
        }

        Image nokia = DirectUtils.createImage(16, 16, 0);
        Graphics n = nokia.getGraphics();
        n.setColor(0xff0000);
        n.fillRect(0, 0, 4, 16);
        checkPixel("Nokia fillRect", overWhite(nokia, 1, 1), RED);
        checkPixel("Nokia untouched", overWhite(nokia, 12, 1), 0xffffffff);
        Image copy = Image.createImage(nokia);
        checkPixel("copy drawn", overWhite(copy, 1, 1), RED);
        checkPixel("copy transparent", overWhite(copy, 12, 1), 0xffffffff);
    }

    private void drawShapes() {
        Image image = DirectUtils.createImage(10, 10, 0);
        Graphics g = image.getGraphics();
        g.setColor(RED);
        g.drawLine(1, 0, 1, 3);
        g.setColor(GREEN);
        g.drawRect(5, 0, 3, 3);
        g.setColor(BLUE);
        g.fillTriangle(1, 5, 1, 9, 5, 9);

        checkPixel("line", pixel(image, 1, 1), RED);
        checkPixel("rectangle edge", pixel(image, 5, 1), GREEN);
        checkPixel("rectangle interior", pixel(image, 6, 1), 0);
        checkPixel("filled triangle", pixel(image, 2, 8), BLUE);
        checkPixel("area outside shapes", pixel(image, 8, 8), 0);
    }

    protected void startApp() {
        drawRows(false);
        drawRows(true);
        alphaAndCopy();
        drawShapes();
        System.out.println("PM-IMAGE failures=" + failures);
        notifyDestroyed();
    }

    protected void pauseApp() {}

    protected void destroyApp(boolean unconditional) {}
}
