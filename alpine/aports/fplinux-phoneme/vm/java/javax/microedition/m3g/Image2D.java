// SPDX-License-Identifier: GPL-2.0-only
package javax.microedition.m3g;

import javax.microedition.lcdui.Image;

public class Image2D extends Object3D {
    public static final int ALPHA = 96;
    public static final int LUMINANCE = 97;
    public static final int LUMINANCE_ALPHA = 98;
    public static final int RGB = 99;
    public static final int RGBA = 100;

    final int format;
    private final int width, height;
    private final boolean mutable;
    // ARGB texels as the renderer reads them: ALPHA keeps only the alpha channel,
    // luminance formats repeat the level in the color channels. When mipmaps
    // have been generated, the base level stays at offset zero and the smaller
    // levels follow it in the same array.
    private int[] pixels;
    // { width, height, offset } of every level, or null until a texture samples
    // this image with mipmap filtering.
    private int[] levels;

    public Image2D(int format, Object provider) {
        if (format < ALPHA || format > RGBA || !(provider instanceof Image)) {
            throw new IllegalArgumentException("image format or source");
        }
        // The texels are copied now: later drawing on a mutable Image does not
        // change this immutable Image2D.
        Image image = (Image) provider;
        this.format = format;
        width = image.getWidth();
        height = image.getHeight();
        mutable = false;
        pixels = new int[width * height];
        image.getRGB(pixels, 0, width, 0, 0, width, height);
        if (format == RGB) {
            for (int i = 0; i < pixels.length; i++) {
                pixels[i] |= 0xff000000;
            }
        } else if (format == LUMINANCE || format == LUMINANCE_ALPHA) {
            for (int i = 0; i < pixels.length; i++) {
                int argb = pixels[i];
                int alpha = format == LUMINANCE_ALPHA ? argb >>> 24 : 0xff;
                int gray = ((argb >>> 16 & 255) + (argb >>> 8 & 255) + (argb & 255)) / 3;
                pixels[i] = alpha << 24 | gray * 0x010101;
            }
        } else if (format == ALPHA) {
            for (int i = 0; i < pixels.length; i++) {
                pixels[i] = pixels[i] & 0xff000000 | 0x00ffffff;
            }
        }
    }

    public Image2D(int format, int width, int height, byte[] image) {
        this(format, width, height, texels(format, width, height, image, null), false);
    }

    public Image2D(int format, int width, int height, byte[] image, byte[] palette) {
        this(format, width, height, texels(format, width, height, image, palette), false);
    }

    public Image2D(int format, int width, int height) {
        this(format, width, height, white(format, width, height), true);
    }

    private Image2D(int format, int width, int height, int[] pixels, boolean mutable) {
        this.format = format;
        this.width = width;
        this.height = height;
        this.pixels = pixels;
        this.mutable = mutable;
    }

    public int getFormat() {
        return format;
    }

    public int getWidth() {
        return width;
    }

    public int getHeight() {
        return height;
    }

    public boolean isMutable() {
        return mutable;
    }

    public void set(int x, int y, int w, int h, byte[] values) {
        if (values == null) throw new NullPointerException();
        if (!mutable) throw new IllegalStateException("immutable image");
        int stride = bytesPerPixel(format);
        if (x < 0 || y < 0 || w < 0 || h < 0 || (long) x + w > width || (long) y + h > height ||
                (long) w * h * stride > values.length) {
            throw new IllegalArgumentException("image region");
        }
        // The generated levels describe the previous texels; the next mipmap
        // sample regenerates them from the new base level.
        levels = null;
        for (int row = 0; row < h; row++) {
            for (int column = 0; column < w; column++) {
                pixels[(y + row) * width + x + column] =
                    texel(format, values, (row * w + column) * stride);
            }
        }
    }

    int[] pixels() {
        return pixels;
    }

    // Returns { width, height, offset } for the base level and every smaller
    // level, generating them with a 2x2 box filter on first use. The levels are
    // part of this image, so every Texture2D that references it shares them.
    int[] levels() {
        if (levels == null) generateLevels();
        return levels;
    }

    private void generateLevels() {
        int count = 1;
        int levelWidth = width, levelHeight = height;
        while (levelWidth > 1 || levelHeight > 1) {
            levelWidth = (levelWidth + 1) / 2;
            levelHeight = (levelHeight + 1) / 2;
            count++;
        }
        int[] sizes = new int[count * 3];
        int base = width * height;
        int total = base;
        sizes[0] = width;
        sizes[1] = height;
        sizes[2] = 0;
        levelWidth = width;
        levelHeight = height;
        for (int level = 1; level < count; level++) {
            levelWidth = (levelWidth + 1) / 2;
            levelHeight = (levelHeight + 1) / 2;
            sizes[level * 3] = levelWidth;
            sizes[level * 3 + 1] = levelHeight;
            sizes[level * 3 + 2] = total;
            total += levelWidth * levelHeight;
        }
        if (pixels.length < total) {
            int[] chain = new int[total];
            System.arraycopy(pixels, 0, chain, 0, base);
            pixels = chain;
        }
        int sourceOffset = 0;
        int sourceWidth = width, sourceHeight = height;
        for (int level = 1; level < count; level++) {
            int targetWidth = sizes[level * 3];
            int targetHeight = sizes[level * 3 + 1];
            int targetOffset = sizes[level * 3 + 2];
            for (int y = 0; y < targetHeight; y++) {
                int top = Math.min(sourceHeight - 1, y * 2) * sourceWidth;
                int bottom = Math.min(sourceHeight - 1, y * 2 + 1) * sourceWidth;
                for (int x = 0; x < targetWidth; x++) {
                    int left = Math.min(sourceWidth - 1, x * 2);
                    int right = Math.min(sourceWidth - 1, x * 2 + 1);
                    pixels[targetOffset + y * targetWidth + x] = average(
                        pixels[sourceOffset + top + left], pixels[sourceOffset + top + right],
                        pixels[sourceOffset + bottom + left],
                        pixels[sourceOffset + bottom + right]);
                }
            }
            sourceOffset = targetOffset;
            sourceWidth = targetWidth;
            sourceHeight = targetHeight;
        }
        levels = sizes;
    }

    private static int average(int a, int b, int c, int d) {
        int alpha = ((a >>> 24) + (b >>> 24) + (c >>> 24) + (d >>> 24) + 2) >> 2;
        int red = ((a >>> 16 & 255) + (b >>> 16 & 255) + (c >>> 16 & 255) +
            (d >>> 16 & 255) + 2) >> 2;
        int green = ((a >>> 8 & 255) + (b >>> 8 & 255) + (c >>> 8 & 255) +
            (d >>> 8 & 255) + 2) >> 2;
        int blue = ((a & 255) + (b & 255) + (c & 255) + (d & 255) + 2) >> 2;
        return alpha << 24 | red << 16 | green << 8 | blue;
    }

    private static int bytesPerPixel(int format) {
        switch (format) {
            case ALPHA:
            case LUMINANCE:
                return 1;
            case LUMINANCE_ALPHA:
                return 2;
            case RGB:
                return 3;
            case RGBA:
                return 4;
            default:
                throw new IllegalArgumentException("image format");
        }
    }

    private static int checkedCount(int format, int width, int height) {
        bytesPerPixel(format);
        if (width <= 0 || height <= 0 || (long) width * height > Integer.MAX_VALUE) {
            throw new IllegalArgumentException("image size");
        }
        return width * height;
    }

    private static int[] white(int format, int width, int height) {
        int[] white = new int[checkedCount(format, width, height)];
        for (int i = 0; i < white.length; i++) white[i] = 0xffffffff;
        return white;
    }

    private static int[] texels(int format, int width, int height, byte[] image, byte[] palette) {
        if (image == null) throw new NullPointerException();
        int stride = bytesPerPixel(format);
        checkedCount(format, width, height);
        long count = (long) width * height;
        if (palette == null) {
            if (count * stride > image.length) throw new IllegalArgumentException("image data");
        } else {
            if (count > image.length || palette.length == 0 || palette.length % stride != 0 ||
                    palette.length > 256 * stride) {
                throw new IllegalArgumentException("image data or palette");
            }
        }
        int[] argb = new int[(int) count];
        for (int i = 0; i < argb.length; i++) {
            if (palette == null) {
                argb[i] = texel(format, image, i * stride);
            } else {
                int index = image[i] & 255;
                if (index * stride >= palette.length) {
                    throw new IllegalArgumentException("palette index");
                }
                argb[i] = texel(format, palette, index * stride);
            }
        }
        return argb;
    }

    private static int texel(int format, byte[] data, int offset) {
        int first = data[offset] & 255;
        switch (format) {
            case ALPHA:
                return first << 24 | 0xffffff;
            case LUMINANCE:
                return 0xff000000 | first * 0x010101;
            case LUMINANCE_ALPHA:
                return (data[offset + 1] & 255) << 24 | first * 0x010101;
            case RGB:
                return 0xff000000 | first << 16 | (data[offset + 1] & 255) << 8 |
                    data[offset + 2] & 255;
            default:
                return (data[offset + 3] & 255) << 24 | first << 16 |
                    (data[offset + 1] & 255) << 8 | data[offset + 2] & 255;
        }
    }

    Object3D newCopy() {
        int[] copy = pixels;
        if (mutable) {
            // A copy of a mutable image starts without generated levels.
            copy = new int[width * height];
            System.arraycopy(pixels, 0, copy, 0, copy.length);
        }
        return new Image2D(format, width, height, copy, mutable);
    }
}
