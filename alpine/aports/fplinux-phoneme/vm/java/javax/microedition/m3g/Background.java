// SPDX-License-Identifier: GPL-2.0-only
package javax.microedition.m3g;

import java.util.Hashtable;
import java.util.Vector;

public class Background extends Object3D {
    public static final int BORDER = 32;
    public static final int REPEAT = 33;

    int color;
    Image2D image;
    int x, y, width, height;
    int modeX = BORDER, modeY = BORDER;
    boolean depthClear = true, colorClear = true;

    public Image2D getImage() {
        synchronized (STATE_LOCK) { return image; }
    }

    public void setImage(Image2D value) {
        if (value != null && value.formatInternal() != Image2D.RGB &&
                value.formatInternal() != Image2D.RGBA) {
            throw new IllegalArgumentException("background image format");
        }
        synchronized (STATE_LOCK) {
            image = value;
            if (value != null) {
                setCropInternal(0, 0, value.widthInternal(), value.heightInternal());
            }
        }
    }

    public void setImageMode(int horizontal, int vertical) {
        if ((horizontal != BORDER && horizontal != REPEAT) ||
                (vertical != BORDER && vertical != REPEAT)) {
            throw new IllegalArgumentException("background image mode");
        }
        synchronized (STATE_LOCK) { modeX = horizontal; modeY = vertical; }
    }

    public int getImageModeX() {
        synchronized (STATE_LOCK) { return modeX; }
    }

    public int getImageModeY() {
        synchronized (STATE_LOCK) { return modeY; }
    }

    public void setColor(int argb) {
        synchronized (STATE_LOCK) { color = argb; }
    }

    public int getColor() {
        synchronized (STATE_LOCK) { return color; }
    }

    public boolean isColorClearEnabled() {
        synchronized (STATE_LOCK) { return colorClear; }
    }

    public boolean isDepthClearEnabled() {
        synchronized (STATE_LOCK) { return depthClear; }
    }

    public int getCropX() {
        synchronized (STATE_LOCK) { return x; }
    }

    public int getCropY() {
        synchronized (STATE_LOCK) { return y; }
    }

    public int getCropWidth() {
        synchronized (STATE_LOCK) { return width; }
    }

    public int getCropHeight() {
        synchronized (STATE_LOCK) { return height; }
    }

    public void setColorClearEnable(boolean enabled) {
        synchronized (STATE_LOCK) { colorClear = enabled; }
    }

    public void setDepthClearEnable(boolean enabled) {
        synchronized (STATE_LOCK) { depthClear = enabled; }
    }

    public void setCrop(int x, int y, int width, int height) {
        if (width < 0 || height < 0) {
            throw new IllegalArgumentException("background crop");
        }
        synchronized (STATE_LOCK) {
            setCropInternal(x, y, width, height);
        }
    }

    private void setCropInternal(int x, int y, int width, int height) {
        this.x = x;
        this.y = y;
        this.width = width;
        this.height = height;
    }

    boolean animatable(int property) {
        return property == AnimationTrack.ALPHA ||
            property == AnimationTrack.COLOR || property == AnimationTrack.CROP;
    }

    void animated(int property, float[] values) {
        if (property == AnimationTrack.ALPHA) {
            color = channel(values[0]) << 24 | (color & 0x00ffffff);
        } else if (property == AnimationTrack.COLOR) {
            color = (color & 0xff000000) | rgb(values);
        } else {
            // Two components move the crop rectangle, four also resize it.
            x = round(values[0]);
            y = round(values[1]);
            if (values.length >= 4) {
                width = Math.max(0, round(values[2]));
                height = Math.max(0, round(values[3]));
            }
        }
    }

    void references(Vector objects) {
        super.references(objects);
        addReference(objects, image);
    }

    Object3D newCopy() {
        return new Background();
    }

    void copyFields(Object3D copy, Hashtable copies) {
        super.copyFields(copy, copies);
        Background target = (Background) copy;
        target.color = color;
        target.image = image;
        target.modeX = modeX;
        target.modeY = modeY;
        target.x = x;
        target.y = y;
        target.width = width;
        target.height = height;
        target.depthClear = depthClear;
        target.colorClear = colorClear;
    }
}
