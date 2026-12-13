// SPDX-License-Identifier: GPL-2.0-only
package javax.microedition.m3g;

import java.util.Hashtable;
import java.util.Vector;

public class Sprite3D extends Node {
    static final int MAX_CROP_DIMENSION = 1024;

    private final boolean scaled;
    private Image2D image;
    private Appearance appearance;
    private int cropX, cropY, cropWidth, cropHeight;

    public Sprite3D(boolean scaled, Image2D image, Appearance appearance) {
        this.scaled = scaled;
        setImage(image);
        this.appearance = appearance;
    }

    public boolean isScaled() {
        return scaled;
    }

    public void setImage(Image2D value) {
        if (value == null) throw new NullPointerException();
        synchronized (STATE_LOCK) {
            image = value;
            setCropInternal(0, 0,
                Math.min(value.widthInternal(), MAX_CROP_DIMENSION),
                Math.min(value.heightInternal(), MAX_CROP_DIMENSION));
        }
    }

    public Image2D getImage() {
        synchronized (STATE_LOCK) {
            return image;
        }
    }

    public void setAppearance(Appearance value) {
        synchronized (STATE_LOCK) {
            appearance = value;
        }
    }

    public Appearance getAppearance() {
        synchronized (STATE_LOCK) {
            return appearance;
        }
    }

    public void setCrop(int x, int y, int width, int height) {
        if (width > MAX_CROP_DIMENSION || width < -MAX_CROP_DIMENSION ||
                height > MAX_CROP_DIMENSION || height < -MAX_CROP_DIMENSION) {
            throw new IllegalArgumentException("sprite crop dimensions");
        }
        synchronized (STATE_LOCK) {
            setCropInternal(x, y, width, height);
        }
    }

    private void setCropInternal(int x, int y, int width, int height) {
        cropX = x;
        cropY = y;
        cropWidth = width;
        cropHeight = height;
    }

    public int getCropX() {
        synchronized (STATE_LOCK) {
            return cropX;
        }
    }

    public int getCropY() {
        synchronized (STATE_LOCK) {
            return cropY;
        }
    }

    public int getCropWidth() {
        synchronized (STATE_LOCK) {
            return cropWidth;
        }
    }

    public int getCropHeight() {
        synchronized (STATE_LOCK) {
            return cropHeight;
        }
    }

    final boolean scaledInternal() { return scaled; }
    final Image2D imageInternal() { return image; }
    final Appearance appearanceInternal() { return appearance; }
    final int cropXInternal() { return cropX; }
    final int cropYInternal() { return cropY; }
    final int cropWidthInternal() { return cropWidth; }
    final int cropHeightInternal() { return cropHeight; }

    boolean animatable(int property) {
        return property == AnimationTrack.CROP || super.animatable(property);
    }

    void animated(int property, float[] values) {
        if (property == AnimationTrack.CROP) {
            // Two components move the crop rectangle, four also resize it.
            cropX = round(values[0]);
            cropY = round(values[1]);
            if (values.length == 4) {
                cropWidth = cropDimension(values[2]);
                cropHeight = cropDimension(values[3]);
            }
        } else {
            super.animated(property, values);
        }
    }

    private static int cropDimension(float value) {
        return Math.max(-MAX_CROP_DIMENSION, Math.min(MAX_CROP_DIMENSION, round(value)));
    }

    void references(Vector objects) {
        super.references(objects);
        addReference(objects, image);
        addReference(objects, appearance);
    }

    void pickNode(int pickScope, Transform model, float[] ray, RayIntersection best,
                  Group.CameraPick context) {
        if (context == null || !scaled || appearance == null ||
                (scope & pickScope) == 0) {
            return;
        }
        int width = Math.abs(cropWidth), height = Math.abs(cropHeight);
        if (width == 0 || height == 0 || context.groupToCamera == null) return;

        context.modelView.copyInternal(context.groupToCamera);
        context.modelView.postMultiply(model);
        if (!Rasterizer.spriteGeometry(this, context.modelView, context.projection,
                context.origin, context.reference, context.center, context.geometry)) {
            return;
        }
        double centerX = context.geometry[0];
        double centerY = context.geometry[1];
        double spriteWidth = context.geometry[3];
        double spriteHeight = context.geometry[4];
        if (!(spriteWidth > 0 && spriteHeight > 0)) return;
        double left = centerX - spriteWidth * .5;
        double right = centerX + spriteWidth * .5;
        double top = centerY + spriteHeight * .5;
        double bottom = centerY - spriteHeight * .5;
        if (!(context.ndcX >= left && context.ndcX <= right &&
                context.ndcY >= bottom && context.ndcY <= top)) {
            return;
        }
        double u = (context.ndcX - left) / spriteWidth;
        double v = (top - context.ndcY) / spriteHeight;
        if (u < 0) u = 0;
        if (u > 1) u = 1;
        if (v < 0) v = 0;
        if (v > 1) v = 1;

        long sourceX = cropPixel(cropX, cropWidth, u);
        long sourceY = cropPixel(cropY, cropHeight, v);
        if (sourceX < 0 || sourceX >= image.widthInternal() ||
                sourceY < 0 || sourceY >= image.heightInternal()) {
            return;
        }
        float threshold = appearance.compositing == null ? 0 :
            appearance.compositing.alphaThreshold;
        int alpha = image.pixels()[(int) sourceY * image.widthInternal() + (int) sourceX] >>> 24;
        if (alpha / 255f < threshold) return;

        // The sprite's constant-depth plane passes through its eye-space
        // origin. Solve that plane along the unprojected camera ray without
        // rounding the camera-space point through NDC depth.
        double[] cameraRay = context.cameraRay;
        double ex = context.origin[0], ey = context.origin[1];
        double ez = context.origin[2], ew = context.origin[3];
        float[] projection = context.projection.matrix;
        double z0 = projection[8] * ex + projection[9] * ey +
            projection[10] * ez + projection[11] * ew;
        double w0 = projection[12] * ex + projection[13] * ey +
            projection[14] * ez + projection[15] * ew;
        if (w0 == 0) return;
        double ax = w0 * projection[8] - z0 * projection[12];
        double ay = w0 * projection[9] - z0 * projection[13];
        double az = w0 * projection[10] - z0 * projection[14];
        double aw = w0 * projection[11] - z0 * projection[15];
        double offset = ax * cameraRay[0] + ay * cameraRay[1] + az * cameraRay[2] + aw;
        double slope = ax * cameraRay[3] + ay * cameraRay[4] + az * cameraRay[5];
        if (slope == 0) return;
        double distance = -offset / slope;
        if (!(distance >= 0) || distance == Double.POSITIVE_INFINITY) return;
        if (distance > best.distance ||
                (best.node != null && distance == best.distance)) {
            return;
        }
        best.node = this;
        best.distance = (float) distance;
        best.submesh = 0;
        best.normal[0] = 0;
        best.normal[1] = 0;
        best.normal[2] = 1;
        best.textureS[0] = (float) u;
        best.textureT[0] = (float) v;
    }

    private static long cropPixel(int origin, int size, double fraction) {
        int length = Math.abs(size);
        int pixel = (int) (fraction * length);
        if (pixel >= length) pixel = length - 1;
        if (pixel < 0) pixel = 0;
        return origin + (long) (size >= 0 ? pixel : length - 1 - pixel);
    }

    Object3D newCopy() {
        return new Sprite3D(scaled, image, appearance);
    }

    void copyFields(Object3D copy, Hashtable copies) {
        super.copyFields(copy, copies);
        ((Sprite3D) copy).setCrop(cropX, cropY, cropWidth, cropHeight);
    }
}
