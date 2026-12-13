// SPDX-License-Identifier: GPL-2.0-only
package fplinux.fixtures.canvas;

import com.nokia.mid.ui.DirectUtils;
import java.io.IOException;
import java.util.Hashtable;
import java.util.Random;
import javax.microedition.lcdui.Graphics;
import javax.microedition.lcdui.Image;
import javax.microedition.m3g.AnimationController;
import javax.microedition.m3g.AnimationTrack;
import javax.microedition.m3g.Appearance;
import javax.microedition.m3g.Background;
import javax.microedition.m3g.Camera;
import javax.microedition.m3g.CompositingMode;
import javax.microedition.m3g.Fog;
import javax.microedition.m3g.Graphics3D;
import javax.microedition.m3g.Group;
import javax.microedition.m3g.Image2D;
import javax.microedition.m3g.IndexBuffer;
import javax.microedition.m3g.KeyframeSequence;
import javax.microedition.m3g.Light;
import javax.microedition.m3g.Loader;
import javax.microedition.m3g.Material;
import javax.microedition.m3g.Mesh;
import javax.microedition.m3g.MorphingMesh;
import javax.microedition.m3g.Node;
import javax.microedition.m3g.Object3D;
import javax.microedition.m3g.PolygonMode;
import javax.microedition.m3g.RayIntersection;
import javax.microedition.m3g.SkinnedMesh;
import javax.microedition.m3g.Sprite3D;
import javax.microedition.m3g.Texture2D;
import javax.microedition.m3g.Transform;
import javax.microedition.m3g.TriangleStripArray;
import javax.microedition.m3g.VertexArray;
import javax.microedition.m3g.VertexBuffer;
import javax.microedition.m3g.World;

final class M3gProbe {
    // Distinct sibling nodes may legally compare equal; transform paths use
    // object identity, never equals/hashCode.
    private static final class EqualGroup extends Group {
        public boolean equals(Object other) {
            return other instanceof EqualGroup;
        }

        public int hashCode() {
            return 1;
        }
    }

    private static final class HostileGroup extends Group {
        boolean childRead;

        public Node getChild(int index) {
            childRead = true;
            return super.getChild(index);
        }
    }

    // Records and corrupts any Transform handed to the overridable set method.
    // Accessors must copy the owned matrix directly instead of dispatching here.
    private static final class HostileTransform extends Transform {
        Transform retained;

        public void set(Transform other) {
            retained = other;
            if (other != null) other.setIdentity();
            super.set(other);
        }
    }
    // M3G 1.0 header and a zlib section with controller 42, plus an outer prefix and suffix.
    private static final byte[] CONTROLLER = {
        102, 112, -85, 74, 83, 82, 49, 56, 52, -69, 13, 10,
        26, 10, 0, 30, 0, 0, 0, 17, 0, 0, 0, 0,
        12, 0, 0, 0, 1, 0, 0, 82, 0, 0, 0, 82,
        0, 0, 0, 0, -31, 0, -75, 9, 1, 40, 0, 0,
        0, 41, 0, 0, 0, 120, -100, 99, 84, 97, 96, 96,
        -48, 98, 64, 6, 13, -10, 16, 12, 3, 19, 28, -72,
        24, 24, 24, 0, 45, -4, 2, -88, -37, 8, -116, -115,
        101, 110, 100,
    };

    // A 2x2 RGB Image2D with red and green palette entries and indices 1, 0, 0, 1.
    private static final byte[] PALETTE_IMAGE = {
        -85, 74, 83, 82, 49, 56, 52, -69, 13, 10, 26, 10,
        0, 30, 0, 0, 0, 17, 0, 0, 0, 0, 12, 0, 0, 0,
        1, 0, 0, 100, 0, 0, 0, 100, 0, 0, 0, 0, 5, 1, -79, 10,
        0, 58, 0, 0, 0, 45, 0, 0, 0, 10, 40, 0, 0, 0,
        7, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 99, 0,
        2, 0, 0, 0, 2, 0, 0, 0, 6, 0, 0, 0, -1, 0, 0, 0, -1, 0,
        4, 0, 0, 0, 1, 0, 0, 1, 18, 3, 60, 66,
    };

    private M3gProbe() {}

    static String check() throws IOException {
        Object3D[] objects = Loader.load(CONTROLLER, 2);
        boolean compressed = objects.length == 1 && objects[0].getUserID() == 42 &&
            ((AnimationController) objects[0]).getPosition(15) == 9.5f;
        AnimationController control = new AnimationController();
        KeyframeSequence times = new KeyframeSequence(2, 3, KeyframeSequence.LINEAR);
        times.setKeyframe(0, 0, new float[] { 0, 0, 0 });
        times.setKeyframe(1, 100, new float[] { 100, 0, 0 });
        times.setDuration(100);
        AnimationTrack track = new AnimationTrack(times, AnimationTrack.TRANSLATION);
        track.setController(control);
        Group group = new Group();
        group.addAnimationTrack(track);
        group.animate(25);
        boolean animated = x(group) == 25;
        control.setActiveInterval(30, 50);
        group.animate(37);
        group.animate(50);
        animated &= x(group) == 37;

        Image target = DirectUtils.createImage(10, 10, 0);
        Graphics graphics = target.getGraphics();
        graphics.translate(1, 1);
        graphics.setClip(1, 2, 4, 4);
        Graphics3D renderer = Graphics3D.getInstance();
        Appearance translucent = new Appearance();
        CompositingMode blend = new CompositingMode();
        blend.setBlending(CompositingMode.ALPHA);
        translucent.setCompositingMode(blend);
        renderer.bindTarget(graphics);
        try {
            renderer.clear(null);
            renderer.setCamera(new Camera(), null);
            renderer.render(quad(0x80ff0000, translucent), null);
        } finally {
            renderer.releaseTarget();
        }
        int[] pixels = new int[100];
        target.getRGB(pixels, 0, 10, 0, 0, 10, 10);
        boolean seamAndClip = true;
        for (int y = 0; y < 10; y++) {
            for (int x = 0; x < 10; x++) {
                boolean inside = x >= 2 && x < 6 && y >= 3 && y < 7;
                int pixel = pixels[y * 10 + x];
                seamAndClip &= inside ? (pixel & 0xfff00000) == 0x40800000 : pixel == 0;
            }
        }
        boolean depth = depthAndHints(renderer, graphics, target, pixels);
        boolean depthRange = depthRange(renderer, graphics, target, pixels);
        boolean lightingAndFog = lightingAndFog(renderer, graphics, target, pixels) &&
            directionalLighting(renderer);
        boolean alphaAndHud = alphaAndHud(renderer, pixels);
        return "m3g compressed=" + compressed + " animation=" + animated +
            " clipAndSeams=" + seamAndClip + " depth=" + depth + " depthRange=" + depthRange +
            " depthClears=" + depthClears(renderer) + " targetReads=" + targetReads(renderer) +
            " lightingAndFog=" + lightingAndFog +
            " implicitIndices=" + implicitIndices(renderer, pixels) +
            " submeshRanges=" + submeshRanges(renderer, false) +
            " sparseSubmeshes=" + submeshRanges(renderer, true) +
            " transformVectors=" + transformVectors() + " transformMath=" + transformMath() +
            " alphaAndHud=" + alphaAndHud + " skinning=" + skinning(renderer, pixels) +
            " skinningTopN=" + skinningTopN() +
            " skinningParentage=" + skinningParentage() +
            " threading=" + threading() +
            " sprite=" + sprite(renderer, pixels) + " morphing=" + morphing(renderer, pixels) +
            " morphAttributes=" + morphAttributes(renderer, pixels) +
            " morphRejection=" + morphRejection(renderer) +
            " poseAndTexture=" + poseAndTexture() + " textureFilters=" + textureFilters() +
            " polygonMode=" + polygonModeDefaults() +
            " m3gDiscovery=" + discovery(renderer, pixels) +
            " mipmapLevels=" + mipmapLevels(renderer, pixels) +
            " trilinear=" + trilinear(renderer, pixels) +
            " trilinearLiteral=" + trilinearLiteral(renderer, pixels) +
            " rectangularLod=" + rectangularLod(renderer, pixels) +
            " unit1Perspective=" + unit1Perspective(renderer, pixels) +
            " projectiveTexture=" + projectiveTexture(renderer, pixels) +
            " providerFormats=" + providerFormats(renderer, pixels) +
            " twoTextureUnits=" + twoTextureUnits(renderer, pixels) +
            " secondTextureCoordinates=" + secondTextureCoordinates(renderer, pixels) +
            " textureFormats=" + textureFormats(renderer, pixels) +
            " clippedTextureUnits=" + clippedTextureUnits(renderer, pixels) +
            " picking=" + picking() + " lightColor=" + lightColor(renderer, pixels) +
            " alphaFactor=" + alphaFactorZero(renderer, pixels) +
            " depthOffset=" + depthOffset(renderer, graphics, target, pixels) +
            " imageData=" + imageData(renderer, pixels) +
            " paletteLoader=" + paletteLoader(renderer, pixels) +
            " mutableImage=" + mutableImage(renderer, pixels) +
            " vertexColors=" + vertexColors(renderer, pixels) +
            " pickRay=" + pickRay() + " pickCamera=" + pickCamera() +
            " pickDeformed=" + pickDeformed() + " pickDeformedNormals=" + pickDeformedNormals() +
            " pickFacing=" + pickFacing() +
            " stateAccessors=" + stateAccessors(renderer) +
            " nodeAccessors=" + nodeAccessors() + " vertexAccessors=" + vertexAccessors() +
            " wideRows=" + wideRows(renderer) +
            " graphicsState=" + graphicsStateAccessors(renderer, graphics, target, pixels) +
            " renderTargets=" + renderTargets(renderer, pixels) +
            " backgroundFormats=" + backgroundContracts(renderer) +
            " textureSizes=" + textureSizes() +
            " alphaConversion=" + alphaConversion(renderer, pixels) +
            " positionalLighting=" + positionalLighting(renderer, pixels) +
            " geometryContracts=" + geometryContracts(renderer, pixels) +
            " spritePicking=" + spritePicking();
    }

    // The four texels of a 2x2 RGB image, row by row.
    private static byte[] texels(int c0, int c1, int c2, int c3) {
        return new byte[] {
            (byte) (c0 >> 16), (byte) (c0 >> 8), (byte) c0,
            (byte) (c1 >> 16), (byte) (c1 >> 8), (byte) c1,
            (byte) (c2 >> 16), (byte) (c2 >> 8), (byte) c2,
            (byte) (c3 >> 16), (byte) (c3 >> 8), (byte) c3,
        };
    }

    private static Image2D pattern(int c0, int c1, int c2, int c3) {
        return new Image2D(Image2D.RGB, 2, 2, texels(c0, c1, c2, c3));
    }

    // A 2x1 RGB image: the left texel and the right texel.
    private static Image2D pair(int left, int right) {
        return new Image2D(Image2D.RGB, 2, 1, new byte[] {
            (byte) (left >> 16), (byte) (left >> 8), (byte) left,
            (byte) (right >> 16), (byte) (right >> 8), (byte) right,
        });
    }

    private static Image2D solid(int argb) {
        return new Image2D(Image2D.RGBA, 1, 1, new byte[] {
            (byte) (argb >> 16), (byte) (argb >> 8), (byte) argb,
            (byte) (argb >>> 24),
        });
    }

    private static Image2D alphaSolid(int alpha) {
        return new Image2D(Image2D.ALPHA, 1, 1, new byte[] { (byte) alpha });
    }

    // A quad whose texture unit 1 samples with a 64x larger texture
    // transformation, so its level of detail is several mipmap levels down.
    private static Mesh levelQuad(Image2D image, float scale) {
        Appearance look = new Appearance();
        Texture2D texture = new Texture2D(image);
        texture.setBlending(Texture2D.FUNC_REPLACE);
        texture.setScale(scale, scale, 1);
        look.setTexture(0, texture);
        return cornerQuad(look);
    }

    // A quad showing the corners of the texture, first row at the top, with the
    // given appearance.
    private static Mesh cornerQuad(Appearance look) {
        Mesh mesh = quad(0xffffffff, look);
        VertexArray coordinates = new VertexArray(4, 2, 1);
        coordinates.set(0, 4, new byte[] { 0, 0, 0, 1, 1, 0, 1, 1 });
        mesh.getVertexBuffer().setTexCoords(0, coordinates, 1, null);
        return mesh;
    }

    // A 4x1 RGB image.
    private static Image2D row(int c0, int c1, int c2, int c3) {
        return new Image2D(Image2D.RGB, 4, 1, new byte[] {
            (byte) (c0 >> 16), (byte) (c0 >> 8), (byte) c0,
            (byte) (c1 >> 16), (byte) (c1 >> 8), (byte) c1,
            (byte) (c2 >> 16), (byte) (c2 >> 8), (byte) c2,
            (byte) (c3 >> 16), (byte) (c3 >> 8), (byte) c3,
        });
    }

    // Defines both texture coordinate arrays for the four quad corners.
    private static void fillCoordinates(Mesh mesh) {
        VertexArray zero = new VertexArray(4, 2, 1);
        zero.set(0, 4, new byte[] { 0, 0, 0, 0, 0, 0, 0, 0 });
        mesh.getVertexBuffer().setTexCoords(0, zero, 1, null);
        mesh.getVertexBuffer().setTexCoords(1, zero, 1, null);
    }

    private static void renderCamera(Graphics3D renderer, Image target, Mesh mesh,
                                     Camera camera, int[] pixels) {
        renderer.bindTarget(target.getGraphics());
        try {
            renderer.clear(null);
            renderer.setCamera(camera, null);
            renderer.render(mesh, null);
        } finally {
            renderer.releaseTarget();
        }
        target.getRGB(pixels, 0, 10, 0, 0, 10, 10);
    }

    // The package property, the advertised limits and a minified sample of a
    // two-unit appearance; the property is not checked apart from the renderer.
    private static boolean discovery(Graphics3D renderer, int[] pixels) {
        Hashtable properties = Graphics3D.getProperties();
        boolean version = "1.1".equals(System.getProperty("microedition.m3g.version"));
        boolean limits = Boolean.TRUE.equals(properties.get("supportMipmapping")) &&
            ((Integer) properties.get("numTextureUnits")).intValue() == 2 &&
            ((Integer) properties.get("maxTransformsPerVertex")).intValue() == 4;
        Appearance look = new Appearance();
        Texture2D texture = new Texture2D(pattern(0xff000000, 0xff402010,
            0xff804020, 0xffc06030));
        texture.setBlending(Texture2D.FUNC_REPLACE);
        texture.setFiltering(Texture2D.FILTER_NEAREST, Texture2D.FILTER_NEAREST);
        texture.setScale(64, 64, 1);
        look.setTexture(0, texture);
        Texture2D second = new Texture2D(solid(0xffffffff));
        second.setBlending(Texture2D.FUNC_MODULATE);
        look.setTexture(1, second);
        Image target = DirectUtils.createImage(10, 10, 0);
        Mesh mesh = cornerQuad(look);
        VertexArray secondCoordinates = new VertexArray(4, 2, 1);
        secondCoordinates.set(0, 4, new byte[] { 0, 0, 0, 0, 0, 0, 0, 0 });
        mesh.getVertexBuffer().setTexCoords(1, secondCoordinates, 1, null);
        renderMesh(renderer, target, mesh, pixels);
        return version && limits && pixels[45] == rgb565(0xff603018);
    }

    // The base pattern has four distinct texels; level 1 is their exact 2x2 box
    // average. Point sampling of the nearest level must show only that average,
    // the base level only the four texels.
    private static boolean mipmapLevels(Graphics3D renderer, int[] pixels) {
        int c0 = 0xff000000, c1 = 0xff402010, c2 = 0xff804020, c3 = 0xffc06030;
        Image target = DirectUtils.createImage(10, 10, 0);
        Mesh mesh = levelQuad(pattern(c0, c1, c2, c3), 64);
        Texture2D texture = mesh.getAppearance(0).getTexture(0);

        texture.setFiltering(Texture2D.FILTER_BASE_LEVEL, Texture2D.FILTER_NEAREST);
        renderMesh(renderer, target, mesh, pixels);
        boolean base = true, varied = false;
        int first = pixels[0];
        for (int i = 0; i < pixels.length; i++) {
            int pixel = pixels[i];
            base &= pixel == rgb565(c0) || pixel == rgb565(c1) ||
                pixel == rgb565(c2) || pixel == rgb565(c3);
            varied |= pixel != first;
        }

        texture.setFiltering(Texture2D.FILTER_NEAREST, Texture2D.FILTER_NEAREST);
        renderMesh(renderer, target, mesh, pixels);
        boolean nearest = true;
        for (int i = 0; i < pixels.length; i++) {
            nearest &= pixels[i] == rgb565(0xff603018);
        }

        // A mutable image regenerates its levels after every set. The second
        // pattern averages to 0xff1e0a14.
        Image2D mutable = new Image2D(Image2D.RGB, 2, 2);
        mutable.set(0, 0, 2, 2, texels(c0, c1, c2, c3));
        Mesh mutableMesh = levelQuad(mutable, 64);
        mutableMesh.getAppearance(0).getTexture(0).setFiltering(
            Texture2D.FILTER_NEAREST, Texture2D.FILTER_NEAREST);
        renderMesh(renderer, target, mutableMesh, pixels);
        boolean before = pixels[45] == rgb565(0xff603018);
        mutable.set(0, 0, 2, 2, texels(0xff000408, 0xff140810,
            0xff280c18, 0xff3c1020));
        renderMesh(renderer, target, mutableMesh, pixels);
        boolean after = pixels[45] == rgb565(0xff1e0a14);
        return base && varied && nearest && before && after;
    }

    // Between levels 0 and 1 the linear level filter must blend the base
    // sample with the level average; the nearest level filter returns only
    // the average above. A factor of 8 puts the level of detail near 0.68.
    private static boolean trilinear(Graphics3D renderer, int[] pixels) {
        int c0 = 0xff000000, c1 = 0xff402010, c2 = 0xff804020, c3 = 0xffc06030;
        Image target = DirectUtils.createImage(10, 10, 0);
        Mesh mesh = levelQuad(pattern(c0, c1, c2, c3), 8);
        mesh.getAppearance(0).getTexture(0).setFiltering(
            Texture2D.FILTER_LINEAR, Texture2D.FILTER_LINEAR);
        renderMesh(renderer, target, mesh, pixels);
        int average = rgb565(0xff603018);
        int minRed = 255, maxRed = 0, minGreen = 255, maxGreen = 0;
        int minBlue = 255, maxBlue = 0;
        int[] colors = { c0, c1, c2, c3 };
        for (int i = 0; i < colors.length; i++) {
            int color = rgb565(colors[i]);
            minRed = Math.min(minRed, color >> 16 & 255);
            maxRed = Math.max(maxRed, color >> 16 & 255);
            minGreen = Math.min(minGreen, color >> 8 & 255);
            maxGreen = Math.max(maxGreen, color >> 8 & 255);
            minBlue = Math.min(minBlue, color & 255);
            maxBlue = Math.max(maxBlue, color & 255);
        }
        minRed = Math.min(minRed, average >> 16 & 255);
        maxRed = Math.max(maxRed, average >> 16 & 255);
        minGreen = Math.min(minGreen, average >> 8 & 255);
        maxGreen = Math.max(maxGreen, average >> 8 & 255);
        minBlue = Math.min(minBlue, average & 255);
        maxBlue = Math.max(maxBlue, average & 255);
        boolean between = true, differs = false;
        for (int i = 0; i < pixels.length; i++) {
            int pixel = pixels[i];
            int red = pixel >> 16 & 255, green = pixel >> 8 & 255, blue = pixel & 255;
            between &= red >= minRed && red <= maxRed && green >= minGreen &&
                green <= maxGreen && blue >= minBlue && blue <= maxBlue;
            differs |= pixel != average;
        }
        return between && differs;
    }

    // A texture scale of 5*sqrt(2) puts the level of detail at 0.5 for the
    // 10 pixel quad: the linear level filter must mix the base texel and the
    // level average in equal parts. At pixel 0 the base texel is c0. The
    // nearest level filter uses a separate scale with level of detail 0.75,
    // away from the level boundary.
    private static boolean trilinearLiteral(Graphics3D renderer, int[] pixels) {
        int c0 = 0xff000000, c1 = 0xff402010, c2 = 0xff804020, c3 = 0xffc06030;
        int average = 0xff603018;
        Image target = DirectUtils.createImage(10, 10, 0);
        Mesh mesh = levelQuad(pattern(c0, c1, c2, c3), (float) (5 * Math.sqrt(2)));
        Texture2D texture = mesh.getAppearance(0).getTexture(0);

        texture.setFiltering(Texture2D.FILTER_LINEAR, Texture2D.FILTER_NEAREST);
        renderMesh(renderer, target, mesh, pixels);
        int blend = pixels[0];
        // Half of the base texel (0, 0, 0) and the exact level 1 average
        // (96, 48, 24) is (48, 24, 12). The target keeps RGB565, which widens
        // it to (49, 24, 8): 0xff311808. The 8-bit blend weight is 127 or
        // 128, both of which round to the same channels.
        boolean mixed = blend == 0xff311808 && blend != rgb565(c0) &&
            blend != rgb565(average);

        texture.setFiltering(Texture2D.FILTER_BASE_LEVEL, Texture2D.FILTER_NEAREST);
        renderMesh(renderer, target, mesh, pixels);
        boolean base = pixels[0] == rgb565(c0);

        // LINEAR within both levels at the same level of detail: the base
        // bilinear sample is (40,20,10), half of it and the level 1 average
        // (96,48,24) is (68,34,17), widened by RGB565 to 0xff422010.
        texture.setFiltering(Texture2D.FILTER_LINEAR, Texture2D.FILTER_LINEAR);
        renderMesh(renderer, target, mesh, pixels);
        boolean bilinear = pixels[0] == 0xff422010;

        Mesh nearestMesh = levelQuad(pattern(c0, c1, c2, c3), 8.408964f);
        nearestMesh.getAppearance(0).getTexture(0).setFiltering(
            Texture2D.FILTER_NEAREST, Texture2D.FILTER_NEAREST);
        renderMesh(renderer, target, nearestMesh, pixels);
        boolean nearest = pixels[0] == rgb565(average);
        boolean literal = mixed && base && bilinear && nearest;
        if (!literal) {
            System.out.println("PM-CANVAS m3g literal blend=0x" +
                Integer.toHexString(blend) + " base=" + base + " nearest=" + nearest +
                " nearestPixel=0x" + Integer.toHexString(pixels[0]));
        }
        return literal;
    }

    // The texture table keeps the incoming alpha when the texture format has
    // no alpha channel: REPLACE of RGB or LUMINANCE keeps Af, while RGBA,
    // LUMINANCE_ALPHA and ALPHA take At. The non-opaque unit 0 color makes a
    // replaced Af visible in the target.
    private static boolean textureFormats(Graphics3D renderer, int[] pixels) {
        Appearance look = new Appearance();
        Texture2D first = new Texture2D(solid(0x40ff0000));
        Texture2D second = new Texture2D(rgbSolid(0x0000ff));
        first.setBlending(Texture2D.FUNC_REPLACE);
        look.setTexture(0, first);
        look.setTexture(1, second);
        Mesh mesh = quad(0xffffffff, look);
        fillCoordinates(mesh);
        Image target = DirectUtils.createImage(10, 10, 0);
        int[] result = new int[100];

        second.setBlending(Texture2D.FUNC_REPLACE);
        renderMesh(renderer, target, mesh, result);
        boolean rgbReplace = expect(result, 0x400000ff, "rgbReplace");
        second.setImage(luminanceSolid(0x80));
        renderMesh(renderer, target, mesh, result);
        // 0x80 in RGB565 widens to R/B 0x84 and G 0x82.
        boolean luminanceReplace = expect(result, 0x40848284, "luminanceReplace");
        second.setImage(luminanceAlphaSolid(0xc8, 0x80));
        renderMesh(renderer, target, mesh, result);
        // 0xc8 widens to R/B 0xce and G 0xcb.
        boolean luminanceAlphaReplace = expect(result, 0x80cecbce, "luminanceAlphaReplace");
        second.setImage(alphaSolid(0x80));
        renderMesh(renderer, target, mesh, result);
        boolean alphaReplace = expect(result, 0x80ff0000, "alphaReplace");

        second.setImage(rgbSolid(0x808080));
        second.setBlending(Texture2D.FUNC_MODULATE);
        renderMesh(renderer, target, mesh, result);
        // Red 255 * 0x80 / 255 = 0x80, widened to RGB565 red 0x84.
        boolean rgbModulate = expect(result, 0x40840000, "rgbModulate");
        second.setImage(rgbSolid(0x0000ff));
        second.setBlending(Texture2D.FUNC_ADD);
        renderMesh(renderer, target, mesh, result);
        boolean rgbAdd = expect(result, 0x40ff00ff, "rgbAdd");
        second.setImage(solid(0x800000ff));
        renderMesh(renderer, target, mesh, result);
        boolean rgbaAdd = expect(result, 0x20ff00ff, "rgbaAdd");

        // Independent channels and a non-opaque incoming alpha: only alpha
        // comes from unit 0, all color channels from the RGB texture.
        first.setImage(solid(0x40a05010));
        second.setImage(rgbSolid(0x203040));
        second.setBlending(Texture2D.FUNC_REPLACE);
        renderMesh(renderer, target, mesh, result);
        // (0x20, 0x30, 0x40) widens to (0x21, 0x30, 0x42); alpha comes from
        // unit 0.
        boolean channels = expect(result, 0x40213042, "channels");
        first.setImage(solid(0x40ff0000));

        // Unit 1 without unit 0 keeps the alpha of the vertex color.
        look.setTexture(0, null);
        second.setImage(rgbSolid(0xffffff));
        second.setBlending(Texture2D.FUNC_MODULATE);
        Mesh vertexMesh = quad(0x8000ff00, look);
        fillCoordinates(vertexMesh);
        renderMesh(renderer, target, vertexMesh, result);
        boolean vertexAlpha = expect(result, 0x8000ff00, "vertexAlpha");
        return rgbReplace && luminanceReplace && luminanceAlphaReplace && alphaReplace &&
            rgbModulate && rgbAdd && rgbaAdd && channels && vertexAlpha;
    }

    private static boolean expect(int[] pixels, int value, String name) {
        if (pixels[45] == value) {
            return true;
        }
        System.out.println("PM-CANVAS m3g format " + name + "=0x" +
            Integer.toHexString(pixels[45]) + " expected=0x" +
            Integer.toHexString(value));
        return false;
    }

    private static Image2D rgbSolid(int rgb) {
        return new Image2D(Image2D.RGB, 1, 1, new byte[] {
            (byte) (rgb >> 16), (byte) (rgb >> 8), (byte) rgb,
        });
    }

    private static Image2D luminanceSolid(int level) {
        return new Image2D(Image2D.LUMINANCE, 1, 1, new byte[] { (byte) level });
    }

    private static Image2D luminanceAlphaSolid(int level, int alpha) {
        return new Image2D(Image2D.LUMINANCE_ALPHA, 1, 1,
                           new byte[] { (byte) level, (byte) alpha });
    }

    // The two screen axes scale S/dU by the texture width and T/dV by the
    // height. A 1x16 or 16x1 black/white strip under a 64x coordinate scale
    // must reach the 1x1 gray level; the wrong per-axis scaling stops at a
    // smaller level that still contains black and white.
    private static boolean rectangularLod(Graphics3D renderer, int[] pixels) {
        Image target = DirectUtils.createImage(10, 10, 0);

        byte[] vertical = new byte[16 * 3];
        for (int y = 8; y < 16; y++) {
            vertical[y * 3] = vertical[y * 3 + 1] = vertical[y * 3 + 2] = -1;
        }
        Mesh tall = quad(0xffffffff, textureAppearance(
            new Image2D(Image2D.RGB, 1, 16, vertical), 1, 64));
        VertexArray tallCoordinates = new VertexArray(4, 2, 1);
        tallCoordinates.set(0, 4, new byte[] { 0, 0, 0, 0, 0, 1, 0, 1 });
        tall.getVertexBuffer().setTexCoords(0, tallCoordinates, 1,
                                           new float[] { .5f, 0 });
        renderMesh(renderer, target, tall, pixels);
        boolean tallGray = allPixels(pixels, 0xff848284);

        byte[] horizontal = new byte[16 * 3];
        for (int x = 8; x < 16; x++) {
            horizontal[x * 3] = horizontal[x * 3 + 1] = horizontal[x * 3 + 2] = -1;
        }
        Mesh wide = quad(0xffffffff, textureAppearance(
            new Image2D(Image2D.RGB, 16, 1, horizontal), 64, 1));
        VertexArray wideCoordinates = new VertexArray(4, 2, 1);
        wideCoordinates.set(0, 4, new byte[] { 0, 0, 1, 0, 0, 0, 1, 0 });
        wide.getVertexBuffer().setTexCoords(0, wideCoordinates, 1,
                                            new float[] { 0, .5f });
        renderMesh(renderer, target, wide, pixels);
        boolean wideGray = allPixels(pixels, 0xff848284);
        return tallGray && wideGray;
    }

    private static Appearance textureAppearance(Image2D image, float scaleS,
                                                float scaleT) {
        Appearance look = new Appearance();
        Texture2D texture = new Texture2D(image);
        texture.setBlending(Texture2D.FUNC_REPLACE);
        texture.setFiltering(Texture2D.FILTER_NEAREST, Texture2D.FILTER_NEAREST);
        texture.setScale(scaleS, scaleT, 1);
        look.setTexture(0, texture);
        return look;
    }

    private static boolean allPixels(int[] pixels, int value) {
        for (int i = 0; i < pixels.length; i++) {
            if (pixels[i] != value) {
                return false;
            }
        }
        return true;
    }

    // Unit 1 alone must still use the polygon's perspective correction. The
    // interior pixel has barycentric weights 1/2, 5/16, 3/16 on vertices with
    // W 4, 2, 2 and S 1, 0, 0: affine S = 1/2, perspective S = 1/3. A 2x1
    // REPLACE texture therefore shows blue for affine and red for perspective.
    private static boolean unit1Perspective(Graphics3D renderer, int[] pixels) {
        VertexArray positions = new VertexArray(3, 3, 2);
        positions.set(0, 3, new short[] {
            -40, 40, 30, 12, 20, 10, -20, -12, 10,
        });
        VertexBuffer buffer = new VertexBuffer();
        buffer.setPositions(positions, .1f, null);
        buffer.setDefaultColor(0xffffffff);
        VertexArray coordinates = new VertexArray(3, 2, 1);
        coordinates.set(0, 3, new byte[] { 1, 0, 0, 0, 0, 0 });
        buffer.setTexCoords(1, coordinates, 1, new float[] { 0, .5f });
        Appearance look = new Appearance();
        Texture2D texture = new Texture2D(pair(0xffff0000, 0xff0000ff));
        texture.setBlending(Texture2D.FUNC_REPLACE);
        look.setTexture(1, texture);
        PolygonMode polygon = new PolygonMode();
        polygon.setCulling(PolygonMode.CULL_NONE);
        polygon.setPerspectiveCorrectionEnable(true);
        look.setPolygonMode(polygon);
        Mesh mesh = new Mesh(buffer,
            new TriangleStripArray(new int[] { 0, 1, 2 }, new int[] { 3 }), look);
        Image target = DirectUtils.createImage(10, 10, 0);
        Camera camera = new Camera();
        Transform projection = new Transform();
        projection.set(new float[] {
            1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1,
        });
        camera.setGeneric(projection);
        renderCamera(renderer, target, mesh, camera, pixels);
        boolean perspective = pixels[12] == 0xffff0000;

        polygon.setPerspectiveCorrectionEnable(false);
        renderCamera(renderer, target, mesh, camera, pixels);
        boolean affine = pixels[12] == 0xff0000ff;

        // A fully replacing unit 0 does not change the unit 1 result or hide
        // its perspective correction. Unit 0 is enabled now, so it also needs
        // finite coordinates; its 1x1 image samples the same texel anywhere.
        VertexArray firstCoordinates = new VertexArray(3, 2, 1);
        firstCoordinates.set(0, 3, new byte[] { 0, 0, 0, 0, 0, 0 });
        buffer.setTexCoords(0, firstCoordinates, 1, null);
        Texture2D first = new Texture2D(solid(0xff00ff00));
        first.setBlending(Texture2D.FUNC_REPLACE);
        look.setTexture(0, first);
        polygon.setPerspectiveCorrectionEnable(true);
        renderCamera(renderer, target, mesh, camera, pixels);
        boolean both = pixels[12] == 0xffff0000;
        return perspective && affine && both;
    }

    // A texture matrix with Q = 1 + S. At pixel x=4 the interpolated S is .45;
    // the correct projected coordinate is .45/1.45 = .310, the fourth texel
    // boundary, so the 4x1 REPLACE texture shows its second texel. Keeping the
    // per-vertex divided value would give .225 and the first texel.
    private static boolean projectiveTexture(Graphics3D renderer, int[] pixels) {
        Image target = DirectUtils.createImage(10, 10, 0);
        Image2D image = row(0xffff0000, 0xff00ff00, 0xff0000ff, 0xffffffff);
        Appearance look = new Appearance();
        Texture2D texture = new Texture2D(image);
        texture.setBlending(Texture2D.FUNC_REPLACE);
        Transform projective = new Transform();
        projective.set(new float[] {
            1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 1, 0, 0, 1,
        });
        texture.setTransform(projective);
        texture.setWrapping(Texture2D.WRAP_CLAMP, Texture2D.WRAP_CLAMP);
        PolygonMode polygon = new PolygonMode();
        polygon.setPerspectiveCorrectionEnable(true);
        look.setPolygonMode(polygon);
        look.setTexture(1, texture);
        Mesh mesh = quad(0xffffffff, look);
        VertexArray coordinates = new VertexArray(4, 2, 1);
        coordinates.set(0, 4, new byte[] { 0, 0, 0, 0, 1, 0, 1, 0 });
        mesh.getVertexBuffer().setTexCoords(1, coordinates, 1,
                                            new float[] { 0, .5f });
        renderMesh(renderer, target, mesh, pixels);
        boolean projected = pixels[4 * 10 + 4] == 0xff00ff00;

        // The homogeneous pair also survives clipping at the near plane.
        VertexArray clipped = new VertexArray(4, 3, 2);
        clipped.set(0, 4, new short[] {
            -1, 1, -2, -1, -1, 0, 1, 1, -2, 1, -1, 0,
        });
        mesh.getVertexBuffer().setPositions(clipped, 1, null);
        renderMesh(renderer, target, mesh, pixels);
        // Pixel (6,5): S = .65, Q = 1.65, projected S = .394 (second texel,
        // green). Keeping Q = 1 on the new clipped vertices would select the
        // third (blue) texel; an unprojected Q would not be 1 either.
        boolean clippedProjected = pixels[5 * 10 + 6] == 0xff00ff00;
        return projected && clippedProjected;
    }

    // Provider images for luminance formats must use all RGB components and
    // keep alpha. A 2x2 red/red/red/white provider turns each texel gray
    // (85,85,85,255); its 1x1 level is 128. A LUMINANCE_ALPHA provider with
    // red and alpha 128 gives gray 85 and alpha 128.
    private static boolean providerFormats(Graphics3D renderer, int[] pixels) {
        Image provider = DirectUtils.createImage(2, 2, 0);
        Graphics graphics = provider.getGraphics();
        graphics.setColor(0xff0000);
        graphics.fillRect(0, 0, 2, 2);
        graphics.setColor(0xffffff);
        graphics.fillRect(1, 1, 1, 1);
        Image2D luminance = new Image2D(Image2D.LUMINANCE, provider);
        Image target = DirectUtils.createImage(10, 10, 0);
        Mesh mesh = levelQuad(luminance, 64);
        mesh.getAppearance(0).getTexture(0).setFiltering(
            Texture2D.FILTER_NEAREST, Texture2D.FILTER_NEAREST);
        renderMesh(renderer, target, mesh, pixels);
        boolean luminanceLevel = pixels[45] == 0xff848284;

        Image alphaSource = Image.createRGBImage(new int[] { 0x80ff0000 }, 1, 1, true);
        Image2D luminanceAlpha = new Image2D(Image2D.LUMINANCE_ALPHA, alphaSource);
        Appearance look = new Appearance();
        Texture2D texture = new Texture2D(luminanceAlpha);
        texture.setBlending(Texture2D.FUNC_REPLACE);
        look.setTexture(1, texture);
        Mesh second = quad(0xffffffff, look);
        fillCoordinates(second);
        renderMesh(renderer, target, second, pixels);
        boolean alphaGray = pixels[45] == 0x80525552;

        // Nokia's mutable ARGB image is an existing extension, not the JSR
        // source used for the oracle above; the same conversion must hold.
        Image2D nokiaAlphaImage = new Image2D(Image2D.LUMINANCE_ALPHA,
                                              DirectUtils.createImage(1, 1, 0x80ff0000));
        Texture2D nokiaTexture = new Texture2D(nokiaAlphaImage);
        nokiaTexture.setBlending(Texture2D.FUNC_REPLACE);
        look.setTexture(1, nokiaTexture);
        renderMesh(renderer, target, second, pixels);
        boolean nokiaAlpha = pixels[45] == 0x80525552;
        return luminanceLevel && alphaGray && nokiaAlpha;
    }

    // Ordered unit 0 then unit 1: MODULATE, ADD and REPLACE per the texture
    // blending table, alpha composition, a second unit without a first, and a
    // unit that is cleared again between draws.
    private static boolean twoTextureUnits(Graphics3D renderer, int[] pixels) {
        Appearance look = new Appearance();
        Texture2D first = new Texture2D(solid(0xff804020));
        Texture2D second = new Texture2D(solid(0xff204060));
        first.setBlending(Texture2D.FUNC_REPLACE);
        look.setTexture(0, first);
        look.setTexture(1, second);
        Mesh mesh = quad(0xffffffff, look);
        fillCoordinates(mesh);
        Image target = DirectUtils.createImage(10, 10, 0);
        int[] result = new int[100];

        second.setBlending(Texture2D.FUNC_MODULATE);
        renderMesh(renderer, target, mesh, result);
        boolean modulate = result[45] == rgb565(0xff10100c);
        second.setBlending(Texture2D.FUNC_ADD);
        renderMesh(renderer, target, mesh, result);
        boolean add = result[45] == rgb565(0xffa08080);
        second.setBlending(Texture2D.FUNC_REPLACE);
        renderMesh(renderer, target, mesh, result);
        boolean replace = result[45] == rgb565(0xff204060);

        first.setImage(solid(0xffff0000));
        second.setImage(alphaSolid(0x80));
        second.setBlending(Texture2D.FUNC_MODULATE);
        renderMesh(renderer, target, mesh, result);
        boolean alpha = result[45] == 0x80ff0000;

        look.setTexture(0, null);
        second.setImage(solid(0xff0000ff));
        renderMesh(renderer, target, mesh, result);
        boolean onlySecond = result[45] == rgb565(0xff0000ff);

        look.setTexture(0, first);
        first.setImage(solid(0xff00ff00));
        second.setImage(solid(0xff0000ff));
        second.setBlending(Texture2D.FUNC_REPLACE);
        renderMesh(renderer, target, mesh, result);
        boolean two = result[45] == rgb565(0xff0000ff);
        look.setTexture(1, null);
        renderMesh(renderer, target, mesh, result);
        boolean cleared = result[45] == rgb565(0xff00ff00);
        return modulate && add && replace && alpha && onlySecond && two && cleared;
    }

    // Unit 1 has its own coordinate array and transform: changing only that
    // pair changes which texel replaces the unit 0 color, and its wrapping is
    // independent of unit 0.
    private static boolean secondTextureCoordinates(Graphics3D renderer, int[] pixels) {
        int c0 = 0xff102030, c1 = 0xff405060, c2 = 0xff708090, c3 = 0xffa0b0c0;
        Appearance look = new Appearance();
        Texture2D first = new Texture2D(solid(0xffff0000));
        Texture2D second = new Texture2D(pattern(c0, c1, c2, c3));
        first.setBlending(Texture2D.FUNC_REPLACE);
        second.setBlending(Texture2D.FUNC_REPLACE);
        look.setTexture(0, first);
        look.setTexture(1, second);
        Mesh mesh = quad(0xffffffff, look);
        VertexArray zero = new VertexArray(4, 2, 1);
        zero.set(0, 4, new byte[] { 0, 0, 0, 0, 0, 0, 0, 0 });
        VertexArray corner = new VertexArray(4, 2, 1);
        corner.set(0, 4, new byte[] { 1, 1, 1, 1, 1, 1, 1, 1 });
        VertexArray far = new VertexArray(4, 2, 1);
        far.set(0, 4, new byte[] { 2, 2, 2, 2, 2, 2, 2, 2 });
        mesh.getVertexBuffer().setTexCoords(0, zero, 1, null);
        Image target = DirectUtils.createImage(10, 10, 0);

        mesh.getVertexBuffer().setTexCoords(1, zero, 1, null);
        renderMesh(renderer, target, mesh, pixels);
        boolean atOrigin = pixels[45] == rgb565(c0);

        // With CLAMP, the far texture corner is sampled; with REPEAT,
        // coordinate 1 is the same texel as coordinate 0.
        second.setWrapping(Texture2D.WRAP_CLAMP, Texture2D.WRAP_CLAMP);
        mesh.getVertexBuffer().setTexCoords(1, corner, 1, null);
        renderMesh(renderer, target, mesh, pixels);
        boolean moved = pixels[45] == rgb565(c3);

        // Coordinates outside the image repeat or clamp by the unit 1 mode.
        second.setWrapping(Texture2D.WRAP_REPEAT, Texture2D.WRAP_REPEAT);
        mesh.getVertexBuffer().setTexCoords(1, far, 1, null);
        renderMesh(renderer, target, mesh, pixels);
        boolean repeat = pixels[45] == rgb565(c0);
        second.setWrapping(Texture2D.WRAP_CLAMP, Texture2D.WRAP_CLAMP);
        renderMesh(renderer, target, mesh, pixels);
        boolean clamp = pixels[45] == rgb565(c3);

        // A unit 1 transform moves the origin sample to the far corner.
        mesh.getVertexBuffer().setTexCoords(1, zero, 1, null);
        second.setWrapping(Texture2D.WRAP_REPEAT, Texture2D.WRAP_REPEAT);
        second.setTranslation(.5f, .5f, 0);
        renderMesh(renderer, target, mesh, pixels);
        boolean transformed = pixels[45] == rgb565(c3);
        return atOrigin && moved && repeat && clamp && transformed;
    }

    private static boolean clippedTextureUnits(Graphics3D renderer, int[] pixels) {
        Image2D firstImage = pair(0xffff0000, 0xff0000ff);
        Image2D secondImage = pair(0xff00ff00, 0xffffffff);
        Appearance look = new Appearance();
        Texture2D first = new Texture2D(firstImage);
        Texture2D second = new Texture2D(secondImage);
        first.setBlending(Texture2D.FUNC_REPLACE);
        second.setBlending(Texture2D.FUNC_ADD);
        PolygonMode polygon = new PolygonMode();
        polygon.setPerspectiveCorrectionEnable(true);
        look.setPolygonMode(polygon);
        look.setTexture(0, first);
        look.setTexture(1, second);
        VertexArray positions = new VertexArray(4, 3, 2);
        positions.set(0, 4, new short[] {
            -1, 1, -2, -1, -1, 0, 1, 1, -2, 1, -1, 0,
        });
        VertexBuffer buffer = new VertexBuffer();
        buffer.setPositions(positions, 1, null);
        buffer.setDefaultColor(0xffffffff);
        Mesh mesh = new Mesh(buffer, strip(), look);
        Image target = DirectUtils.createImage(10, 10, 0);

        VertexArray unit0 = new VertexArray(4, 2, 1);
        unit0.set(0, 4, new byte[] { 0, 0, 0, 0, 1, 0, 1, 0 });
        buffer.setTexCoords(0, unit0, 1, null);
        VertexArray unit1 = new VertexArray(4, 2, 1);
        unit1.set(0, 4, new byte[] { 1, 0, 1, 0, 0, 0, 0, 0 });
        buffer.setTexCoords(1, unit1, 1, null);
        renderMesh(renderer, target, mesh, pixels);
        // The near plane clips the upper half. Unit 0 goes red to blue across x,
        // unit 1 goes white to green: ADD yields white on the left and cyan on
        // the right. Losing the second pair can only give one of them.
        boolean clipped = true;
        for (int y = 0; y < 4; y++) {
            for (int x = 0; x < 10; x++) {
                clipped &= pixels[y * 10 + x] == 0;
            }
        }
        boolean left = false, right = false;
        for (int i = 0; i < pixels.length; i++) {
            left |= pixels[i] == 0xffffffff;
            right |= pixels[i] == rgb565(0xff00ffff);
        }
        // This interior pixel changes from white to yellow if the second UV
        // pair is lost only on the new clipped vertices.
        boolean interior = pixels[5 * 10 + 1] == 0xffffffff;
        boolean clippedUnits = clipped && interior && left && right;

        // The same quad with a perspective camera: the second pair still
        // follows the vertices through the perspective divide.
        Camera camera = new Camera();
        camera.setPerspective(90, 1, 1, 10);
        Transform placement = new Transform();
        placement.postTranslate(0, 0, 3);
        renderer.bindTarget(target.getGraphics());
        try {
            renderer.clear(null);
            renderer.setCamera(camera, placement);
            renderer.render(mesh, null);
        } finally {
            renderer.releaseTarget();
        }
        target.getRGB(pixels, 0, 10, 0, 0, 10, 10);
        left = false;
        right = false;
        for (int i = 0; i < pixels.length; i++) {
            left |= pixels[i] == 0xffffffff;
            right |= pixels[i] == rgb565(0xff00ffff);
        }
        return clippedUnits && left && right;
    }

    // The color the target reports for an ARGB color drawn into it: the target
    // keeps RGB565, so each channel is cut to 5 or 6 bits and widened again.
    private static int rgb565(int argb) {
        int red = argb >> 19 & 31, green = argb >> 10 & 63, blue = argb >> 3 & 31;
        return argb & 0xff000000 | (red << 3 | red >> 2) << 16 | (green << 2 | green >> 4) << 8 |
            (blue << 3 | blue >> 2);
    }

    // An alpha factor of zero only scales alpha; an opaque RGBA texture in
    // REPLACE mode still draws a red fragment from its actual texel.
    private static boolean alphaFactorZero(Graphics3D renderer, int[] pixels) {
        Mesh mesh = texturedQuad(solid(0xffff0000));
        Image target = DirectUtils.createImage(10, 10, 0);
        mesh.setAlphaFactor(0);
        renderMesh(renderer, target, mesh, pixels);
        boolean faded = pixels[45] == 0xffff0000;
        mesh.setAlphaFactor(1);
        renderMesh(renderer, target, mesh, pixels);
        return faded && pixels[45] == 0xffff0000;
    }

    // The near plane has depth zero. Units -65535 must clamp to zero so the
    // coplanar green triangle passes the LEQUAL test and replaces red.
    private static boolean depthOffset(Graphics3D renderer, Graphics graphics, Image target,
                                       int[] pixels) {
        Appearance red = new Appearance();
        CompositingMode offsetMode = new CompositingMode();
        offsetMode.setBlending(CompositingMode.REPLACE);
        offsetMode.setDepthOffset(0, -65535);
        red.setCompositingMode(offsetMode);
        Appearance green = new Appearance();
        renderer.bindTarget(graphics, true, 0);
        try {
            renderer.clear(null);
            renderer.setCamera(new Camera(), null);
            Transform near = new Transform();
            near.postTranslate(0, 0, -1);
            renderer.render(quad(0xffff0000, red).getVertexBuffer(), strip(), red, near);
            renderer.render(quad(0xff00ff00, green).getVertexBuffer(), strip(), green, near);
        } finally {
            renderer.releaseTarget();
        }
        target.getRGB(pixels, 0, 10, 0, 0, 10, 10);
        return pixels[45] == 0xff00ff00;
    }

    // A white diffuse quad lit by a +Z directional light. Byte normals decode
    // to (2c+1)/255 before the identity normal transform, so (1,0,0) points
    // along (3,1,1) and (0,0,1) along (1,1,3).
    private static Mesh normalQuad(Appearance look, int x, int y, int z) {
        Mesh mesh = quad(0xffffffff, look);
        VertexArray normals = new VertexArray(4, 3, 1);
        normals.set(0, 4, new byte[] { (byte) x, (byte) y, (byte) z,
            (byte) x, (byte) y, (byte) z, (byte) x, (byte) y, (byte) z,
            (byte) x, (byte) y, (byte) z });
        mesh.getVertexBuffer().setNormals(normals);
        return mesh;
    }

    private static boolean lightColor(Graphics3D renderer, int[] pixels) {
        Appearance look = new Appearance();
        Material material = new Material();
        material.setColor(Material.AMBIENT, 0);
        material.setColor(Material.DIFFUSE, 0xffffffff);
        material.setColor(Material.EMISSIVE, 0);
        material.setColor(Material.SPECULAR, 0);
        look.setMaterial(material);
        Light dark = new Light();
        dark.setMode(Light.AMBIENT);
        dark.setIntensity(0);
        Light light = new Light();
        light.setColor(0xffffff);
        light.setIntensity(1);
        Image target = DirectUtils.createImage(10, 10, 0);
        try {
            renderer.resetLights();
            renderer.addLight(dark, null);
            renderer.addLight(light, null);
            renderMesh(renderer, target, normalQuad(look, 1, 0, 0), pixels);
            int xNormal = pixels[45];
            renderMesh(renderer, target, normalQuad(look, 0, 0, 1), pixels);
            int zNormal = pixels[45];
            // 1/sqrt(11) of full white is 77; RGB565 keeps 6 green bits.
            return xNormal == rgb565(0xff4d4d4d) && zNormal == rgb565(0xffe7e7e7);
        } finally {
            renderer.resetLights();
        }
    }

    // Quad whose corners show the corners of the texture, first row at the top.
    private static Mesh texturedQuad(Image2D image) {
        Appearance look = new Appearance();
        Texture2D texture = new Texture2D(image);
        texture.setBlending(Texture2D.FUNC_REPLACE);
        look.setTexture(0, texture);
        Mesh mesh = quad(0xffffffff, look);
        VertexArray coordinates = new VertexArray(4, 2, 1);
        coordinates.set(0, 4, new byte[] { 0, 0, 0, 1, 1, 0, 1, 1 });
        mesh.getVertexBuffer().setTexCoords(0, coordinates, 1, null);
        return mesh;
    }

    private static boolean imageData(Graphics3D renderer, int[] pixels) {
        Image target = DirectUtils.createImage(10, 10, 0);
        byte[] rgb = { -1, 0, 0, 0, -1, 0, 0, 0, -1, -1, -1, -1 };
        renderMesh(renderer, target, texturedQuad(new Image2D(Image2D.RGB, 2, 2, rgb)), pixels);
        boolean direct = pixels[11] == 0xffff0000 && pixels[18] == 0xff00ff00 &&
            pixels[81] == 0xff0000ff && pixels[88] == 0xffffffff;

        byte[] indices = { 1, 0, 0, 1 };
        byte[] palette = { 10, 20, 30, -56, 100, 50 };
        Image2D indexed = new Image2D(Image2D.RGB, 2, 2, indices, palette);
        renderMesh(renderer, target, texturedQuad(indexed), pixels);
        boolean paletted = pixels[11] == rgb565(0xffc86432) && pixels[18] == rgb565(0xff0a141e) &&
            pixels[81] == rgb565(0xff0a141e) && pixels[88] == rgb565(0xffc86432);

        Image2D level = new Image2D(Image2D.LUMINANCE, 1, 1, new byte[] { -128 });
        renderMesh(renderer, target, texturedQuad(level), pixels);
        boolean luminance = pixels[45] == rgb565(0xff808080);
        Image2D levelAlpha = new Image2D(Image2D.LUMINANCE_ALPHA, 1, 1,
                                         new byte[] { 64, -128 });
        renderMesh(renderer, target, texturedQuad(levelAlpha), pixels);
        boolean luminanceAlpha = pixels[45] == rgb565(0x80404040);

        // Every corner has (s, t, r) = (0, 0, 1) and the texture maps s to
        // s + .75r: the quad shows the right texel, the left one without r.
        Mesh third = texturedQuad(new Image2D(Image2D.RGB, 2, 1,
                                              new byte[] { -1, 0, 0, 0, 0, -1 }));
        VertexArray stp = new VertexArray(4, 3, 1);
        stp.set(0, 4, new byte[] { 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1 });
        third.getVertexBuffer().setTexCoords(0, stp, 1, null);
        Transform withR = new Transform();
        withR.set(new float[] { 1, 0, .75f, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 });
        third.getAppearance(0).getTexture(0).setTransform(withR);
        renderMesh(renderer, target, third, pixels);
        boolean thirdCoordinate = pixels[45] == 0xff0000ff;

        boolean rejected = rejectsImage(Image2D.RGB, 2, 2, new byte[11], null) &&
            rejectsImage(Image2D.RGBA, 2, 2, new byte[15], null) &&
            rejectsImage(Image2D.RGB, 0, 2, new byte[12], null) &&
            rejectsImage(Image2D.ALPHA - 1, 2, 2, new byte[12], null) &&
            rejectsImage(Image2D.RGB, 2, 2, indices, new byte[] { 1, 2, 3, 4 }) &&
            !rejectsImage(Image2D.RGB, 2, 2, new byte[] { 2, 0, 0, 0 }, palette) &&
            !rejectsImage(Image2D.RGB, 2, 2, indices, new byte[0]) &&
            !rejectsImage(Image2D.RGBA, 2, 2, new byte[16], null);
        boolean paletteBoundary = true;
        try {
            new Image2D(Image2D.RGB, 1, 1, new byte[] { 0 }, null);
            paletteBoundary = false;
        } catch (NullPointerException expected) {}
        byte[] longPalette = new byte[257 * 3];
        longPalette[0] = -1;
        new Image2D(Image2D.RGB, 1, 1, new byte[] { 0 }, longPalette);
        return direct && paletted && luminance && luminanceAlpha && thirdCoordinate && rejected &&
            paletteBoundary && level.getFormat() == Image2D.LUMINANCE && !level.isMutable() &&
            indexed.getWidth() == 2 && indexed.getHeight() == 2;
    }

    private static boolean rejectsImage(int format, int width, int height, byte[] data,
                                        byte[] palette) {
        try {
            if (palette == null) new Image2D(format, width, height, data);
            else new Image2D(format, width, height, data, palette);
            return false;
        } catch (IllegalArgumentException expected) {
            return true;
        }
    }

    private static boolean paletteLoader(Graphics3D renderer, int[] pixels) throws IOException {
        Object3D[] images = Loader.load(PALETTE_IMAGE, 0);
        if (images.length != 1 || !(images[0] instanceof Image2D)) {
            return false;
        }
        Image target = DirectUtils.createImage(10, 10, 0);
        renderMesh(renderer, target, texturedQuad((Image2D) images[0]), pixels);
        boolean colors = pixels[11] == 0xff00ff00 && pixels[18] == 0xffff0000 &&
            pixels[81] == 0xffff0000 && pixels[88] == 0xff00ff00;

        byte[] invalid = new byte[PALETTE_IMAGE.length];
        System.arraycopy(PALETTE_IMAGE, 0, invalid, 0, invalid.length);
        // Change the first index to 3 and update the image section checksum.
        invalid[92] = 3;
        invalid[96] = 20;
        invalid[98] = 68;
        try {
            Loader.load(invalid, 0);
            return false;
        } catch (IOException expected) {
            return colors && "M3G object range".equals(expected.getMessage());
        }
    }

    private static boolean mutableImage(Graphics3D renderer, int[] pixels) {
        Image2D image = new Image2D(Image2D.RGB, 2, 2);
        boolean state = image.isMutable() && image.getFormat() == Image2D.RGB &&
            image.getWidth() == 2 && image.getHeight() == 2;
        // A new mutable image is opaque white; set replaces the top row only.
        image.set(0, 0, 2, 1, new byte[] { -1, 0, 0, 0, 0, -1 });
        Image target = DirectUtils.createImage(10, 10, 0);
        renderMesh(renderer, target, texturedQuad(image), pixels);
        boolean written = pixels[11] == 0xffff0000 && pixels[18] == 0xff0000ff &&
            pixels[81] == 0xffffffff && pixels[88] == 0xffffffff;
        image.set(1, 1, 1, 1, new byte[] { 0, -1, 0 });
        renderMesh(renderer, target, texturedQuad(image), pixels);
        written &= pixels[81] == 0xffffffff && pixels[88] == 0xff00ff00;

        Image2D immutable = new Image2D(Image2D.RGB, 1, 1, new byte[3]);
        boolean refused = false;
        try {
            immutable.set(0, 0, 1, 1, new byte[3]);
        } catch (IllegalStateException expected) {
            refused = true;
        }
        boolean bounds = true;
        try {
            image.set(1, 0, 2, 1, new byte[6]);
            bounds = false;
        } catch (IllegalArgumentException expected) {}
        try {
            image.set(0, 0, 2, 2, new byte[11]);
            bounds = false;
        } catch (IllegalArgumentException expected) {}
        return state && written && refused && bounds;
    }

    private static boolean renderTargets(Graphics3D renderer, int[] pixels) {
        Image2D rgb = new Image2D(Image2D.RGB, 2, 2);
        boolean bound = false;
        renderer.bindTarget(rgb, false, 0);
        try {
            bound = renderer.getTarget() == rgb;
            renderer.clear(null);
            renderer.setCamera(new Camera(), null);
            renderer.render(quad(0xff3366cc, new Appearance()), null);
        } finally {
            renderer.releaseTarget();
        }
        Image screen = DirectUtils.createImage(10, 10, 0);
        Appearance look = new Appearance();
        Texture2D texture = new Texture2D(rgb);
        texture.setBlending(Texture2D.FUNC_REPLACE);
        texture.setFiltering(Texture2D.FILTER_BASE_LEVEL, Texture2D.FILTER_NEAREST);
        look.setTexture(0, texture);
        renderMesh(renderer, screen, cornerQuad(look), pixels);
        boolean color = pixels[45] == rgb565(0xff3366cc);

        // Sampling with a mipmap level filter generates levels from the
        // rendered base; rendering again must discard them. Each 2x2 pattern
        // averages to a color that matches no base texel.
        Mesh levels = levelQuad(rgb, 64);
        levels.getAppearance(0).getTexture(0).setFiltering(
            Texture2D.FILTER_NEAREST, Texture2D.FILTER_NEAREST);
        renderPatternTarget(renderer, rgb, pattern(0xff000000, 0xff402010,
            0xff804020, 0xffc06030));
        renderMesh(renderer, screen, levels, pixels);
        boolean before = pixels[45] == rgb565(0xff603018);
        renderPatternTarget(renderer, rgb, pattern(0xff000408, 0xff140810,
            0xff280c18, 0xff3c1020));
        renderMesh(renderer, screen, levels, pixels);
        boolean after = pixels[45] == rgb565(0xff1e0a14);
        bound &= renderer.getTarget() == null;

        // An RGB target has no alpha channel; a translucent source still has
        // to leave an opaque stored base. The same source keeps its alpha in
        // an RGBA target.
        renderTarget(renderer, rgb, quad(0x803366cc, new Appearance()));
        Texture2D opaque = new Texture2D(rgb);
        opaque.setBlending(Texture2D.FUNC_MODULATE);
        opaque.setFiltering(Texture2D.FILTER_BASE_LEVEL, Texture2D.FILTER_NEAREST);
        look.setTexture(0, opaque);
        renderMesh(renderer, screen, cornerQuad(look), pixels);
        boolean rgbOpaque = pixels[45] == rgb565(0xff3366cc);

        Image2D rgba = new Image2D(Image2D.RGBA, 2, 2);
        renderTarget(renderer, rgba, quad(0x803366cc, new Appearance()));
        Texture2D preserved = new Texture2D(rgba);
        preserved.setBlending(Texture2D.FUNC_REPLACE);
        preserved.setFiltering(Texture2D.FILTER_BASE_LEVEL, Texture2D.FILTER_NEAREST);
        look.setTexture(0, preserved);
        renderMesh(renderer, screen, cornerQuad(look), pixels);
        boolean rgbaAlpha = pixels[45] == rgb565(0x803366cc);

        renderTarget(renderer, rgba, quad(0xffff0000, new Appearance()));
        Texture2D rgbaTexture = new Texture2D(rgba);
        rgbaTexture.setBlending(Texture2D.FUNC_REPLACE);
        look.setTexture(0, rgbaTexture);
        renderMesh(renderer, screen, cornerQuad(look), pixels);
        boolean rgbaColor = pixels[45] == rgb565(0xffff0000);
        return bound && color && before && after && rgbOpaque && rgbaAlpha && rgbaColor;
    }

    private static void renderTarget(Graphics3D renderer, Image2D target, Mesh mesh) {
        renderer.bindTarget(target, false, 0);
        try {
            renderer.clear(null);
            renderer.setCamera(new Camera(), null);
            renderer.render(mesh, null);
        } finally {
            renderer.releaseTarget();
        }
    }

    private static void renderPatternTarget(Graphics3D renderer, Image2D target, Image2D source) {
        Appearance look = new Appearance();
        Texture2D texture = new Texture2D(source);
        texture.setBlending(Texture2D.FUNC_REPLACE);
        texture.setFiltering(Texture2D.FILTER_BASE_LEVEL, Texture2D.FILTER_NEAREST);
        look.setTexture(0, texture);
        renderTarget(renderer, target, cornerQuad(look));
    }

    private static boolean backgroundContracts(Graphics3D renderer) {
        Image2D rgba = new Image2D(Image2D.RGBA, 1, 1, new byte[] { 0, 0, -1, -1 });
        Image2D rgba2 = new Image2D(Image2D.RGBA, 2, 2, new byte[16]);
        Background background = new Background();
        boolean format = false;
        try {
            background.setImage(alphaSolid(0x80));
        } catch (IllegalArgumentException expected) {
            format = true;
        }
        format &= background.getImage() == null;
        background.setImage(rgba);
        background.setCrop(2, 3, 1, 1);
        background.setImage(rgba2);
        boolean crop = background.getCropX() == 0 && background.getCropY() == 0 &&
            background.getCropWidth() == 2 && background.getCropHeight() == 2;

        Image screen = DirectUtils.createImage(10, 10, 0);
        renderer.bindTarget(screen.getGraphics(), false, 0);
        boolean clearFormat = false;
        try {
            renderer.clear(background);
        } catch (IllegalArgumentException expected) {
            clearFormat = true;
        } finally {
            renderer.releaseTarget();
        }

        World world = new World();
        Camera camera = new Camera();
        world.addChild(camera);
        world.setActiveCamera(camera);
        Background worldBackground = new Background();
        worldBackground.setImage(rgba);
        world.setBackground(worldBackground);
        renderer.bindTarget(screen.getGraphics(), false, 0);
        boolean renderFormat = false;
        try {
            renderer.render(world);
        } catch (IllegalStateException expected) {
            renderFormat = true;
        } finally {
            renderer.releaseTarget();
        }

        Image2D target = new Image2D(Image2D.RGBA, 2, 2);
        Background matching = new Background();
        matching.setImage(rgba);
        renderer.bindTarget(target, false, 0);
        boolean matchingFormat = true;
        try {
            renderer.clear(matching);
        } catch (IllegalArgumentException unexpected) {
            matchingFormat = false;
        } finally {
            renderer.releaseTarget();
        }
        return format && crop && clearFormat && renderFormat && matchingFormat;
    }

    private static boolean textureSizes() {
        Image2D npot = new Image2D(Image2D.RGB, 3, 2, new byte[18]);
        boolean rejected = false;
        try {
            new Texture2D(npot);
        } catch (IllegalArgumentException expected) {
            rejected = true;
        }
        Texture2D texture = new Texture2D(solid(0xff00ff00));
        Image2D prior = texture.getImage();
        try {
            texture.setImage(npot);
            rejected = false;
        } catch (IllegalArgumentException expected) {}
        boolean preserved = texture.getImage() == prior;
        boolean maximum = false, over = false;
        try {
            new Texture2D(new Image2D(Image2D.RGB, 1024, 1, new byte[1024 * 3]));
            maximum = true;
        } catch (IllegalArgumentException unexpected) {}
        try {
            new Texture2D(new Image2D(Image2D.RGB, 2048, 1, new byte[2048 * 3]));
        } catch (IllegalArgumentException expected) {
            over = true;
        }
        return rejected && preserved && maximum && over;
    }

    private static boolean alphaConversion(Graphics3D renderer, int[] pixels) {
        Image black = Image.createImage(1, 1);
        Graphics blackGraphics = black.getGraphics();
        blackGraphics.setColor(0x000000);
        blackGraphics.fillRect(0, 0, 1, 1);
        Image white = Image.createImage(1, 1);
        Graphics whiteGraphics = white.getGraphics();
        whiteGraphics.setColor(0xffffff);
        whiteGraphics.fillRect(0, 0, 1, 1);
        Image red = Image.createImage(1, 1);
        Graphics redGraphics = red.getGraphics();
        redGraphics.setColor(0xff0000);
        redGraphics.fillRect(0, 0, 1, 1);
        return alphaPixel(renderer, new Image2D(Image2D.ALPHA, black), pixels) == 0xff000000 &&
            alphaPixel(renderer, new Image2D(Image2D.ALPHA, white), pixels) == 0xffffffff &&
            alphaPixel(renderer, new Image2D(Image2D.ALPHA, red), pixels) ==
                rgb565(0xc6555555) &&
            alphaPixel(renderer, new Image2D(Image2D.ALPHA,
                DirectUtils.createImage(1, 1, 0x80ff0000)), pixels) ==
                rgb565(0xbf808080) &&
            alphaPixel(renderer, new Image2D(Image2D.ALPHA,
                Image.createRGBImage(new int[] { 0 }, 1, 1, true)), pixels) == 0xff000000;
    }

    private static int alphaPixel(Graphics3D renderer, Image2D image, int[] pixels) {
        Appearance look = new Appearance();
        Texture2D texture = new Texture2D(image);
        texture.setBlending(Texture2D.FUNC_MODULATE);
        look.setTexture(0, texture);
        CompositingMode blend = new CompositingMode();
        blend.setBlending(CompositingMode.ALPHA);
        look.setCompositingMode(blend);
        Mesh mesh = quad(0xffffffff, look);
        fillCoordinates(mesh);
        Image target = DirectUtils.createImage(10, 10, 0);
        renderer.bindTarget(target.getGraphics());
        try {
            Background background = new Background();
            background.setColor(0xff000000);
            renderer.clear(background);
            renderer.setCamera(new Camera(), null);
            renderer.render(mesh, null);
        } finally {
            renderer.releaseTarget();
        }
        target.getRGB(pixels, 0, 10, 0, 0, 10, 10);
        return pixels[45];
    }

    private static Appearance lightingAppearance(Material material) {
        Appearance look = new Appearance();
        look.setMaterial(material);
        return look;
    }

    private static Material lightingMaterial(int diffuse, int specular, float shininess) {
        Material material = new Material();
        material.setColor(Material.AMBIENT, 0);
        material.setColor(Material.DIFFUSE, diffuse);
        material.setColor(Material.EMISSIVE, 0);
        material.setColor(Material.SPECULAR, specular);
        material.setShininess(shininess);
        return material;
    }

    private static Mesh lightingMesh(Appearance look, short[] normals) {
        Mesh mesh = quad(0xffffffff, look);
        VertexArray values = new VertexArray(4, 3, 2);
        values.set(0, 4, normals);
        mesh.getVertexBuffer().setNormals(values);
        return mesh;
    }

    private static Mesh lightingQuad(Appearance look, short[] positions, short[] normals) {
        VertexArray vertices = new VertexArray(4, 3, 2);
        vertices.set(0, 4, positions);
        VertexBuffer buffer = new VertexBuffer();
        buffer.setPositions(vertices, 1f / 32768, null);
        buffer.setDefaultColor(0xffffffff);
        VertexArray values = new VertexArray(4, 3, 2);
        values.set(0, 4, normals);
        buffer.setNormals(values);
        return new Mesh(buffer, strip(), look);
    }

    private static Mesh lightingTriangle(Appearance look, short[] positions, short[] normals) {
        VertexArray vertices = new VertexArray(3, 3, 2);
        vertices.set(0, 3, positions);
        VertexBuffer buffer = new VertexBuffer();
        buffer.setPositions(vertices, 1f / 32768, null);
        buffer.setDefaultColor(0xffffffff);
        VertexArray values = new VertexArray(3, 3, 2);
        values.set(0, 3, normals);
        buffer.setNormals(values);
        return new Mesh(buffer, new TriangleStripArray(new int[] { 0, 1, 2 },
                                                      new int[] { 3 }), look);
    }

    private static int lightingPixel(Graphics3D renderer, Mesh mesh, Camera camera,
                                     Transform cameraPose, int[] pixels) {
        Image target = DirectUtils.createImage(10, 10, 0);
        renderer.bindTarget(target.getGraphics());
        try {
            renderer.clear(null);
            renderer.setCamera(camera, cameraPose);
            renderer.render(mesh, null);
        } finally {
            renderer.releaseTarget();
        }
        target.getRGB(pixels, 0, 10, 0, 0, 10, 10);
        return pixels[45];
    }

    private static boolean positionalLighting(Graphics3D renderer, int[] pixels) {
        Camera camera = new Camera();
        short[] plusZ = {
            0, 0, 32767, 0, 0, 32767, 0, 0, 32767, 0, 0, 32767,
        };
        short[] towardZ1 = {
            18919, -18919, 18919, 18919, 18919, 18919,
            -18919, -18919, 18919, -18919, 18919, 18919,
        };
        short[] towardOrigin = {
            23170, -23170, 0, 23170, 23170, 0,
            -23170, -23170, 0, -23170, 23170, 0,
        };
        short[] tilted = {
            23170, 0, 23170, 23170, 0, 23170, 23170, 0, 23170, 23170, 0, 23170,
        };

        Appearance look = lightingAppearance(lightingMaterial(0xffffffff, 0, 0));
        Mesh plusZMesh = lightingMesh(look, plusZ);
        Light omni = new Light();
        omni.setMode(Light.OMNI);
        omni.setColor(0xffffff);
        omni.setAttenuation(0, 1, 0);
        Transform pose = new Transform();
        pose.postTranslate(0, 0, 1);
        renderer.resetLights();
        renderer.addLight(omni, pose);
        boolean values = lightingPixel(renderer, plusZMesh, camera, null, pixels) ==
            rgb565(0xff555555);
        pose.setIdentity();
        pose.postTranslate(0, 0, 4);
        renderer.resetLights();
        renderer.addLight(omni, pose);
        values &= lightingPixel(renderer, plusZMesh, camera, null, pixels) ==
            rgb565(0xff393939);

        pose.setIdentity();
        pose.postTranslate(0, 0, 1);
        renderer.resetLights();
        renderer.addLight(omni, pose);
        Transform cameraScale = new Transform();
        cameraScale.postScale(2, 2, 2);
        values &= lightingPixel(renderer, plusZMesh, camera, cameraScale, pixels) ==
            rgb565(0xffaaaaaa);

        Appearance spotLook = lightingAppearance(lightingMaterial(0xffffffff, 0, 0));
        Mesh spotMesh = lightingMesh(spotLook, towardZ1);
        Light spot = new Light();
        spot.setMode(Light.SPOT);
        spot.setColor(0xffffff);
        spot.setIntensity(1);
        spot.setAttenuation(0, 1, 0);
        renderer.resetLights();
        renderer.addLight(spot, pose);
        spot.setSpotAngle(60);
        spot.setSpotExponent(0);
        values &= lightingPixel(renderer, spotMesh, camera, null, pixels) ==
            rgb565(0xff939393);
        spot.setSpotAngle(30);
        values &= lightingPixel(renderer, spotMesh, camera, null, pixels) == 0xff000000;
        spot.setSpotAngle(60);
        spot.setSpotExponent(2);
        values &= lightingPixel(renderer, spotMesh, camera, null, pixels) ==
            rgb565(0xff313131);

        Mesh edgeMesh = lightingMesh(spotLook, towardOrigin);
        Light edge = new Light();
        edge.setMode(Light.SPOT);
        edge.setColor(0xffffff);
        edge.setIntensity(1);
        edge.setAttenuation(1, 0, 0);
        edge.setSpotAngle(90);
        edge.setSpotExponent(0);
        renderer.resetLights();
        renderer.addLight(edge, null);
        values &= lightingPixel(renderer, edgeMesh, camera, null, pixels) ==
            rgb565(0xffffffff);

        Transform spotAxis = new Transform();
        spotAxis.set(new float[] {
            1, 0, 0, 0,
            0, 3, 1, 0,
            0, -1, 3, 0,
            0, 0, 0, 1,
        });
        short[] provoking = {
            16384, 8192, -9830, -16384, 8192, -9830, 0, -6553, -19659,
        };
        short[] offAxis = {
            16384, 8192, -9830, -16384, 8192, -9830, 16, -6553, -19659,
        };
        short[] antiAxis = {
            16384, -8192, -9830, -16384, -8192, -9830, 0, 6553, 19659,
        };
        short[] triangleNormals = {
            0, 0, 32767, 0, 0, 32767, 0, 0, 32767,
        };
        short[] antiNormals = {
            0, -8192, -24576, 0, -8192, -24576, 0, -8192, -24576,
        };
        Appearance flatLook = lightingAppearance(lightingMaterial(0xffffffff, 0, 0));
        PolygonMode flat = new PolygonMode();
        flat.setShading(PolygonMode.SHADE_FLAT);
        flat.setCulling(PolygonMode.CULL_NONE);
        flatLook.setPolygonMode(flat);
        Mesh flatMesh = lightingTriangle(flatLook, provoking, triangleNormals);
        Mesh offAxisMesh = lightingTriangle(flatLook, offAxis, triangleNormals);
        Mesh antiAxisMesh = lightingTriangle(flatLook, antiAxis, antiNormals);
        Light axisSpot = new Light();
        axisSpot.setMode(Light.SPOT);
        axisSpot.setColor(0xffffff);
        axisSpot.setIntensity(1);
        axisSpot.setAttenuation(1, 0, 0);
        axisSpot.setSpotAngle(0);
        axisSpot.setSpotExponent(0);
        renderer.resetLights();
        renderer.addLight(axisSpot, spotAxis);
        values &= lightingPixel(renderer, flatMesh, camera, null, pixels) ==
            rgb565(0xfff2f2f2);
        values &= lightingPixel(renderer, offAxisMesh, camera, null, pixels) == 0xff000000;
        values &= lightingPixel(renderer, antiAxisMesh, camera, null, pixels) == 0xff000000;

        Appearance specularLook = lightingAppearance(lightingMaterial(0xff000000, 0xffff0000, 4));
        Mesh specularMesh = lightingMesh(specularLook, plusZ);
        Light specular = new Light();
        specular.setMode(Light.OMNI);
        specular.setColor(0xffffff);
        specular.setIntensity(1);
        specular.setAttenuation(1, 0, 0);
        renderer.resetLights();
        renderer.addLight(specular, pose);
        values &= lightingPixel(renderer, specularMesh, camera, null, pixels) ==
            rgb565(0xff9f0000);

        Appearance zeroSpecularLook = lightingAppearance(
            lightingMaterial(0xff000000, 0xffff0000, 0));
        short[] minusZ = {
            0, 0, -32767, 0, 0, -32767, 0, 0, -32767, 0, 0, -32767,
        };
        Mesh zeroSpecularMesh = lightingMesh(zeroSpecularLook, minusZ);
        Light zeroSpecular = new Light();
        zeroSpecular.setMode(Light.OMNI);
        zeroSpecular.setColor(0xffffff);
        zeroSpecular.setIntensity(1);
        zeroSpecular.setAttenuation(1, 0, 0);
        Transform lightBehind = new Transform();
        lightBehind.postTranslate(0, 0, -1);
        renderer.resetLights();
        renderer.addLight(zeroSpecular, lightBehind);
        values &= lightingPixel(renderer, zeroSpecularMesh, camera, null, pixels) ==
            rgb565(0xffff0000);

        Material ambientMaterial = new Material();
        ambientMaterial.setColor(Material.AMBIENT, 0x00aa0000);
        ambientMaterial.setColor(Material.DIFFUSE, 0xff000000);
        ambientMaterial.setColor(Material.EMISSIVE, 0);
        ambientMaterial.setColor(Material.SPECULAR, 0);
        Mesh ambientMesh = lightingMesh(lightingAppearance(ambientMaterial), plusZ);
        Light dimAmbient = new Light();
        dimAmbient.setMode(Light.AMBIENT);
        dimAmbient.setColor(0x1b0000);
        dimAmbient.setIntensity(1.75f);
        renderer.resetLights();
        renderer.addLight(dimAmbient, null);
        values &= lightingPixel(renderer, ambientMesh, camera, null, pixels) ==
            rgb565(0xff1f0000);

        Appearance directionalLook = lightingAppearance(lightingMaterial(0xffffffff, 0, 0));
        Mesh directionalMesh = lightingMesh(directionalLook, tilted);
        Light ambient = new Light();
        ambient.setMode(Light.AMBIENT);
        ambient.setIntensity(0);
        Light directional = new Light();
        directional.setIntensity(1);
        renderer.resetLights();
        renderer.addLight(ambient, null);
        renderer.addLight(directional, null);
        values &= lightingPixel(renderer, directionalMesh, camera, null, pixels) ==
            rgb565(0xffb4b4b4);
        Transform nonuniform = new Transform();
        nonuniform.postScale(2, 1, 1);
        values &= lightingPixel(renderer, directionalMesh, camera, nonuniform, pixels) ==
            rgb565(0xff727272);
        PolygonMode polygon = new PolygonMode();
        polygon.setLocalCameraLightingEnable(true);
        directionalLook.setPolygonMode(polygon);
        int javaDirectional = lightingPixel(renderer, directionalMesh, camera, null, pixels);
        values &= javaDirectional == rgb565(0xffb4b4b4);
        values &= lightingPixel(renderer, directionalMesh, camera, nonuniform, pixels) ==
            rgb565(0xff727272);

        short[] quarter = {
            -8192, 8192, 8192, -8192, -8192, 8192,
            8192, 8192, 8192, 8192, -8192, 8192,
        };
        Mesh projectiveMesh = lightingQuad(
            lightingAppearance(lightingMaterial(0xffffffff, 0, 0)), quarter, plusZ);
        Transform projectiveCamera = new Transform();
        projectiveCamera.set(new float[] {
            1, 0, 0, 0,
            0, 1, 0, 0,
            0, 0, 1, 0,
            -2, 0, 0, 1,
        });
        renderer.resetLights();
        renderer.addLight(ambient, null);
        renderer.addLight(directional, null);
        values &= lightingPixel(renderer, projectiveMesh, camera, projectiveCamera, pixels) ==
            rgb565(0xffe4e4e4);

        Light infinite = new Light();
        infinite.setMode(Light.OMNI);
        infinite.setColor(0xffffff);
        infinite.setIntensity(1);
        infinite.setAttenuation(2, 0, 0);
        Transform lightAtOne = new Transform();
        lightAtOne.postTranslate(0, 0, 1);
        Transform infiniteCamera = new Transform();
        infiniteCamera.set(new float[] {
            1, 0, 0, 0,
            0, 1, 0, 0,
            0, 0, 1, 0,
            0, 0, 1, 1,
        });
        renderer.resetLights();
        renderer.addLight(infinite, lightAtOne);
        values &= lightingPixel(renderer, plusZMesh, camera, infiniteCamera, pixels) ==
            rgb565(0xffffffff);

        Light projectiveDirectional = new Light();
        projectiveDirectional.setColor(0xffffff);
        projectiveDirectional.setIntensity(1);
        projectiveDirectional.setAttenuation(2, 0, 0);
        Transform projectivePose = new Transform();
        projectivePose.set(new float[] {
            1, 0, 0, 0,
            0, 1, 0, 0,
            0, 0, 1, 0,
            0, 0, 1, 1,
        });
        renderer.resetLights();
        renderer.addLight(projectiveDirectional, projectivePose);
        values &= lightingPixel(renderer, plusZMesh, camera, null, pixels) ==
            rgb565(0xffffffff);

        Light black = new Light();
        black.setIntensity(0);
        Light red = new Light();
        red.setColor(0xff0000);
        red.setIntensity(1);
        renderer.resetLights();
        for (int i = 0; i < 8; i++) renderer.addLight(black, null);
        renderer.addLight(red, null);
        values &= lightingPixel(renderer, plusZMesh, camera, null, pixels) == 0xff000000;
        renderer.setLight(0, red, null);
        values &= lightingPixel(renderer, plusZMesh, camera, null, pixels) ==
            rgb565(0xffff0000);

        Mesh scopeMesh = lightingMesh(look, plusZ);
        scopeMesh.setScope(3);
        Camera scopeCamera = new Camera();
        scopeCamera.setScope(1);
        Light scopeLight = new Light();
        scopeLight.setColor(0xff0000);
        scopeLight.setIntensity(1);
        scopeLight.setScope(2);
        renderer.resetLights();
        renderer.addLight(scopeLight, null);
        values &= lightingPixel(renderer, scopeMesh, scopeCamera, null, pixels) ==
            rgb565(0xffff0000);
        scopeMesh.setScope(1);
        scopeCamera.setScope(2);
        values &= lightingPixel(renderer, scopeMesh, scopeCamera, null, pixels) == 0;
        scopeCamera.setScope(1);
        scopeLight.setScope(2);
        values &= lightingPixel(renderer, scopeMesh, scopeCamera, null, pixels) == 0xff000000;

        Appearance freshLook = lightingAppearance(lightingMaterial(0xffffffff, 0, 0));
        Mesh freshMesh = lightingMesh(freshLook, plusZ);
        Light fresh = new Light();
        fresh.setIntensity(0);
        renderer.resetLights();
        renderer.addLight(ambient, null);
        renderer.addLight(fresh, null);
        values &= lightingPixel(renderer, freshMesh, camera, null, pixels) == 0xff000000;
        fresh.setIntensity(1);
        values &= lightingPixel(renderer, freshMesh, camera, null, pixels) ==
            rgb565(0xffffffff);
        fresh.setColor(0x00ff00);
        values &= lightingPixel(renderer, freshMesh, camera, null, pixels) ==
            rgb565(0xff00ff00);
        KeyframeSequence intensity = new KeyframeSequence(2, 1, KeyframeSequence.STEP);
        intensity.setKeyframe(0, 0, new float[] { 0 });
        intensity.setKeyframe(1, 1, new float[] { 1 });
        intensity.setDuration(1);
        AnimationTrack track = new AnimationTrack(intensity, AnimationTrack.INTENSITY);
        track.setController(new AnimationController());
        fresh.addAnimationTrack(track);
        fresh.setColor(0xffffff);
        fresh.animate(0);
        values &= lightingPixel(renderer, freshMesh, camera, null, pixels) == 0xff000000;
        fresh.animate(1);
        values &= lightingPixel(renderer, freshMesh, camera, null, pixels) ==
            rgb565(0xffffffff);

        renderer.resetLights();
        return values;
    }

    private static boolean indexContracts() {
        TriangleStripArray strips = new TriangleStripArray(
            new int[] { 0, 1, 2, 3, 4, 5, 6 }, new int[] { 4, 3 });
        int count = strips.getIndexCount();
        int[] output = new int[count + 2];
        output[count] = 7;
        output[count + 1] = 8;
        strips.getIndices(output);
        int[] expected = { 0, 1, 2, 2, 1, 3, 4, 5, 6 };
        boolean result = count == expected.length;
        for (int i = 0; i < expected.length; i++) result &= output[i] == expected[i];
        result &= output[count] == 7 && output[count + 1] == 8;

        boolean shortOutput = false;
        try {
            strips.getIndices(new int[count - 1]);
        } catch (IllegalArgumentException expectedFailure) {
            shortOutput = true;
        }
        result &= shortOutput;
        boolean nullOutput = false;
        try {
            strips.getIndices(null);
        } catch (NullPointerException expectedFailure) {
            nullOutput = true;
        }
        result &= nullOutput;
        boolean nullInput = false;
        try {
            new TriangleStripArray((int[]) null, new int[] { 3 });
        } catch (NullPointerException expectedFailure) {
            nullInput = true;
        }
        result &= nullInput;
        nullInput = false;
        try {
            new TriangleStripArray(new int[] { 0, 1, 2 }, (int[]) null);
        } catch (NullPointerException expectedFailure) {
            nullInput = true;
        }
        result &= nullInput;

        TriangleStripArray unused = new TriangleStripArray(
            new int[] { 0, 1, 2, 9 }, new int[] { 3 });
        int[] unusedOutput = new int[3];
        unused.getIndices(unusedOutput);
        result &= unused.getIndexCount() == 3 && unusedOutput[0] == 0 &&
            unusedOutput[1] == 1 && unusedOutput[2] == 2;
        boolean unusedRejected = false;
        try {
            new TriangleStripArray(new int[] { 0, 1, 2, 65536 }, new int[] { 3 });
        } catch (IndexOutOfBoundsException expectedFailure) {
            unusedRejected = true;
        }
        result &= unusedRejected;

        boolean errors = false;
        try {
            new TriangleStripArray(new int[] { 0, 1, 2 }, new int[0]);
        } catch (IllegalArgumentException expectedFailure) {
            errors = true;
        }
        result &= errors;
        errors = false;
        try {
            new TriangleStripArray(new int[] { 0, 1 }, new int[] { 3 });
        } catch (IllegalArgumentException expectedFailure) {
            errors = true;
        }
        result &= errors;
        errors = false;
        try {
            new TriangleStripArray(0, new int[] { 3, Integer.MAX_VALUE });
        } catch (IndexOutOfBoundsException expectedFailure) {
            errors = true;
        }
        result &= errors;
        new TriangleStripArray(65532, new int[] { 3 });
        errors = false;
        try {
            new TriangleStripArray(65533, new int[] { 3 });
        } catch (IndexOutOfBoundsException expectedFailure) {
            errors = true;
        }
        result &= errors;
        return result;
    }

    private static boolean vertexContracts() {
        VertexArray bytes = new VertexArray(3, 3, 1);
        VertexArray shorts = new VertexArray(3, 3, 2);
        boolean result = true;
        try {
            bytes.set(0, 1, new short[3]);
            result = false;
        } catch (IllegalStateException expectedFailure) {}
        try {
            shorts.set(0, 1, new byte[3]);
            result = false;
        } catch (IllegalStateException expectedFailure) {}
        try {
            bytes.get(0, 1, new short[3]);
            result = false;
        } catch (IllegalStateException expectedFailure) {}
        try {
            bytes.set(0, -1, new byte[0]);
            result = false;
        } catch (IllegalArgumentException expectedFailure) {}
        try {
            bytes.set(0, 1, new byte[2]);
            result = false;
        } catch (IllegalArgumentException expectedFailure) {}
        try {
            bytes.set(3, 1, new byte[3]);
            result = false;
        } catch (IndexOutOfBoundsException expectedFailure) {}
        try {
            bytes.set(0, 4, new byte[12]);
            result = false;
        } catch (IndexOutOfBoundsException expectedFailure) {}
        bytes.set(3, 0, new byte[0]);
        bytes.get(3, 0, new byte[0]);
        byte[] source = { 1, 2, 3, 4 };
        byte[] target = { 9, 9, 9, 9 };
        bytes.set(0, 1, source);
        bytes.get(0, 1, target);
        result &= target[0] == 1 && target[1] == 2 && target[2] == 3 &&
            target[3] == 9;

        VertexBuffer buffer = new VertexBuffer();
        result &= buffer.getVertexCount() == 0;
        try {
            buffer.getPositions(new float[3]);
            result = false;
        } catch (IllegalArgumentException expectedFailure) {}
        buffer.setPositions(null, 1, new float[1]);
        result &= buffer.getPositions(null) == null;
        VertexArray normals = new VertexArray(2, 3, 1);
        buffer.setNormals(normals);
        result &= buffer.getVertexCount() == 2;
        result &= buffer.getTexCoords(0, new float[1]) == null;
        VertexBuffer colorsOnly = new VertexBuffer();
        colorsOnly.setColors(new VertexArray(4, 3, 1));
        result &= colorsOnly.getVertexCount() == 4;
        return result;
    }

    private static boolean renderThrows(Graphics3D renderer, Mesh mesh) {
        try {
            renderer.render(mesh, null);
            return false;
        } catch (IllegalStateException expectedFailure) {
            return true;
        }
    }

    private static boolean pickThrows(Group root, int scope) {
        try {
            root.pick(scope, 0, 0, 0, 0, 0, -1, null);
            return false;
        } catch (IllegalStateException expectedFailure) {
            return true;
        }
    }

    private static boolean activationContracts(Graphics3D renderer, int[] pixels) {
        VertexBuffer positionsMissing = new VertexBuffer();
        positionsMissing.setNormals(new VertexArray(3, 3, 1));
        TriangleStripArray strip = new TriangleStripArray(0, new int[] { 3 });
        Appearance look = new Appearance();
        Mesh missing = new Mesh(positionsMissing, strip, look);
        Camera camera = new Camera();
        int oldColor = 0xff00ff00;
        Image screen = DirectUtils.createImage(10, 10, oldColor);
        boolean result = true;
        result &= rgb565(oldColor) != rgb565(0xff112233);
        renderer.bindTarget(screen.getGraphics());
        try {
            renderer.setCamera(camera, null);
            result &= renderThrows(renderer, missing);

            missing.setRenderingEnable(false);
            result &= !renderThrows(renderer, missing);
            missing.setRenderingEnable(true);

            Mesh missingScope = new Mesh(positionsMissing, strip, look);
            missingScope.setScope(2);
            camera.setScope(1);
            result &= !renderThrows(renderer, missingScope);
            camera.setScope(-1);

            Mesh noAppearance = new Mesh(positionsMissing, strip, null);
            result &= !renderThrows(renderer, noAppearance);

            VertexArray positions = new VertexArray(3, 3, 1);
            positions.set(0, 3, new byte[] { 0, 0, 0, 1, 0, 0, 2, 0, 0 });
            VertexBuffer validPositions = new VertexBuffer();
            validPositions.setPositions(positions, 1, null);
            Mesh badIndices = new Mesh(validPositions,
                new TriangleStripArray(new int[] { 0, 1, 3 }, new int[] { 3 }), look);
            result &= renderThrows(renderer, badIndices);

            Camera zero = new Camera();
            zero.setParallel(1, 1, 1, 1);
            renderer.setCamera(zero, null);
            result &= !renderThrows(renderer, badIndices);

            World world = new World();
            Camera active = new Camera();
            active.setParallel(1, 1, 1, 1);
            world.addChild(active);
            world.setActiveCamera(active);
            Background background = new Background();
            background.setColor(0xff112233);
            world.setBackground(background);
            world.addChild(badIndices);
            try {
                renderer.render(world);
            } catch (IllegalStateException unexpected) {
                result = false;
            }
            result &= renderer.getCamera(null) == active;

            World outside = new World();
            Camera external = new Camera();
            outside.setActiveCamera(external);
            try {
                renderer.render(outside);
                result = false;
            } catch (IllegalStateException expected) {}
            result &= outside.getActiveCamera() == external;

            Group root = new Group();
            root.addChild(missing);
            result &= pickThrows(root, -1);
            missing.setPickingEnable(false);
            result &= !pickThrows(root, -1);
            missing.setPickingEnable(true);
            missing.setScope(2);
            result &= !pickThrows(root, 1);
            missing.setScope(-1);

            Group noLook = new Group();
            noLook.addChild(new Mesh(positionsMissing, strip, null));
            result &= !pickThrows(noLook, -1);

            Group badPick = new Group();
            Mesh badPickMesh = new Mesh(validPositions,
                new TriangleStripArray(new int[] { 0, 1, 3 }, new int[] { 3 }), look);
            badPick.addChild(badPickMesh);
            result &= pickThrows(badPick, -1);
        } finally {
            renderer.releaseTarget();
        }
        screen.getRGB(pixels, 0, 10, 0, 0, 10, 10);
        result &= pixels[45] == rgb565(0xff112233);
        return result;
    }

    private static boolean geometryContracts(Graphics3D renderer, int[] pixels) {
        return indexContracts() && vertexContracts() && activationContracts(renderer, pixels);
    }

    private static boolean pickCamera(Group group, Camera camera, float x, float y,
                                      RayIntersection hit) {
        return pickCamera(group, camera, -1, x, y, hit);
    }

    private static boolean pickCamera(Group group, Camera camera, int scope, float x, float y,
                                      RayIntersection hit) {
        group.addChild(camera);
        try {
            return group.pick(scope, x, y, camera, hit);
        } finally {
            group.removeChild(camera);
        }
    }

    private static boolean spritePicking() {
        RayIntersection defaults = new RayIntersection();
        float[] defaultRay = new float[6];
        defaults.getRay(defaultRay);
        boolean result = defaults.getIntersected() == null && defaults.getDistance() == 0 &&
            defaults.getSubmeshIndex() == 0 && defaults.getNormalX() == 0 &&
            defaults.getNormalY() == 0 && defaults.getNormalZ() == 1 &&
            defaults.getTextureS(0) == 0 && defaults.getTextureT(0) == 0 &&
            defaultRay[0] == 0 && defaultRay[1] == 0 && defaultRay[2] == 0 &&
            defaultRay[3] == 0 && defaultRay[4] == 0 && defaultRay[5] == 1;

        int[] pixels = { 0x00ffffff, 0xffffffff };
        Image2D image = new Image2D(Image2D.RGBA,
            Image.createRGBImage(pixels, 2, 1, true));
        Appearance look = new Appearance();
        CompositingMode blend = new CompositingMode();
        blend.setAlphaThreshold(.5f);
        look.setCompositingMode(blend);
        Camera camera = new Camera();
        camera.setParallel(2, 1, 1, 9);
        RayIntersection hit = new RayIntersection();

        Group root = new Group();
        Sprite3D sprite = new Sprite3D(true, image, look);
        sprite.setTranslation(0, 0, -3);
        root.addChild(sprite);
        Appearance meshLook = new Appearance();
        PolygonMode polygon = new PolygonMode();
        polygon.setCulling(PolygonMode.CULL_NONE);
        meshLook.setPolygonMode(polygon);
        Mesh fallback = quad(0xffffffff, meshLook);
        fallback.setTranslation(0, 0, -5);
        root.addChild(fallback);

        result &= pickCamera(root, camera, .375f, .5f, hit) &&
            hit.getIntersected() == fallback && near(hit.getDistance(), .5f);
        sprite.setCrop(0, 0, -2, 1);
        result &= pickCamera(root, camera, .375f, .5f, hit) &&
            hit.getIntersected() == sprite && near(hit.getDistance(), .25f) &&
            near(hit.getTextureS(0), .25f) && near(hit.getTextureT(0), .5f) &&
            hit.getSubmeshIndex() == 0 && near(hit.getNormalX(), 0) &&
            near(hit.getNormalY(), 0) && near(hit.getNormalZ(), 1);
        sprite.setCrop(0, 0, 2, 1);
        blend.setAlphaThreshold(0);
        result &= pickCamera(root, camera, .375f, .5f, hit) &&
            hit.getIntersected() == sprite && near(hit.getDistance(), .25f) &&
            near(hit.getTextureS(0), .25f) && near(hit.getTextureT(0), .5f);

        sprite.setCrop(0, 0, -2, 1);
        sprite.setAlphaFactor(0);
        blend.setAlphaThreshold(.5f);
        result &= pickCamera(root, camera, .375f, .5f, hit) &&
            hit.getIntersected() == sprite && near(hit.getDistance(), .25f);
        sprite.setAlphaFactor(1);

        Group viewport = new Group();
        Sprite3D wide = new Sprite3D(true, image, look);
        wide.setTranslation(0, 0, -3);
        wide.setScale(4, 4, 1);
        viewport.addChild(wide);
        result &= pickCamera(viewport, camera, 1.125f, .5f, hit) &&
            hit.getIntersected() == wide && near(hit.getDistance(), .25f);

        int[] halfAlpha = { 0x80ffffff };
        Image2D halfImage = new Image2D(Image2D.RGBA,
            Image.createRGBImage(halfAlpha, 1, 1, true));
        Appearance halfLook = new Appearance();
        CompositingMode halfBlend = new CompositingMode();
        halfBlend.setAlphaThreshold(.502f);
        halfLook.setCompositingMode(halfBlend);
        Group halfGroup = new Group();
        Sprite3D half = new Sprite3D(true, halfImage, halfLook);
        half.setTranslation(0, 0, -3);
        halfGroup.addChild(half);
        result &= !pickCamera(halfGroup, camera, .5f, .5f, hit);
        halfBlend.setAlphaThreshold(128f / 255f);
        result &= pickCamera(halfGroup, camera, .5f, .5f, hit) &&
            hit.getIntersected() == half;

        Group onlySprite = new Group();
        Sprite3D unscaled = new Sprite3D(false, image, look);
        unscaled.setTranslation(0, 0, -3);
        onlySprite.addChild(unscaled);
        result &= !pickCamera(onlySprite, camera, .5f, .5f, hit);
        Group scaledOnly = new Group();
        Sprite3D threeD = new Sprite3D(true, image, look);
        threeD.setTranslation(0, 0, -3);
        scaledOnly.addChild(threeD);
        result &= !scaledOnly.pick(-1, 0, 0, 0, 0, 0, -1, null);

        Group disabled = new Group();
        Sprite3D off = new Sprite3D(true, image, look);
        off.setTranslation(0, 0, -3);
        off.setPickingEnable(false);
        disabled.addChild(off);
        result &= !pickCamera(disabled, camera, .5f, .5f, hit);
        off.setPickingEnable(true);
        off.setScope(2);
        result &= !pickCamera(disabled, camera, 1, .5f, .5f, hit);
        off.setScope(-1);

        Group beyond = new Group();
        Sprite3D far = new Sprite3D(true, image, look);
        far.setTranslation(0, 0, -11);
        beyond.addChild(far);
        result &= pickCamera(beyond, camera, .5f, .5f, hit) &&
            near(hit.getDistance(), 1.25f) && near(hit.getTextureS(0), .5f) &&
            near(hit.getTextureT(0), .5f);

        Group imaginary = new Group();
        Sprite3D clipped = new Sprite3D(true, image, look);
        clipped.setTranslation(0, 0, -3);
        clipped.setCrop(-1, 0, -3, 1);
        imaginary.addChild(clipped);
        blend.setAlphaThreshold(0);
        result &= !pickCamera(imaginary, camera, .625f, .5f, hit);

        Camera deepCamera = new Camera();
        deepCamera.setPerspective(90, 1, 1f / 1024, 2f / 1024);
        Group deepGroup = new Group();
        Sprite3D deep = new Sprite3D(true, image, look);
        deep.setTranslation(0, 0, -1000);
        deepGroup.addChild(deep);
        Mesh deepMesh = quad(0xffffffff, meshLook);
        deepMesh.setTranslation(0, 0, -1001);
        deepGroup.addChild(deepMesh);
        result &= pickCamera(deepGroup, deepCamera, .5f, .5f, hit) &&
            hit.getIntersected() == deep && hit.getDistance() > 1023900 &&
            hit.getDistance() < 1024100;

        Group deepOnly = new Group();
        Sprite3D farther = new Sprite3D(true, image, look);
        farther.setTranslation(0, 0, -32768);
        deepOnly.addChild(farther);
        result &= pickCamera(deepOnly, deepCamera, .5f, .5f, hit) &&
            hit.getIntersected() == farther && hit.getDistance() > 33554000 &&
            hit.getDistance() < 33554800;

        Group before = new Group();
        Sprite3D early = new Sprite3D(true, image, look);
        early.setTranslation(0, 0, -1f / 2048);
        before.addChild(early);
        result &= !pickCamera(before, deepCamera, .5f, .5f, hit);

        Camera shifted = new Camera();
        shifted.setParallel(2, 1, 1f / 32768, 3f / 32768);
        shifted.setTranslation(0, 0, 1024);
        Group translated = new Group();
        Sprite3D nearSprite = new Sprite3D(true, image, look);
        nearSprite.setTranslation(0, 0, 1023.25f);
        translated.addChild(nearSprite);
        Mesh nearMesh = quad(0xffffffff, meshLook);
        nearMesh.setTranslation(0, 0, 1023);
        translated.addChild(nearMesh);
        result &= pickCamera(translated, shifted, .5f, .5f, hit) &&
            hit.getIntersected() == nearSprite && near(hit.getDistance(), 12287.5f);
        float[] nearRay = new float[6];
        hit.getRay(nearRay);
        result &= nearRay[3] == 0 && nearRay[4] == 0 &&
            Math.abs(nearRay[5] + 1f / 16384) < 1e-7f;

        Image2D large = new Image2D(Image2D.RGB, 1025, 1);
        Sprite3D oversized = new Sprite3D(true, large, look);
        result &= oversized.getCropWidth() == 1024 && oversized.getCropHeight() == 1;
        boolean rejected = false;
        try {
            oversized.setCrop(0, 0, 1025, 1);
        } catch (IllegalArgumentException expected) {
            rejected = true;
        }
        result &= rejected;
        rejected = false;
        try {
            oversized.setCrop(0, 0, -1025, 1);
        } catch (IllegalArgumentException expected) {
            rejected = true;
        }
        result &= rejected;
        oversized.setCrop(0, 0, -1024, 1);
        oversized.setImage(image);
        result &= oversized.getCropWidth() == 2 && oversized.getCropHeight() == 1;
        return result;
    }

    private static boolean vertexColors(Graphics3D renderer, int[] pixels) {
        Mesh mesh = quad(0xffffffff, new Appearance());
        VertexArray colors = new VertexArray(4, 3, 1);
        colors.set(0, 4, new byte[] { 32, 96, -96, 32, 96, -96, 32, 96, -96, 32, 96, -96 });
        mesh.getVertexBuffer().setColors(colors);
        Image target = DirectUtils.createImage(10, 10, 0);
        renderMesh(renderer, target, mesh, pixels);
        boolean uniform = pixels[45] == rgb565(0xff2060a0) && pixels[11] == rgb565(0xff2060a0);

        // Red at the left corners, blue at the right ones.
        colors.set(0, 4, new byte[] { -1, 0, 0, -1, 0, 0, 0, 0, -1, 0, 0, -1 });
        renderMesh(renderer, target, mesh, pixels);
        int left = pixels[51], right = pixels[58];
        boolean gradient = (left >>> 24) == 255 && (left >> 16 & 255) > 0xd0 && (left & 255) < 0x30 &&
            (right >> 16 & 255) < 0x30 && (right & 255) > 0xd0;
        return uniform && gradient && mesh.getVertexBuffer().getColors() == colors;
    }

    // Two copies of a mesh with a gap between its two submeshes: x from -4 to -1
    // and from 1 to 4, y from -3 to 3, at depth z. Texture coordinates run from
    // 0 to 1 over each submesh, t from the top.
    private static Mesh pickMesh(float z) {
        VertexArray positions = new VertexArray(8, 3, 1);
        positions.set(0, 8, new byte[] {
            -4, 3, 0, -4, -3, 0, -1, 3, 0, -1, -3, 0,
            1, 3, 0, 1, -3, 0, 4, 3, 0, 4, -3, 0,
        });
        VertexArray coordinates = new VertexArray(8, 2, 1);
        coordinates.set(0, 8, new byte[] { 0, 0, 0, 1, 1, 0, 1, 1, 0, 0, 0, 1, 1, 0, 1, 1 });
        VertexBuffer buffer = new VertexBuffer();
        buffer.setPositions(positions, 1, null);
        buffer.setTexCoords(0, coordinates, 1, null);
        Mesh mesh = new Mesh(buffer, new IndexBuffer[] {
            new TriangleStripArray(0, new int[] { 4 }),
            new TriangleStripArray(4, new int[] { 4 }),
        }, new Appearance[] { new Appearance(), new Appearance() });
        mesh.setTranslation(0, 0, z);
        return mesh;
    }

    private static boolean near(float actual, float expected) {
        return Math.abs(actual - expected) <= .001f;
    }

    // The meshes sit at world z -3 and -1 below a group scaled by 2.
    private static boolean pickRay() {
        Group root = new Group();
        Group scaled = new Group();
        scaled.setScale(2, 2, 2);
        Mesh back = pickMesh(-1.5f), front = pickMesh(-.5f);
        scaled.addChild(back);
        scaled.addChild(front);
        root.addChild(scaled);
        root.setTranslation(100, 0, 0);

        RayIntersection hit = new RayIntersection();
        boolean nearest = root.pick(-1, 5, 3, 5, 0, 0, -1, hit) && hit.getIntersected() == front &&
            near(hit.getDistance(), 6) && hit.getSubmeshIndex() == 1 &&
            near(hit.getNormalX(), 0) && near(hit.getNormalY(), 0) && near(hit.getNormalZ(), 1) &&
            near(hit.getTextureS(0), .5f) && near(hit.getTextureT(0), .25f);
        float[] ray = new float[6];
        hit.getRay(ray);
        float[] sent = { 5, 3, 5, 0, 0, -1 };
        for (int i = 0; i < 6; i++) nearest &= near(ray[i], sent[i]);

        boolean missLeavesHit = !root.pick(-1, 0, 0, 5, 0, 0, -1, hit) &&
            !root.pick(-1, 5, 3, 5, 0, 0, 1, hit) && hit.getIntersected() == front &&
            near(hit.getDistance(), 6);
        boolean query = root.pick(-1, 5, 3, 5, 0, 0, -1, null) &&
            !root.pick(-1, 0, 0, 5, 0, 0, -1, null);

        // A texture scaled by 2 and moved by .5 in s maps (.5, .25) to (1.5, .5).
        Texture2D texture = new Texture2D(new Image2D(Image2D.RGB, 2, 2, new byte[12]));
        texture.setTranslation(.5f, 0, 0);
        texture.setScale(2, 2, 1);
        front.getAppearance(1).setTexture(0, texture);
        boolean textureTransform = root.pick(-1, 5, 3, 5, 0, 0, -1, hit) &&
            near(hit.getTextureS(0), 1.5f) && near(hit.getTextureT(0), .5f);
        front.getAppearance(1).setTexture(0, null);
        boolean projective = pickProjective();

        front.setPickingEnable(false);
        boolean behind = root.pick(-1, 5, 3, 5, 0, 0, -1, hit) && hit.getIntersected() == back &&
            near(hit.getDistance(), 8);
        boolean leftSubmesh = root.pick(-1, -5, 0, 5, 0, 0, -1, hit) && hit.getSubmeshIndex() == 0 &&
            near(hit.getTextureS(0), .5f) && near(hit.getTextureT(0), .5f);

        back.setScope(2);
        boolean scope = !root.pick(1, 5, 3, 5, 0, 0, -1, hit) && root.pick(3, 5, 3, 5, 0, 0, -1, hit);
        back.setScope(-1);
        scaled.setPickingEnable(false);
        boolean groupOff = !root.pick(-1, 5, 3, 5, 0, 0, -1, hit);

        boolean arguments = false;
        try {
            root.pick(-1, 5, 3, 5, 0, 0, 0, null);
        } catch (IllegalArgumentException expected) {
            arguments = true;
        }
        return nearest && missLeavesHit && query && textureTransform && projective && behind &&
            leftSubmesh && scope && groupOff && arguments;
    }

    // The texture maps (s, t, r) to (s + r, t) / (s + 1). The ray hits the
    // first triangle with weights 1/2, 1/4, 1/4 for corners (0, 0, 2),
    // (0, 4, 0) and (4, 0, 0). The weighted homogeneous coordinates are
    // (S', T', Q') = (2, 1, 2), so RayIntersection reports S = 1, T = .5.
    private static boolean pickProjective() {
        Appearance look = new Appearance();
        Texture2D texture = new Texture2D(new Image2D(Image2D.RGB, 2, 2, new byte[12]));
        Transform projection = new Transform();
        projection.set(new float[] { 1, 0, 1, 0, 0, 1, 0, 0, 0, 0, 1, 0, 1, 0, 0, 1 });
        texture.setTransform(projection);
        look.setTexture(0, texture);
        Mesh mesh = quad(0xffffffff, look);
        VertexArray coordinates = new VertexArray(4, 3, 1);
        coordinates.set(0, 4, new byte[] { 0, 0, 2, 0, 4, 0, 4, 0, 0, 0, 0, 0 });
        mesh.getVertexBuffer().setTexCoords(0, coordinates, 1, null);
        Group root = new Group();
        root.addChild(mesh);
        RayIntersection hit = new RayIntersection();
        return root.pick(-1, -.5f, .5f, 5, 0, 0, -1, hit) &&
            near(hit.getTextureS(0), 1) && near(hit.getTextureT(0), .5f);
    }

    // Picking skips the faces the polygon mode culls as seen along the ray. The
    // submesh at x from 1 to 4 faces +z.
    private static boolean pickFacing() {
        Group root = new Group();
        Mesh mesh = pickMesh(0);
        root.addChild(mesh);
        PolygonMode polygon = new PolygonMode();
        mesh.getAppearance(1).setPolygonMode(polygon);
        boolean back = facing(root, 2, true, false);
        polygon.setCulling(PolygonMode.CULL_FRONT);
        boolean front = facing(root, 2, false, true);
        polygon.setCulling(PolygonMode.CULL_NONE);
        boolean none = facing(root, 2, true, true);
        polygon.setCulling(PolygonMode.CULL_BACK);
        polygon.setWinding(PolygonMode.WINDING_CW);
        boolean clockwise = facing(root, 2, false, true);
        polygon.setWinding(PolygonMode.WINDING_CCW);
        // Mirrored, the submesh spans x from -4 to -1 and faces -z.
        mesh.setScale(-1, 1, 1);
        boolean mirrored = facing(root, -2, false, true);
        return back && front && none && clockwise && mirrored;
    }

    // Whether rays at x toward -z and toward +z hit as expected.
    private static boolean facing(Group root, float x, boolean fromFront, boolean fromBack) {
        return root.pick(-1, x, 0, 5, 0, 0, -1, null) == fromFront &&
            root.pick(-1, x, 0, -5, 0, 0, 1, null) == fromBack;
    }

    // A quad at x from -1 to 1 is picked where its morph target or bone has moved it.
    private static boolean pickDeformed() {
        VertexArray base = new VertexArray(4, 3, 1);
        base.set(0, 4, new byte[] { -1, 1, 0, -1, -1, 0, 1, 1, 0, 1, -1, 0 });
        VertexBuffer buffer = new VertexBuffer();
        buffer.setPositions(base, 1, null);
        VertexArray moved = new VertexArray(4, 3, 1);
        moved.set(0, 4, new byte[] { 9, 1, 0, 9, -1, 0, 11, 1, 0, 11, -1, 0 });
        VertexBuffer destination = new VertexBuffer();
        destination.setPositions(moved, 1, null);

        MorphingMesh morph = new MorphingMesh(buffer, new VertexBuffer[] { destination },
                                              strip(), new Appearance());
        Group morphRoot = new Group();
        morphRoot.addChild(morph);
        RayIntersection hit = new RayIntersection();
        boolean atRest = !morphRoot.pick(-1, 5, 0, 3, 0, 0, -1, hit);
        morph.setWeights(new float[] { .5f });
        boolean morphed = morphRoot.pick(-1, 5, 0, 3, 0, 0, -1, hit) &&
            hit.getIntersected() == morph && near(hit.getDistance(), 3);

        Group skeleton = new Group();
        Group bone = new Group();
        skeleton.addChild(bone);
        SkinnedMesh skin = new SkinnedMesh(buffer, strip(), new Appearance(), skeleton);
        skin.addTransform(bone, 1, 0, 4);
        Group skinRoot = new Group();
        skinRoot.addChild(skin);
        boolean skinAtRest = !skinRoot.pick(-1, 5, 0, 3, 0, 0, -1, hit);
        bone.setTranslation(5, 0, 0);
        boolean skinned = skinRoot.pick(-1, 5, 0, 3, 0, 0, -1, hit) &&
            hit.getIntersected() == skin && near(hit.getDistance(), 3);
        return atRest && morphed && skinAtRest && skinned;
    }

    private static boolean pickDeformedNormals() {
        Appearance appearance = new Appearance();
        VertexBuffer buffer = quad(0xffffffff, appearance).getVertexBuffer();
        VertexArray baseNormals = new VertexArray(4, 3, 1);
        baseNormals.set(0, 4, new byte[] { 0, 3, 4, 0, 3, 4, 0, 3, 4, 0, 3, 4 });
        buffer.setNormals(baseNormals);
        VertexArray targetNormals = new VertexArray(4, 3, 1);
        targetNormals.set(0, 4, new byte[] { 4, 3, 0, 4, 3, 0, 4, 3, 0, 4, 3, 0 });
        VertexBuffer target = new VertexBuffer();
        target.setNormals(targetNormals);
        MorphingMesh morph = new MorphingMesh(buffer, new VertexBuffer[] { target },
                                              strip(), appearance);
        morph.setWeights(new float[] { .5f });
        Group morphRoot = new Group();
        morphRoot.addChild(morph);
        RayIntersection hit = new RayIntersection();
        // Byte normals decode to (2c+1)/255 first: (0,3,4) is (1,7,9) and
        // (4,3,0) is (9,7,1). Their midpoint normalizes to (5,7,5)/sqrt(99).
        boolean morphed = morphRoot.pick(-1, -.5f, .5f, 3, 0, 0, -1, hit) &&
            hit.getIntersected() == morph && near(hit.getNormalX(), .502519f) &&
            near(hit.getNormalY(), .703526f) && near(hit.getNormalZ(), .502519f);

        Group bone = new Group();
        Group skeleton = new Group();
        skeleton.addChild(bone);
        SkinnedMesh skin = new SkinnedMesh(buffer, strip(), appearance, skeleton);
        skin.addTransform(bone, 1, 0, 4);
        bone.setOrientation(90, 0, 1, 0);
        Group skinRoot = new Group();
        skinRoot.addChild(skin);
        // A 90-degree turn about +y rotates decoded (1, 7, 9) to (9, 7, -1),
        // which normalizes to (9,7,-1)/sqrt(131).
        boolean skinned = skinRoot.pick(-1, 3, .5f, .5f, -1, 0, 0, hit) &&
            hit.getIntersected() == skin && near(hit.getNormalX(), .786334f) &&
            near(hit.getNormalY(), .611593f) && near(hit.getNormalZ(), -.087370f);
        return morphed && skinned;
    }

    // A camera 5 units above the origin sees the meshes 6 and 8 units away.
    private static boolean pickCamera() {
        Group root = new Group();
        Group scaled = new Group();
        scaled.setScale(2, 2, 2);
        Mesh back = pickMesh(-1.5f), front = pickMesh(-.5f);
        scaled.addChild(back);
        scaled.addChild(front);
        root.addChild(scaled);
        Camera camera = new Camera();
        camera.setPerspective(90, 1, 1, 10);
        camera.setTranslation(0, 0, 5);
        root.addChild(camera);

        // At distance 6 the 90-degree view spans x and y from -6 to 6.
        RayIntersection hit = new RayIntersection();
        boolean found = root.pick(-1, 11f / 12, .25f, camera, hit) && hit.getIntersected() == front &&
            near(hit.getDistance(), 5f / 9) && hit.getSubmeshIndex() == 1 &&
            near(hit.getTextureS(0), .5f) && near(hit.getTextureT(0), .25f);
        float[] ray = new float[6];
        hit.getRay(ray);
        // The ray starts on the near plane, 1 unit in front of the camera, and
        // reaches the far plane, 10 units in front of it, at distance 1.
        found &= near(ray[0], 5f / 6) && near(ray[1], .5f) && near(ray[2], 4) &&
            near(ray[3], 7.5f) && near(ray[4], 4.5f) && near(ray[5], -9);
        found &= root.pick(-1, 11f / 12, .25f, camera, null);

        // The ray goes on past a far plane 5 units from the camera.
        camera.setPerspective(90, 1, 1, 5);
        boolean pastFar = root.pick(-1, 11f / 12, .25f, camera, hit) &&
            hit.getIntersected() == front && near(hit.getDistance(), 1.25f);
        boolean outside = false;
        try {
            root.pick(-1, .5f, .5f, new Camera(), hit);
        } catch (IllegalStateException expected) {
            outside = true;
        }
        return found && pastFar && outside;
    }

    private static boolean stateAccessors(Graphics3D renderer) {
        CompositingMode mode = new CompositingMode();
        boolean compositing = mode.isDepthTestEnabled() && mode.isDepthWriteEnabled() &&
            mode.isColorWriteEnabled() && mode.isAlphaWriteEnabled() &&
            mode.getBlending() == CompositingMode.REPLACE && mode.getAlphaThreshold() == 0 &&
            mode.getDepthOffsetFactor() == 0 && mode.getDepthOffsetUnits() == 0;
        mode.setDepthTestEnable(false);
        mode.setDepthWriteEnable(false);
        mode.setColorWriteEnable(false);
        mode.setAlphaWriteEnable(false);
        mode.setBlending(CompositingMode.MODULATE_X2);
        mode.setAlphaThreshold(.25f);
        mode.setDepthOffset(1.5f, -2);
        compositing &= !mode.isDepthTestEnabled() && !mode.isDepthWriteEnabled() &&
            !mode.isColorWriteEnabled() && !mode.isAlphaWriteEnabled() &&
            mode.getBlending() == CompositingMode.MODULATE_X2 && mode.getAlphaThreshold() == .25f &&
            mode.getDepthOffsetFactor() == 1.5f && mode.getDepthOffsetUnits() == -2;

        PolygonMode polygon = new PolygonMode();
        boolean polygons = polygon.getCulling() == PolygonMode.CULL_BACK &&
            polygon.getShading() == PolygonMode.SHADE_SMOOTH &&
            polygon.getWinding() == PolygonMode.WINDING_CCW &&
            !polygon.isPerspectiveCorrectionEnabled() && !polygon.isLocalCameraLightingEnabled() &&
            !polygon.isTwoSidedLightingEnabled();
        polygon.setCulling(PolygonMode.CULL_FRONT);
        polygon.setShading(PolygonMode.SHADE_FLAT);
        polygon.setWinding(PolygonMode.WINDING_CW);
        polygon.setPerspectiveCorrectionEnable(true);
        polygon.setLocalCameraLightingEnable(true);
        polygon.setTwoSidedLightingEnable(true);
        polygons &= polygon.getCulling() == PolygonMode.CULL_FRONT &&
            polygon.getShading() == PolygonMode.SHADE_FLAT &&
            polygon.getWinding() == PolygonMode.WINDING_CW &&
            polygon.isPerspectiveCorrectionEnabled() && polygon.isLocalCameraLightingEnabled() &&
            polygon.isTwoSidedLightingEnabled();

        Background background = new Background();
        boolean backgrounds = background.getColor() == 0 && background.isColorClearEnabled() &&
            background.isDepthClearEnabled() && background.getImageModeX() == Background.BORDER &&
            background.getImageModeY() == Background.BORDER;
        background.setColor(0x80102030);
        background.setCrop(1, 2, 3, 4);
        background.setImageMode(Background.REPEAT, Background.BORDER);
        background.setColorClearEnable(false);
        background.setDepthClearEnable(false);
        backgrounds &= background.getColor() == 0x80102030 && background.getCropX() == 1 &&
            background.getCropY() == 2 && background.getCropWidth() == 3 &&
            background.getCropHeight() == 4 && background.getImageModeX() == Background.REPEAT &&
            background.getImageModeY() == Background.BORDER && !background.isColorClearEnabled() &&
            !background.isDepthClearEnabled();

        Texture2D texture = new Texture2D(new Image2D(Image2D.RGB, 1, 1, new byte[3]));
        boolean textures = texture.getBlending() == Texture2D.FUNC_MODULATE &&
            texture.getWrappingS() == Texture2D.WRAP_REPEAT &&
            texture.getWrappingT() == Texture2D.WRAP_REPEAT && texture.getBlendColor() == 0;
        texture.setBlending(Texture2D.FUNC_BLEND);
        texture.setWrapping(Texture2D.WRAP_CLAMP, Texture2D.WRAP_REPEAT);
        texture.setBlendColor(0x12345678);
        textures &= texture.getBlending() == Texture2D.FUNC_BLEND &&
            texture.getWrappingS() == Texture2D.WRAP_CLAMP &&
            texture.getWrappingT() == Texture2D.WRAP_REPEAT && texture.getBlendColor() == 0x345678;

        Appearance look = new Appearance();
        boolean layers = look.getLayer() == 0;
        look.setLayer(-63);
        layers &= look.getLayer() == -63;
        look.setLayer(64);
        layers &= look.getLayer() == 64;
        try {
            look.setLayer(65);
            layers = false;
        } catch (IllegalArgumentException expected) {}
        try {
            look.setLayer(-64);
            layers = false;
        } catch (IllegalArgumentException expected) {}
        layers &= look.getLayer() == 64;

        Material material = new Material();
        boolean materials = !material.isVertexColorTrackingEnabled();
        material.setVertexColorTrackingEnable(true);
        materials &= material.isVertexColorTrackingEnabled();

        Light light = new Light();
        boolean lights = light.getMode() == Light.DIRECTIONAL && light.getColor() == 0xffffff &&
            light.getIntensity() == 1 && light.getConstantAttenuation() == 1 &&
            light.getLinearAttenuation() == 0 && light.getQuadraticAttenuation() == 0 &&
            light.getSpotAngle() == 45 && light.getSpotExponent() == 0;
        light.setMode(Light.SPOT);
        light.setColor(0xff102030);
        light.setIntensity(2.5f);
        light.setAttenuation(1, .5f, .25f);
        light.setSpotAngle(30);
        light.setSpotExponent(5);
        Light copy = (Light) light.duplicate();
        lights &= light.getMode() == Light.SPOT && light.getColor() == 0x102030 &&
            light.getIntensity() == 2.5f && light.getConstantAttenuation() == 1 &&
            light.getLinearAttenuation() == .5f && light.getQuadraticAttenuation() == .25f &&
            light.getSpotAngle() == 30 && light.getSpotExponent() == 5 &&
            copy.getColor() == 0x102030 && copy.getQuadraticAttenuation() == .25f &&
            copy.getSpotAngle() == 30;
        for (int bad = 0; bad < 5; bad++) {
            try {
                if (bad == 0) light.setSpotAngle(91);
                else if (bad == 1) light.setSpotAngle(-1);
                else if (bad == 2) light.setSpotExponent(129);
                else if (bad == 3) light.setAttenuation(0, 0, 0);
                else light.setAttenuation(1, -1, 1);
                lights = false;
            } catch (IllegalArgumentException expected) {}
        }
        lights &= light.getSpotAngle() == 30 && light.getLinearAttenuation() == .5f;

        KeyframeSequence frames = new KeyframeSequence(3, 2, KeyframeSequence.LINEAR);
        frames.setKeyframe(1, 50, new float[] { 1, 2 });
        frames.setRepeatMode(KeyframeSequence.LOOP);
        frames.setValidRange(1, 2);
        float[] value = new float[2];
        boolean sequences = frames.getKeyframeCount() == 3 && frames.getComponentCount() == 2 &&
            frames.getInterpolationType() == KeyframeSequence.LINEAR &&
            frames.getKeyframe(1, value) == 50 && value[0] == 1 && value[1] == 2 &&
            frames.getKeyframe(1, null) == 50 &&
            frames.getRepeatMode() == KeyframeSequence.LOOP &&
            frames.getValidRangeFirst() == 1 && frames.getValidRangeLast() == 2;

        AnimationController controller = new AnimationController();
        controller.setPosition(2, 100);
        boolean controllers = controller.getRefWorldTime() == 100;
        controller.setSpeed(2, 150);
        controllers &= controller.getRefWorldTime() == 150;

        Camera camera = new Camera();
        float[] projection = { 9, 9, 9, 9 };
        boolean cameras = camera.getProjection(projection) == Camera.GENERIC &&
            projection[0] == 9 && projection[3] == 9;
        camera.setPerspective(60, 1.5f, .5f, 100);
        cameras &= camera.getProjection(projection) == Camera.PERSPECTIVE &&
            projection[0] == 60 && projection[1] == 1.5f && projection[2] == .5f &&
            projection[3] == 100;
        camera.setParallel(4, 2, 1, 8);
        cameras &= camera.getProjection(projection) == Camera.PARALLEL &&
            projection[0] == 4 && projection[1] == 2 && projection[2] == 1 && projection[3] == 8;
        try {
            camera.getProjection(new float[3]);
            cameras = false;
        } catch (IllegalArgumentException expected) {}

        return compositing && polygons && backgrounds && textures && layers && materials &&
            lights && sequences && controllers && cameras && rendererAccessors(renderer);
    }

    private static boolean rendererAccessors(Graphics3D renderer) {
        Image target = DirectUtils.createImage(10, 10, 0);
        Graphics graphics = target.getGraphics();
        boolean unbound = renderer.getTarget() == null && !renderer.isDepthBufferEnabled() &&
            renderer.getHints() == 0;
        boolean result;
        renderer.bindTarget(graphics, false, Graphics3D.TRUE_COLOR);
        try {
            boolean bound = renderer.getTarget() == graphics && !renderer.isDepthBufferEnabled() &&
                renderer.getHints() == Graphics3D.TRUE_COLOR &&
                renderer.getViewportX() == 0 && renderer.getViewportY() == 0 &&
                renderer.getViewportWidth() == 10 && renderer.getViewportHeight() == 10 &&
                renderer.getDepthRangeNear() == 0 && renderer.getDepthRangeFar() == 1;
            renderer.setViewport(1, 2, 3, 4);
            renderer.setDepthRange(.25f, .75f);
            bound &= renderer.getViewportX() == 1 && renderer.getViewportY() == 2 &&
                renderer.getViewportWidth() == 3 && renderer.getViewportHeight() == 4 &&
                renderer.getDepthRangeNear() == .25f && renderer.getDepthRangeFar() == .75f;
            try {
                renderer.setDepthRange(1.5f, 1);
                bound = false;
            } catch (IllegalArgumentException expected) {}
            bound &= renderer.getDepthRangeFar() == .75f;
            Hashtable properties = Graphics3D.getProperties();
            Object lights = properties.get("maxLights");
            Object units = properties.get("numTextureUnits");
            Object dithering = properties.get("supportDithering");
            Object trueColor = properties.get("supportTrueColor");
            int maxViewport = ((Integer) properties.get("maxViewportWidth")).intValue();
            renderer.setViewport(0, 0, maxViewport, 1);
            bound &= renderer.getViewportWidth() == maxViewport &&
                renderer.getViewportHeight() == 1;
            try {
                renderer.setViewport(0, 0, maxViewport + 1, 1);
                bound = false;
            } catch (IllegalArgumentException expected) {}
            bound &= renderer.getViewportWidth() == maxViewport;
            renderer.setViewport(1, 2, 3, 4);
            result = unbound && bound && lights instanceof Integer &&
                ((Integer) lights).intValue() >= 1 && units instanceof Integer &&
                ((Integer) units).intValue() >= 1 && dithering instanceof Boolean &&
                Boolean.FALSE.equals(trueColor);
        } finally {
            renderer.releaseTarget();
            renderer.setDepthRange(0, 1);
        }
        return result && targetLimit(renderer);
    }

    private static boolean targetLimit(Graphics3D renderer) {
        Image large = Image.createImage(1025, 1);
        Graphics largeGraphics = large.getGraphics();
        largeGraphics.setClip(0, 0, 1, 1);
        boolean rejected = false;
        try {
            renderer.bindTarget(largeGraphics);
        } catch (IllegalArgumentException expected) {
            rejected = true;
        }
        if (renderer.getTarget() != null) renderer.releaseTarget();

        Image allowed = Image.createImage(1024, 1);
        Graphics allowedGraphics = allowed.getGraphics();
        allowedGraphics.setClip(0, 0, 1, 1);
        boolean accepted = true;
        try {
            renderer.bindTarget(allowedGraphics);
        } catch (IllegalArgumentException unexpected) {
            accepted = false;
        }
        if (renderer.getTarget() != null) renderer.releaseTarget();
        return rejected && accepted;
    }

    private static boolean graphicsStateAccessors(Graphics3D renderer, Graphics graphics,
                                                  Image target, int[] pixels) {
        Camera camera = new Camera();
        Transform pose = new Transform();
        pose.postTranslate(4, 5, 6);
        renderer.setCamera(camera, pose);
        HostileTransform hostile = new HostileTransform();
        float[] matrix = new float[16];
        boolean cameraState = renderer.getCamera(hostile) == camera;
        hostile.get(matrix);
        cameraState &= near(matrix[3], 4) && near(matrix[7], 5) && near(matrix[11], 6) &&
            hostile.retained == null;
        pose.postTranslate(1, 0, 0);
        hostile.setIdentity();
        renderer.getCamera(hostile);
        hostile.get(matrix);
        cameraState &= near(matrix[3], 4) && hostile.retained == null;
        renderer.setCamera(null, null);
        cameraState &= renderer.getCamera(null) == null;

        renderer.resetLights();
        boolean slots = renderer.getLightCount() == 0;
        // OMNI and SPOT positions are meaningful; a DIRECTIONAL light may
        // legitimately discard the translation passed to addLight.
        Light spot = new Light();
        spot.setMode(Light.SPOT);
        spot.setColor(0xff0000);
        Light omni = new Light();
        omni.setMode(Light.OMNI);
        omni.setColor(0x00ff00);
        Transform lightPose = new Transform();
        lightPose.postTranslate(7, 8, 9);
        int first = renderer.addLight(spot, lightPose);
        int second = renderer.addLight(omni, null);
        slots &= first == 0 && second == 1 && renderer.getLightCount() == 2;
        HostileTransform hostileLight = new HostileTransform();
        slots &= renderer.getLight(0, hostileLight) == spot;
        hostileLight.get(matrix);
        slots &= near(matrix[3], 7) && near(matrix[7], 8) && near(matrix[11], 9) &&
            hostileLight.retained == null;
        lightPose.postTranslate(1, 0, 0);
        hostileLight.setIdentity();
        renderer.getLight(0, hostileLight);
        hostileLight.get(matrix);
        slots &= near(matrix[3], 7) && hostileLight.retained == null;
        slots &= renderer.getLight(1, null) == omni;
        renderer.setLight(1, spot, null);
        slots &= renderer.getLightCount() == 2 && renderer.getLight(1, null) == spot;

        boolean bounds = false;
        try {
            renderer.getLight(-1, null);
        } catch (IndexOutOfBoundsException expected) {
            try {
                renderer.setLight(2, null, null);
            } catch (IndexOutOfBoundsException secondExpected) {
                bounds = true;
            }
        }
        slots &= bounds;
        renderer.setLight(0, null, null);
        slots &= renderer.getLight(0, null) == null && renderer.getLightCount() == 2;
        int third = renderer.addLight(omni, null);
        slots &= third == 2 && renderer.getLightCount() == 3;

        // Put the removed light before the contributing one: stopping at the
        // first empty slot would leave the mesh unlit.
        renderer.resetLights();
        Light removed = new Light();
        removed.setColor(0x00ff00);
        Light live = new Light();
        live.setColor(0xff0000);
        renderer.addLight(removed, null);
        renderer.addLight(live, null);
        renderer.setLight(0, null, null);
        Appearance look = new Appearance();
        Material material = new Material();
        material.setColor(Material.AMBIENT, 0);
        material.setColor(Material.DIFFUSE, 0xffffffff);
        material.setColor(Material.EMISSIVE, 0);
        material.setColor(Material.SPECULAR, 0);
        look.setMaterial(material);
        renderMesh(renderer, target, normalQuad(look, 0, 0, 1), pixels);
        boolean removedSlot = (pixels[45] & 0x00ff0000) != 0 &&
            (pixels[45] & 0x0000ff00) == 0;

        World world = new World();
        Camera worldCamera = new Camera();
        worldCamera.setTranslation(1, 2, 3);
        world.addChild(worldCamera);
        world.setActiveCamera(worldCamera);
        Light enabled = new Light();
        enabled.setColor(0xff0000);
        world.addChild(enabled);
        Light disabled = new Light();
        disabled.setColor(0x00ff00);
        disabled.setRenderingEnable(false);
        world.addChild(disabled);
        renderer.bindTarget(graphics, true, 0);
        try {
            renderer.clear(null);
            renderer.render(world);
        } finally {
            renderer.releaseTarget();
        }
        boolean worldState = renderer.getCamera(hostile) == worldCamera;
        hostile.get(matrix);
        worldState &= near(matrix[3], 1) && near(matrix[7], 2) && near(matrix[11], 3) &&
            hostile.retained == null;
        worldState &= renderer.getLightCount() == 1 && renderer.getLight(0, null) == enabled;
        boolean cameraNull = false;
        try {
            world.setActiveCamera(null);
        } catch (NullPointerException expected) {
            cameraNull = world.getActiveCamera() == worldCamera;
        }
        worldState &= cameraNull;

        renderer.resetLights();
        renderer.setCamera(new Camera(), null);
        return cameraState && slots && removedSlot && worldState;
    }

    private static boolean nodeAccessors() {
        Group node = new Group();
        node.setOrientation(90, 0, 0, 1);
        node.preRotate(90, 1, 0, 0);
        Transform composite = new Transform();
        node.getCompositeTransform(composite);
        // Turning about z first and about x second takes the x axis to the z axis.
        float[] axis = { 1, 0, 0, 0 };
        composite.transform(axis);
        boolean preRotated = near(axis[0], 0) && near(axis[1], 0) && near(axis[2], 1);

        Transform matrix = new Transform();
        matrix.set(new float[] { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 });
        matrix.transpose();
        float[] values = new float[16];
        matrix.get(values);
        float[] transposed = { 1, 5, 9, 13, 2, 6, 10, 14, 3, 7, 11, 15, 4, 8, 12, 16 };
        boolean transpose = true;
        for (int i = 0; i < 16; i++) transpose &= values[i] == transposed[i];

        Group root = new Group();
        Group a = new Group(), b = new Group();
        root.addChild(a);
        root.addChild(b);
        a.setTranslation(1, 2, 3);
        b.setTranslation(10, 0, 0);
        b.setScale(2, 2, 2);
        Transform relative = new Transform();
        float[] origin = { 0, 0, 0, 1 };
        boolean related = a.getTransformTo(b, relative);
        relative.transform(origin);
        related &= near(origin[0], -4.5f) && near(origin[1], 1) && near(origin[2], 1.5f);
        boolean unrelated = !a.getTransformTo(new Group(), new Transform());
        b.setScale(0, 1, 1);
        boolean singular = false;
        try {
            a.getTransformTo(b, new Transform());
        } catch (ArithmeticException expected) {
            singular = true;
        }
        Group singularRoot = new Group();
        singularRoot.setScale(0, 1, 1);
        Group localChild = new Group();
        localChild.setTranslation(7, 2, 3);
        singularRoot.addChild(localChild);
        boolean local = localChild.getTransformTo(singularRoot, relative);
        float[] localMatrix = new float[16];
        relative.get(localMatrix);
        local &= near(localMatrix[3], 7);

        Group equalRoot = new Group();
        EqualGroup equalLeft = new EqualGroup();
        EqualGroup equalRight = new EqualGroup();
        equalRoot.addChild(equalLeft);
        equalRoot.addChild(equalRight);
        equalLeft.setTranslation(1, 2, 3);
        boolean sibling = false;
        try {
            sibling = equalLeft.getTransformTo(equalRight, relative);
            float[] siblingOrigin = { 0, 0, 0, 1 };
            relative.transform(siblingOrigin);
            sibling &= near(siblingOrigin[0], 1) && near(siblingOrigin[1], 2) &&
                near(siblingOrigin[2], 3);
        } catch (RuntimeException failure) {
            sibling = false;
        }

        // Distinct equal nodes outside the copied set must not be confused
        // with an internal node during reference remapping.
        EqualGroup equalSource = new EqualGroup();
        EqualGroup internal = new EqualGroup();
        EqualGroup external = new EqualGroup();
        EqualGroup aligned = new EqualGroup();
        equalSource.addChild(internal);
        equalSource.addChild(aligned);
        internal.setUserID(41);
        aligned.setUserID(42);
        aligned.setAlignment(internal, Node.Z_AXIS, external, Node.Y_AXIS);
        Group equalCopy = (Group) equalSource.duplicate();
        Node copiedAligned = (Node) equalCopy.find(42);
        boolean identityMap = copiedAligned != null && equalCopy.find(41) != null &&
            equalCopy.find(41) != internal &&
            copiedAligned.getAlignmentReference(Node.Z_AXIS) == equalCopy.find(41) &&
            copiedAligned.getAlignmentReference(Node.Y_AXIS) == external &&
            aligned.getAlignmentReference(Node.Z_AXIS) == internal &&
            aligned.getAlignmentReference(Node.Y_AXIS) == external;
        HostileGroup hostileGroup = new HostileGroup();
        hostileGroup.addChild(new Group());
        Group hostileCopy = (Group) hostileGroup.duplicate();
        boolean copyIdentity = !hostileGroup.childRead && hostileCopy.getChildCount() == 1;

        Camera camera = new Camera();
        camera.setScope(6);
        camera.setAlphaFactor(.5f);
        boolean factors = camera.getScope() == 6 && camera.getAlphaFactor() == .5f &&
            ((Camera) camera.duplicate()).getScope() == 6;
        try {
            camera.setAlphaFactor(1.5f);
            factors = false;
        } catch (IllegalArgumentException expected) {}
        Mesh mesh = quad(0, new Appearance());
        mesh.setScope(8);
        factors &= mesh.getScope() == 8;
        Sprite3D sprite = new Sprite3D(true, new Image2D(Image2D.RGB, 1, 1, new byte[3]), null);
        Group zReference = new Group();
        sprite.setAlignment(zReference, Node.Z_AXIS, null, Node.ORIGIN);
        boolean alignment = sprite.getAlignmentReference(Node.Z_AXIS) == zReference &&
            sprite.getAlignmentTarget(Node.Z_AXIS) == Node.Z_AXIS &&
            sprite.getAlignmentReference(Node.Y_AXIS) == null &&
            sprite.getAlignmentTarget(Node.Y_AXIS) == Node.ORIGIN;
        try {
            sprite.getAlignmentTarget(Node.X_AXIS);
            alignment = false;
        } catch (IllegalArgumentException expected) {}
        try {
            sprite.setAlignment(sprite, Node.Z_AXIS, null, Node.NONE);
            alignment = false;
        } catch (IllegalArgumentException expected) {}

        Object tag = new Object();
        mesh.setUserObject(tag);
        Mesh duplicate = (Mesh) mesh.duplicate();
        Object3D[] references = new Object3D[3];
        boolean objects = mesh.getUserObject() == tag && duplicate.getUserObject() == tag &&
            mesh.getReferences(null) == 3 && mesh.getReferences(references) == 3 &&
            references[0] == mesh.getVertexBuffer() && references[1] == mesh.getIndexBuffer(0) &&
            references[2] == mesh.getAppearance(0);
        try {
            mesh.getReferences(new Object3D[2]);
            objects = false;
        } catch (IllegalArgumentException expected) {}
        return preRotated && transpose && related && unrelated && singular && local && sibling &&
            identityMap && copyIdentity && factors && alignment && objects;
    }

    private static boolean vertexAccessors() {
        VertexArray positions = new VertexArray(2, 3, 1);
        positions.set(0, 2, new byte[] { 1, -2, 3, -128, 127, 0 });
        VertexArray wide = new VertexArray(2, 2, 2);
        wide.set(0, 2, new short[] { 300, -300, 32767, -32768 });
        byte[] bytes = new byte[6];
        short[] shorts = new short[4];
        positions.get(0, 2, bytes);
        wide.get(0, 2, shorts);
        boolean arrays = bytes[0] == 1 && bytes[1] == -2 && bytes[3] == -128 && bytes[4] == 127 &&
            shorts[0] == 300 && shorts[1] == -300 && shorts[2] == 32767 && shorts[3] == -32768;
        byte[] second = new byte[3];
        positions.get(1, 1, second);
        arrays &= second[0] == -128 && second[1] == 127 && second[2] == 0;
        try {
            positions.get(0, 2, shorts);
            arrays = false;
        } catch (IllegalStateException expected) {}
        try {
            wide.get(0, 2, new short[3]);
            arrays = false;
        } catch (IllegalArgumentException expected) {}
        try {
            positions.get(1, 2, bytes);
            arrays = false;
        } catch (IndexOutOfBoundsException expected) {}

        VertexBuffer buffer = new VertexBuffer();
        VertexArray coordinates = new VertexArray(2, 2, 2);
        buffer.setPositions(positions, .5f, new float[] { 1, 2, 3 });
        buffer.setTexCoords(1, coordinates, 2, new float[] { 4, 5 });
        buffer.setDefaultColor(0x80112233);
        float[] scaleBias = new float[4];
        boolean buffers = buffer.getPositions(scaleBias) == positions && scaleBias[0] == .5f &&
            scaleBias[1] == 1 && scaleBias[2] == 2 && scaleBias[3] == 3 &&
            buffer.getTexCoords(1, scaleBias) == coordinates && scaleBias[0] == 2 &&
            scaleBias[1] == 4 && scaleBias[2] == 5 && buffer.getTexCoords(0, null) == null &&
            buffer.getDefaultColor() == 0x80112233 && buffer.getColors() == null &&
            buffer.getNormals() == null;
        try {
            buffer.getPositions(new float[3]);
            buffers = false;
        } catch (IllegalArgumentException expected) {}
        try {
            buffer.setColors(wide);
            buffers = false;
        } catch (IllegalArgumentException expected) {}
        try {
            buffer.setColors(new VertexArray(2, 2, 1));
            buffers = false;
        } catch (IllegalArgumentException expected) {}
        try {
            buffer.setColors(new VertexArray(3, 3, 1));
            buffers = false;
        } catch (IllegalArgumentException expected) {}
        VertexArray colors = new VertexArray(2, 4, 1);
        buffer.setColors(colors);
        buffer.setColors(new VertexArray(2, 3, 1));
        buffer.setColors(null);
        buffers &= buffer.getColors() == null;

        MorphingMesh morph = new MorphingMesh(buffer, new VertexBuffer[] { buffer },
            new TriangleStripArray(0, new int[] { 3 }), new Appearance());
        SkinnedMesh skin = new SkinnedMesh(buffer, new TriangleStripArray(0, new int[] { 3 }),
            new Appearance(), new Group());
        // The inherited accessor must resolve through the subclasses.
        boolean meshes = morph.getIndexBuffer(0) == ((Mesh) morph).getIndexBuffer(0) &&
            skin.getIndexBuffer(0) instanceof TriangleStripArray;
        return arrays && buffers && meshes;
    }

    private static boolean picking() {
        Group source = new Group();
        if (!source.isPickingEnabled()) return false;
        source.setPickingEnable(false);
        Group duplicate = (Group) source.duplicate();
        source.setPickingEnable(true);
        return source.isPickingEnabled() && !duplicate.isPickingEnabled() &&
            duplicate.isRenderingEnabled();
    }

    private static boolean sprite(Graphics3D renderer, int[] pixels) {
        int red = 0xffff0000, green = 0xff00ff00, blue = 0x400000ff;
        int cyan = 0xff00ffff, yellow = 0xffffff00;
        int[] source = { red, cyan, 0x80ffffff, yellow, 0, green };
        Image2D image = new Image2D(Image2D.RGBA, Image.createRGBImage(source, 3, 2, true));
        Appearance look = new Appearance();
        CompositingMode blend = new CompositingMode();
        blend.setAlphaThreshold(1);
        blend.setAlphaWriteEnable(false);
        look.setCompositingMode(blend);
        PolygonMode polygon = new PolygonMode();
        polygon.setCulling(PolygonMode.CULL_FRONT);
        look.setPolygonMode(polygon);
        // Unit 1 is intentionally ignored for sprites; keep it a valid texture
        // because the 3x2 sprite image itself is not a power of two.
        look.setTexture(1, new Texture2D(new Image2D(Image2D.RGBA, 1, 1,
            new byte[] { 0, 0, 0, -1 })));
        Sprite3D scaled = new Sprite3D(true, image, look);
        scaled.setCrop(-1, -1, -4, -3);
        Group scene = new Group();
        // The turned sprite projects to 8 by 6 pixels at distance 2 in a 90-degree viewport.
        scaled.setOrientation(90, 0, 1, 0);
        scaled.setScale(3.2f, 2.4f, 1);
        scene.addChild(scaled);
        Camera camera = new Camera();
        camera.setPerspective(90, 1, 1, 9);
        Transform cameraPose = new Transform();
        cameraPose.postTranslate(0, 0, 2);
        Transform far = new Transform();
        far.postTranslate(0, 0, -1);
        far.postScale(3, 3, 1);

        Image target = DirectUtils.createImage(10, 10, 0x40000000);
        renderer.bindTarget(target.getGraphics());
        try {
            renderer.setCamera(camera, cameraPose);
            renderer.render(scene, null);
            renderer.render(quad(blue, new Appearance()), far);
        } finally {
            renderer.releaseTarget();
        }
        target.getRGB(pixels, 0, 10, 0, 0, 10, 10);
        int dimRed = 0x40ff0000, dimGreen = 0x4000ff00;
        int dimCyan = 0x4000ffff, dimYellow = 0x40ffff00;
        int[][] visible = {
            { dimGreen, dimGreen, blue, blue, dimYellow, dimYellow },
            { dimGreen, dimGreen, blue, blue, dimYellow, dimYellow },
            { blue, blue, dimCyan, dimCyan, dimRed, dimRed },
            { blue, blue, dimCyan, dimCyan, dimRed, dimRed },
        };
        for (int row = 0; row < 10; row++) {
            for (int col = 0; col < 10; col++) {
                int expected = row >= 2 && row < 6 && col >= 1 && col < 7 ?
                    visible[row - 2][col - 1] : blue;
                if (pixels[row * 10 + col] != expected) return false;
            }
        }

        Sprite3D unscaled = new Sprite3D(false, image, look);
        blend.setAlphaWriteEnable(true);
        Transform pose = new Transform();
        scaled.getCompositeTransform(pose);
        renderer.bindTarget(target.getGraphics());
        try {
            renderer.clear(null);
            renderer.render(unscaled, pose);
        } finally {
            renderer.releaseTarget();
        }
        target.getRGB(pixels, 0, 10, 0, 0, 10, 10);
        return pixels[43] == 0 && pixels[44] == red && pixels[45] == cyan &&
            pixels[46] == 0 && pixels[54] == yellow && pixels[55] == 0 &&
            pixels[56] == green && pixels[57] == 0 && pixels[64] == 0;
    }

    private static boolean implicitIndices(Graphics3D renderer, int[] pixels) {
        VertexArray positions = new VertexArray(9, 3, 1);
        positions.set(0, 9, new byte[] {
            0, 0, 0,
            -9, 6, 0, -9, -6, 0, -3, 6, 0, -3, -6, 0,
             3, 6, 0,  3, -6, 0,  9, 6, 0,  9, -6, 0
        });
        VertexBuffer vertices = new VertexBuffer();
        vertices.setPositions(positions, .1f, null);
        vertices.setDefaultColor(0xff00ff00);
        TriangleStripArray strips = new TriangleStripArray(1, new int[] { 4, 4 });
        Image target = DirectUtils.createImage(10, 10, 0);
        renderMesh(renderer, target, new Mesh(vertices, strips, new Appearance()), pixels);
        if (pixels[51] != 0xff00ff00 || pixels[58] != 0xff00ff00 || pixels[55] != 0) {
            return false;
        }
        new TriangleStripArray(65532, new int[] { 3 });
        try {
            new TriangleStripArray(65533, new int[] { 3 });
            return false;
        } catch (IndexOutOfBoundsException expected) {}
        try {
            new TriangleStripArray(0, new int[] { 3, Integer.MAX_VALUE });
            return false;
        } catch (IndexOutOfBoundsException expected) {}
        try {
            new TriangleStripArray(0, new int[] { 2 });
            return false;
        } catch (IllegalArgumentException expected) {
            return true;
        }
    }

    private static boolean skinning(Graphics3D renderer, int[] pixels) {
        VertexArray positions = new VertexArray(4, 3, 1);
        positions.set(0, 4, new byte[] { -8, 4, 0, -8, -4, 0, -4, 4, 0, -4, -4, 0 });
        VertexBuffer vertices = new VertexBuffer();
        vertices.setPositions(positions, .1f, null);
        vertices.setDefaultColor(0xff00ff00);
        Group skeleton = new Group();
        Group firstBone = new Group();
        Group secondBone = new Group();
        skeleton.addChild(firstBone);
        skeleton.addChild(secondBone);
        SkinnedMesh mesh = new SkinnedMesh(vertices, strip(), new Appearance(), skeleton);
        mesh.addTransform(firstBone, 1, 0, 4);
        mesh.addTransform(secondBone, 3, 0, 4);

        Image target = DirectUtils.createImage(10, 10, 0);
        renderMesh(renderer, target, mesh, pixels);
        boolean atRest = pixels[51] == 0xff00ff00 && pixels[56] == 0;

        secondBone.setTranslation(1.2f, 0, 0);
        renderMesh(renderer, target, mesh, pixels);
        return skeleton.getParent() == mesh && atRest &&
            pixels[51] == 0 && pixels[56] == 0xff00ff00;
    }

    private static boolean skinningTopN() {
        VertexArray positions = new VertexArray(4, 3, 1);
        positions.set(0, 4, new byte[] { -1, 1, 0, -1, -1, 0, 1, 1, 0, 1, -1, 0 });
        VertexBuffer buffer = new VertexBuffer();
        buffer.setPositions(positions, .1f, null);
        buffer.setDefaultColor(0xffffffff);
        Appearance look = new Appearance();
        PolygonMode polygon = new PolygonMode();
        polygon.setCulling(PolygonMode.CULL_NONE);
        look.setPolygonMode(polygon);
        Group skeleton = new Group();
        Group[] bones = new Group[5];
        for (int i = 0; i < bones.length; i++) {
            bones[i] = new Group();
            skeleton.addChild(bones[i]);
        }
        SkinnedMesh mesh = new SkinnedMesh(buffer, strip(), look, skeleton);
        int[] raw = { 8, 4, 3, 2, 1 };
        for (int i = 0; i < raw.length; i++) {
            mesh.addTransform(bones[i], raw[i], 0, 4);
        }
        Group root = new Group();
        root.addChild(mesh);

        int[] indices = new int[6];
        float[] weights = new float[6];
        indices[4] = 77;
        indices[5] = 88;
        weights[4] = -1;
        weights[5] = -2;
        boolean top = mesh.getBoneVertices(bones[0], indices, weights) == 4 &&
            near(weights[0], 8f / 17) && indices[0] == 0 && indices[1] == 1 &&
            indices[2] == 2 && indices[3] == 3 && indices[4] == 77 &&
            indices[5] == 88 && weights[4] == -1 && weights[5] == -2;
        top &= mesh.getBoneVertices(bones[0], null, weights) == 4 &&
            weights[4] == -1;
        top &= mesh.getBoneVertices(bones[0], indices, null) == 4;
        top &= mesh.getBoneVertices(bones[1], indices, weights) == 4 &&
            near(weights[0], 4f / 17);
        top &= mesh.getBoneVertices(bones[2], indices, weights) == 4 &&
            near(weights[0], 3f / 17);
        top &= mesh.getBoneVertices(bones[3], indices, weights) == 4 &&
            near(weights[0], 2f / 17);
        top &= mesh.getBoneVertices(bones[4], null, null) == 0;

        boolean rest = root.pick(-1, 0, 0, 3, 0, 0, -1, null);
        bones[4].setTranslation(3, 0, 0);
        boolean dropped = root.pick(-1, 0, 0, 3, 0, 0, -1, null) &&
            !root.pick(-1, .75f, 0, 3, 0, 0, -1, null);
        bones[4].setTranslation(0, 0, 0);
        mesh.addTransform(bones[4], 4, 0, 4);
        boolean promoted = mesh.getBoneVertices(bones[3], null, null) == 0;
        promoted &= mesh.getBoneVertices(bones[0], indices, weights) == 4 &&
            near(weights[0], .4f);
        promoted &= mesh.getBoneVertices(bones[1], indices, weights) == 4 &&
            near(weights[0], .2f);
        promoted &= mesh.getBoneVertices(bones[2], indices, weights) == 4 &&
            near(weights[0], .15f);
        promoted &= mesh.getBoneVertices(bones[4], indices, weights) == 4 &&
            near(weights[0], .25f);
        bones[4].setTranslation(3, 0, 0);
        boolean moved = !root.pick(-1, 0, 0, 3, 0, 0, -1, null) &&
            root.pick(-1, .75f, 0, 3, 0, 0, -1, null);
        bones[4].setTranslation(0, 0, 0);

        VertexBuffer shortBuffer = new VertexBuffer();
        shortBuffer.setPositions(morphQuad(), 1, null);
        shortBuffer.setDefaultColor(0xffffffff);
        Group shortSkeleton = new Group();
        Group[] shortBones = new Group[5];
        for (int i = 0; i < shortBones.length; i++) {
            shortBones[i] = new Group();
            shortSkeleton.addChild(shortBones[i]);
        }
        SkinnedMesh shortMesh = new SkinnedMesh(shortBuffer, strip(), look, shortSkeleton);
        for (int i = 0; i < raw.length; i++) {
            shortMesh.addTransform(shortBones[i], raw[i], 0, 5);
        }
        Group shortRoot = new Group();
        shortRoot.addChild(shortMesh);
        boolean droppedRange = shortMesh.getBoneVertices(shortBones[4], null, null) == 0;
        boolean rangeDeferred = false;
        try {
            shortRoot.pick(-1, 0, 0, 3, 0, 0, -1, null);
        } catch (IllegalStateException expected) {
            rangeDeferred = true;
        }

        Group tieSkeleton = new Group();
        Group[] tieBones = new Group[5];
        for (int i = 0; i < tieBones.length; i++) {
            tieBones[i] = new Group();
            tieSkeleton.addChild(tieBones[i]);
        }
        SkinnedMesh tieMesh = new SkinnedMesh(shortBuffer, strip(), look, tieSkeleton);
        for (int i = 0; i < tieBones.length; i++) {
            tieMesh.addTransform(tieBones[i], 1, 0, 4);
        }
        int tieMask = activeBones(tieMesh, tieBones);
        int active = 0;
        for (int i = 0; i < tieBones.length; i++) {
            if ((tieMask & 1 << i) != 0) active++;
        }
        // Duplicate the equal weights; the same deterministic choice must survive.
        for (int i = 0; i < tieBones.length; i++) {
            tieMesh.addTransform(tieBones[i], 1, 0, 4);
        }
        boolean tie = active == 4 && tieMask == activeBones(tieMesh, tieBones);

        return top && rest && dropped && promoted && moved &&
            droppedRange && rangeDeferred && tie;
    }

    private static int activeBones(SkinnedMesh mesh, Group[] bones) {
        int mask = 0;
        for (int i = 0; i < bones.length; i++) {
            if (mesh.getBoneVertices(bones[i], null, null) > 0) mask |= 1 << i;
        }
        return mask;
    }

    private static boolean skinningParentage() {
        VertexBuffer buffer = new VertexBuffer();
        buffer.setPositions(morphQuad(), 1, null);
        buffer.setDefaultColor(0xffffffff);
        Appearance look = new Appearance();
        PolygonMode polygon = new PolygonMode();
        polygon.setCulling(PolygonMode.CULL_NONE);
        look.setPolygonMode(polygon);
        Group skeleton = new Group();
        Group middle = new Group();
        Group dropped = new Group();
        middle.addChild(dropped);
        skeleton.addChild(middle);
        Group[] bones = new Group[4];
        for (int i = 0; i < bones.length; i++) {
            bones[i] = new Group();
            skeleton.addChild(bones[i]);
        }
        SkinnedMesh mesh = new SkinnedMesh(buffer, strip(), look, skeleton);
        mesh.addTransform(dropped, 1, 0, 4);
        int[] raw = { 8, 4, 3, 2 };
        for (int i = 0; i < raw.length; i++) {
            mesh.addTransform(bones[i], raw[i], 0, 4);
        }
        Group root = new Group();
        root.addChild(mesh);

        boolean droppedWeight = mesh.getBoneVertices(dropped, null, null) == 0;
        boolean protectedRemoval = false;
        try {
            skeleton.removeChild(middle);
        } catch (IllegalArgumentException expected) {
            protectedRemoval = true;
        }
        boolean unchanged = middle.getParent() == skeleton &&
            dropped.getParent() == middle && skeleton.getParent() == mesh;

        Group unused = new Group();
        skeleton.addChild(unused);
        skeleton.removeChild(unused);
        boolean unusedRemoved = unused.getParent() == null;

        root.removeChild(mesh);
        boolean branchRemoved = mesh.getParent() == null && skeleton.getParent() == mesh;

        EqualGroup equalChild = new EqualGroup();
        EqualGroup equalNeighbor = new EqualGroup();
        skeleton.addChild(equalChild);
        skeleton.removeChild(equalNeighbor);
        boolean identity = equalChild.getParent() == skeleton &&
            equalNeighbor.getParent() == null;
        skeleton.removeChild(equalChild);
        identity &= equalChild.getParent() == null;

        return droppedWeight && protectedRemoval && unchanged &&
            unusedRemoved && branchRemoved && identity;
    }

    private static boolean threading() {
        final Graphics3D renderer = Graphics3D.getInstance();
        if (renderer.getTarget() != null) renderer.releaseTarget();

        Image firstImage = DirectUtils.createImage(10, 10, 0);
        Graphics first = firstImage.getGraphics();
        final Graphics competing = DirectUtils.createImage(1, 1, 0).getGraphics();
        renderer.bindTarget(first);
        final Object busyGate = new Object();
        final boolean[] busyTerminal = { false };
        final boolean[] occupied = { false };
        Thread contender = new Thread() {
            public void run() {
                boolean rejected = false;
                try {
                    renderer.bindTarget(competing);
                } catch (IllegalStateException expected) {
                    rejected = true;
                }
                synchronized (busyGate) {
                    occupied[0] = rejected;
                    busyTerminal[0] = true;
                    busyGate.notifyAll();
                }
            }
        };
        boolean firstUsable = false;
        synchronized (competing) {
            contender.start();
            synchronized (busyGate) {
                long deadline = System.currentTimeMillis() + 2000;
                while (!busyTerminal[0]) {
                    long remaining = deadline - System.currentTimeMillis();
                    if (remaining <= 0) break;
                    try {
                        busyGate.wait(remaining);
                    } catch (InterruptedException interrupted) {
                        break;
                    }
                }
            }
            firstUsable = busyTerminal[0] && occupied[0] &&
                renderer.getTarget() == first;
        }
        try {
            contender.join();
        } catch (InterruptedException interrupted) {}
        renderer.clear(null);
        renderer.releaseTarget();

        final Group parentA = new Group();
        final Group parentB = new Group();
        final Group child = new Group();
        final boolean[] go = { false };
        final boolean[] wonA = { false };
        final boolean[] wonB = { false };
        final Object gate = new Object();
        Thread addA = new Thread() {
            public void run() {
                awaitStart(gate, go);
                try {
                    parentA.addChild(child);
                    wonA[0] = true;
                } catch (IllegalArgumentException expected) {}
            }
        };
        Thread addB = new Thread() {
            public void run() {
                awaitStart(gate, go);
                try {
                    parentB.addChild(child);
                    wonB[0] = true;
                } catch (IllegalArgumentException expected) {}
            }
        };
        addA.start();
        addB.start();
        synchronized (gate) {
            go[0] = true;
            gate.notifyAll();
        }
        try {
            addA.join();
            addB.join();
        } catch (InterruptedException interrupted) {}
        Group winner = wonA[0] ? parentA : parentB;
        Group loser = wonA[0] ? parentB : parentA;
        boolean contest = (wonA[0] ^ wonB[0]) && child.getParent() == winner &&
            winner.getChildCount() == 1 && winner.getChild(0) == child &&
            loser.getChildCount() == 0;

        final Group root = new Group();
        final Group removedA = new Group();
        final Group removedB = new Group();
        final Group survivor = new Group();
        root.addChild(removedA);
        root.addChild(removedB);
        root.addChild(survivor);
        final boolean[] go2 = { false };
        final boolean[] removeA = { false };
        final boolean[] removeB = { false };
        final Object gate2 = new Object();
        Thread takeA = new Thread() {
            public void run() {
                awaitStart(gate2, go2);
                try {
                    root.removeChild(removedA);
                    removeA[0] = true;
                } catch (RuntimeException expected) {}
            }
        };
        Thread takeB = new Thread() {
            public void run() {
                awaitStart(gate2, go2);
                try {
                    root.removeChild(removedB);
                    removeB[0] = true;
                } catch (RuntimeException expected) {}
            }
        };
        takeA.start();
        takeB.start();
        synchronized (gate2) {
            go2[0] = true;
            gate2.notifyAll();
        }
        try {
            takeA.join();
            takeB.join();
        } catch (InterruptedException interrupted) {}
        boolean removals = removeA[0] && removeB[0] &&
            root.getChildCount() == 1 && root.getChild(0) == survivor &&
            survivor.getParent() == root && removedA.getParent() == null &&
            removedB.getParent() == null;

        Image renderImage = DirectUtils.createImage(10, 10, 0);
        Graphics renderGraphics = renderImage.getGraphics();
        renderer.bindTarget(renderGraphics);
        renderer.setCamera(new Camera(), null);
        final Mesh red = quad(0xffff0000, new Appearance());
        final Mesh green = quad(0xff00ff00, new Appearance());
        final Transform redPose = new Transform();
        redPose.set(new float[] { .5f, 0, 0, -.5f, 0, .5f, 0, 0,
                                  0, 0, 1, 0, 0, 0, 0, 1 });
        final Transform greenPose = new Transform();
        greenPose.set(new float[] { .5f, 0, 0, .5f, 0, .5f, 0, 0,
                                    0, 0, 1, 0, 0, 0, 0, 1 });
        final boolean[] go3 = { false };
        final boolean[] renderedRed = { false };
        final boolean[] renderedGreen = { false };
        final Object gate3 = new Object();
        Thread drawRed = new Thread() {
            public void run() {
                awaitStart(gate3, go3);
                try {
                    renderer.render(red, redPose);
                    renderedRed[0] = true;
                } catch (RuntimeException failed) {}
            }
        };
        Thread drawGreen = new Thread() {
            public void run() {
                awaitStart(gate3, go3);
                try {
                    renderer.render(green, greenPose);
                    renderedGreen[0] = true;
                } catch (RuntimeException failed) {}
            }
        };
        drawRed.start();
        drawGreen.start();
        synchronized (gate3) {
            go3[0] = true;
            gate3.notifyAll();
        }
        try {
            drawRed.join();
            drawGreen.join();
        } catch (InterruptedException interrupted) {}
        boolean targetKept = renderer.getTarget() == renderGraphics;
        renderer.releaseTarget();
        int[] renderPixels = new int[100];
        renderImage.getRGB(renderPixels, 0, 10, 0, 0, 10, 10);
        int left = renderPixels[5 * 10 + 2], right = renderPixels[5 * 10 + 8];
        boolean regions = left == rgb565(0xffff0000) &&
            right == rgb565(0xff00ff00);
        boolean concurrentRender = renderedRed[0] && renderedGreen[0] &&
            targetKept && regions;

        return firstUsable && contest && removals && concurrentRender;
    }

    private static void awaitStart(Object gate, boolean[] go) {
        synchronized (gate) {
            long deadline = System.currentTimeMillis() + 2000;
            while (!go[0]) {
                long remaining = deadline - System.currentTimeMillis();
                if (remaining <= 0) return;
                try {
                    gate.wait(remaining);
                } catch (InterruptedException interrupted) {
                    return;
                }
            }
        }
    }

    private static void renderMesh(Graphics3D renderer, Image target, Mesh mesh, int[] pixels) {
        renderMesh(renderer, target, mesh, null, pixels);
    }

    private static void renderMesh(Graphics3D renderer, Image target, Mesh mesh, Transform placement,
                                   int[] pixels) {
        renderer.bindTarget(target.getGraphics());
        try {
            renderer.clear(null);
            renderer.setCamera(new Camera(), null);
            renderer.render(mesh, placement);
        } finally {
            renderer.releaseTarget();
        }
        target.getRGB(pixels, 0, 10, 0, 0, 10, 10);
    }

    private static boolean morphing(Graphics3D renderer, int[] pixels) {
        VertexArray basePositions = new VertexArray(4, 3, 1);
        basePositions.set(0, 4, new byte[] { -8, 4, 0, -8, -4, 0, -4, 4, 0, -4, -4, 0 });
        VertexArray targetPositions = new VertexArray(4, 3, 1);
        targetPositions.set(0, 4, new byte[] { 10, 4, 0, 10, -4, 0, 14, 4, 0, 14, -4, 0 });
        VertexBuffer base = new VertexBuffer();
        base.setPositions(basePositions, .1f, null);
        base.setDefaultColor(0xff00ff00);
        VertexBuffer destination = new VertexBuffer();
        destination.setPositions(targetPositions, 1, null);
        MorphingMesh mesh = new MorphingMesh(base, new VertexBuffer[] { destination },
                                            strip(), new Appearance());

        Image target = DirectUtils.createImage(10, 10, 0);
        renderMesh(renderer, target, mesh, pixels);
        boolean atRest = pixels[51] == 0xff00ff00 && pixels[56] == 0;

        mesh.setWeights(new float[] { .5f });
        renderMesh(renderer, target, mesh, pixels);
        return atRest && pixels[51] == 0 && pixels[56] == rgb565(0xff80ff80);
    }

    private static VertexArray morphQuad() {
        VertexArray positions = new VertexArray(4, 3, 1);
        positions.set(0, 4, new byte[] { -1, 1, 0, -1, -1, 0, 1, 1, 0, 1, -1, 0 });
        return positions;
    }

    // Morphing covers texture coordinates and colors as well as positions.
    // Raw target values are blended before the base scale/bias and the full
    // texture matrix; a three-component color implies alpha 255.
    private static boolean morphAttributes(Graphics3D renderer, int[] pixels) {
        Image target = DirectUtils.createImage(10, 10, 0);
        VertexArray quad = morphQuad();
        VertexArray zero2 = new VertexArray(4, 2, 1);
        zero2.set(0, 4, new byte[] { 0, 0, 0, 0, 0, 0, 0, 0 });
        VertexArray one2 = new VertexArray(4, 2, 1);
        one2.set(0, 4, new byte[] { 1, 1, 1, 1, 1, 1, 1, 1 });
        VertexArray two2 = new VertexArray(4, 2, 1);
        two2.set(0, 4, new byte[] { 2, 2, 2, 2, 2, 2, 2, 2 });
        VertexBuffer base = new VertexBuffer();
        base.setPositions(quad, 1, null);
        base.setDefaultColor(0xffffffff);
        base.setTexCoords(0, zero2, 1, null);
        VertexBuffer destination = new VertexBuffer();
        destination.setPositions(quad, 1, null);
        destination.setDefaultColor(0xffffffff);
        destination.setTexCoords(0, one2, 0, null);
        Appearance look = new Appearance();
        PolygonMode polygon = new PolygonMode();
        polygon.setCulling(PolygonMode.CULL_NONE);
        look.setPolygonMode(polygon);
        Texture2D texture = new Texture2D(row(0xffff0000, 0xff00ff00,
                                              0xff0000ff, 0xffffffff));
        texture.setFiltering(Texture2D.FILTER_BASE_LEVEL, Texture2D.FILTER_NEAREST);
        texture.setWrapping(Texture2D.WRAP_CLAMP, Texture2D.WRAP_CLAMP);
        texture.setBlending(Texture2D.FUNC_REPLACE);
        look.setTexture(0, texture);
        MorphingMesh mesh = new MorphingMesh(base, new VertexBuffer[] { destination },
                                            strip(), look);

        mesh.setWeights(new float[] { 3f / 8 });
        renderMesh(renderer, target, mesh, pixels);
        boolean fraction = pixels[45] == rgb565(0xff00ff00);

        // The base scale and bias apply after the raw blend; the target scale
        // is ignored. At s + .25 the 3/8 coordinate is .625 (blue); omitting
        // the bias leaves .375 (green).
        base.setTexCoords(0, zero2, 1, new float[] { .25f, 0 });
        destination.setTexCoords(0, one2, 0, null);
        renderMesh(renderer, target, mesh, pixels);
        boolean baseScale = pixels[45] == rgb565(0xff0000ff);

        // Unit 1 morphs its own raw coordinates and replaces unit 0. A raw
        // target of 2 at weight 3/8 gives .75 (white), distinct from unit 0.
        base.setTexCoords(0, zero2, 1, null);
        base.setTexCoords(1, zero2, 1, null);
        destination.setTexCoords(1, two2, 0, null);
        texture.setImage(row(0xffff0000, 0xff00ff00, 0xff0000ff, 0xffffffff));
        Texture2D second = new Texture2D(row(0xffff0000, 0xff00ff00,
                                             0xff0000ff, 0xffffffff));
        second.setFiltering(Texture2D.FILTER_BASE_LEVEL, Texture2D.FILTER_NEAREST);
        second.setWrapping(Texture2D.WRAP_CLAMP, Texture2D.WRAP_CLAMP);
        second.setBlending(Texture2D.FUNC_REPLACE);
        look.setTexture(1, second);
        mesh.setWeights(new float[] { 3f / 8 });
        renderMesh(renderer, target, mesh, pixels);
        boolean twoUnits = pixels[45] == rgb565(0xffffffff);

        // Without perspective correction the Java pass stores u/q and v/q.
        // At 3/4 with q = 1 + s the coordinate .4286 selects the green texel;
        // leaving u undivided would select the fourth (white) texel.
        look.setTexture(1, null);
        destination.setTexCoords(1, null, 1, null);
        texture.setImage(row(0xffff0000, 0xff00ff00, 0xff0000ff, 0xffffffff));
        Transform projective = new Transform();
        projective.set(new float[] { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 1, 0, 0, 1 });
        texture.setTransform(projective);
        polygon.setPerspectiveCorrectionEnable(false);
        mesh.setWeights(new float[] { .75f });
        renderMesh(renderer, target, mesh, pixels);
        boolean affineQ = pixels[45] == rgb565(0xff00ff00);

        // The third raw coordinate is morphed and scaled by the base too; the
        // texture matrix maps r to s. r = 8 * 1/8 * .375 = .375.
        VertexArray zero3 = new VertexArray(4, 3, 1);
        zero3.set(0, 4, new byte[] { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 });
        VertexArray far3 = new VertexArray(4, 3, 1);
        far3.set(0, 4, new byte[] { 0, 0, 8, 0, 0, 8, 0, 0, 8, 0, 0, 8 });
        base.setTexCoords(0, zero3, .375f, new float[] { 0, 0, 0 });
        destination.setTexCoords(0, far3, 100, null);
        Transform rMap = new Transform();
        rMap.set(new float[] { 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 });
        texture.setTransform(rMap);
        mesh.setWeights(new float[] { 1f / 8 });
        renderMesh(renderer, target, mesh, pixels);
        boolean third = pixels[45] == rgb565(0xff00ff00);

        // Perspective correction keeps morphed S and Q separate until the
        // fragment: at x=.1, S=1.1 and q=2.1 give .524 (blue). Pre-divided
        // vertices would interpolate to .367 (green). The same homogeneous
        // coordinates give S=9/17 and T=4/17 on a 3D pick without depending on
        // the polygon mode.
        VertexArray uvBase = new VertexArray(4, 2, 1);
        uvBase.set(0, 4, new byte[] { 0, 0, 0, 0, 0, 0, 0, 0 });
        VertexArray uvTarget = new VertexArray(4, 2, 1);
        uvTarget.set(0, 4, new byte[] { 0, 1, 0, 1, 4, 1, 4, 1 });
        VertexBuffer uvBaseBuffer = new VertexBuffer();
        uvBaseBuffer.setPositions(morphQuad(), 1, null);
        uvBaseBuffer.setDefaultColor(0xffffffff);
        uvBaseBuffer.setTexCoords(0, uvBase, 1, null);
        VertexBuffer uvTargetBuffer = new VertexBuffer();
        uvTargetBuffer.setPositions(morphQuad(), 1, null);
        uvTargetBuffer.setDefaultColor(0xffffffff);
        uvTargetBuffer.setTexCoords(0, uvTarget, 1, null);
        Appearance uvLook = new Appearance();
        PolygonMode uvPolygon = new PolygonMode();
        uvPolygon.setCulling(PolygonMode.CULL_NONE);
        uvPolygon.setPerspectiveCorrectionEnable(true);
        uvLook.setPolygonMode(uvPolygon);
        Texture2D uvTexture = new Texture2D(row(0xffff0000, 0xff00ff00,
                                                0xff0000ff, 0xffffffff));
        uvTexture.setFiltering(Texture2D.FILTER_BASE_LEVEL, Texture2D.FILTER_NEAREST);
        uvTexture.setWrapping(Texture2D.WRAP_CLAMP, Texture2D.WRAP_CLAMP);
        uvTexture.setBlending(Texture2D.FUNC_REPLACE);
        Transform uvProjection = new Transform();
        uvProjection.set(new float[] { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 1, 0, 0, 1 });
        uvTexture.setTransform(uvProjection);
        uvLook.setTexture(0, uvTexture);
        MorphingMesh uvMesh = new MorphingMesh(uvBaseBuffer,
            new VertexBuffer[] { uvTargetBuffer }, strip(), uvLook);
        uvMesh.setWeights(new float[] { .5f });
        renderMesh(renderer, target, uvMesh, pixels);
        boolean perspectiveUV = pixels[45] == rgb565(0xff0000ff);

        uvPolygon.setPerspectiveCorrectionEnable(false);
        Group uvGroup = new Group();
        uvGroup.addChild(uvMesh);
        RayIntersection uvHit = new RayIntersection();
        boolean pickUV = uvGroup.pick(-1, .125f, 0, 3, 0, 0, -1, uvHit) &&
            uvHit.getIntersected() == uvMesh &&
            near(uvHit.getTextureS(0), 9f / 17) &&
            near(uvHit.getTextureT(0), 4f / 17);
        uvGroup.removeChild(uvMesh);

        // The default color is blended in the constant path and feeds vertex
        // color tracking; without tracking the material colors are used.
        VertexBuffer plainBase = new VertexBuffer();
        plainBase.setPositions(morphQuad(), 1, null);
        plainBase.setDefaultColor(0xffff0000);
        VertexBuffer plainTarget = new VertexBuffer();
        plainTarget.setPositions(morphQuad(), 1, null);
        plainTarget.setDefaultColor(0xff0000ff);
        MorphingMesh plain = new MorphingMesh(plainBase, new VertexBuffer[] { plainTarget },
                                             strip(), new Appearance());
        plain.setWeights(new float[] { .5f });
        renderMesh(renderer, target, plain, pixels);
        boolean midpoint = pixels[45] == rgb565(0xff800080);

        Material material = new Material();
        material.setVertexColorTrackingEnable(true);
        material.setColor(Material.AMBIENT, 0xffffffff);
        material.setColor(Material.DIFFUSE, 0xffffffff);
        material.setColor(Material.EMISSIVE, 0);
        material.setColor(Material.SPECULAR, 0);
        Appearance tracked = new Appearance();
        tracked.setMaterial(material);
        PolygonMode trackedPolygon = new PolygonMode();
        trackedPolygon.setCulling(PolygonMode.CULL_NONE);
        tracked.setPolygonMode(trackedPolygon);
        plain.setAppearance(0, tracked);
        Light ambient = new Light();
        ambient.setMode(Light.AMBIENT);
        ambient.setColor(0xffffff);
        ambient.setIntensity(1);
        renderer.resetLights();
        renderer.addLight(ambient, null);
        boolean tracking = false;
        boolean materialColor = false;
        try {
            renderMesh(renderer, target, plain, pixels);
            tracking = pixels[45] == rgb565(0xff800080);
            material.setVertexColorTrackingEnable(false);
            renderMesh(renderer, target, plain, pixels);
            materialColor = pixels[45] == rgb565(0xffffffff);
        } finally {
            renderer.resetLights();
        }

        // Per-vertex colors are blended as unsigned channels; RGB implies 255.
        VertexArray baseRgb = new VertexArray(4, 3, 1);
        baseRgb.set(0, 4, new byte[] { -1, 0, 0, -1, 0, 0, -1, 0, 0, -1, 0, 0 });
        VertexArray targetRgb = new VertexArray(4, 3, 1);
        targetRgb.set(0, 4, new byte[] { 0, 0, -1, 0, 0, -1, 0, 0, -1, 0, 0, -1 });
        plainBase.setColors(baseRgb);
        plainTarget.setColors(targetRgb);
        plain.setAppearance(0, new Appearance());
        renderMesh(renderer, target, plain, pixels);
        boolean rgb = pixels[45] == rgb565(0xff800080);

        VertexArray baseRgba = new VertexArray(4, 4, 1);
        baseRgba.set(0, 4, new byte[] { -1, 0, 0, 64, -1, 0, 0, 64,
                                       -1, 0, 0, 64, -1, 0, 0, 64 });
        VertexArray targetRgba = new VertexArray(4, 4, 1);
        targetRgba.set(0, 4, new byte[] { 0, 0, -1, -64, 0, 0, -1, -64,
                                         0, 0, -1, -64, 0, 0, -1, -64 });
        plainBase.setColors(baseRgba);
        plainTarget.setColors(targetRgba);
        renderMesh(renderer, target, plain, pixels);
        boolean rgba = pixels[45] == rgb565(0x80800080);

        return fraction && baseScale && twoUnits && affineQ && third &&
            perspectiveUV && pickUV &&
            midpoint && tracking && materialColor && rgb && rgba;
    }

    private static boolean morphRejection(Graphics3D renderer) {
        boolean result = true;
        for (int slot = 0; slot < 5; slot++) {
            VertexBuffer base = new VertexBuffer();
            VertexArray positions = morphQuad();
            base.setPositions(positions, 1, null);
            base.setDefaultColor(0xffffffff);
            VertexBuffer target = new VertexBuffer();
            if (slot == 0) {
                VertexArray wide = new VertexArray(4, 3, 2);
                wide.set(0, 4, new short[12]);
                target.setPositions(wide, 1f / 32768, null);
            } else {
                target.setPositions(positions, 1, null);
            }
            if (slot == 1) {
                target.setNormals(new VertexArray(4, 3, 1));
            } else if (slot == 2) {
                target.setColors(new VertexArray(4, 3, 1));
            } else if (slot == 3) {
                VertexArray two = new VertexArray(4, 2, 1);
                VertexArray three = new VertexArray(4, 3, 1);
                base.setTexCoords(0, two, 1, null);
                target.setTexCoords(0, three, 1, null);
            } else if (slot == 4) {
                target.setTexCoords(1, new VertexArray(4, 2, 1), 1, null);
            }
            MorphingMesh mesh = new MorphingMesh(base, new VertexBuffer[] { target },
                                                 strip(), new Appearance());
            mesh.setWeights(new float[] { 0 });
            result &= morphRejects(renderer, mesh);
        }

        VertexBuffer pairBase = new VertexBuffer();
        pairBase.setPositions(morphQuad(), 1, null);
        pairBase.setColors(new VertexArray(4, 3, 1));
        VertexBuffer narrow = new VertexBuffer();
        narrow.setPositions(morphQuad(), 1, null);
        narrow.setColors(new VertexArray(4, 3, 1));
        VertexBuffer wide = new VertexBuffer();
        wide.setPositions(morphQuad(), 1, null);
        MorphingMesh mixed = new MorphingMesh(pairBase, new VertexBuffer[] { narrow, wide },
                                             strip(), new Appearance());
        mixed.setWeights(new float[] { 0, 0 });
        result &= morphRejects(renderer, mixed);
        MorphingMesh reversed = new MorphingMesh(pairBase,
            new VertexBuffer[] { wide, narrow }, strip(), new Appearance());
        reversed.setWeights(new float[] { 0, 0 });
        result &= morphRejects(renderer, reversed);

        // Correcting the base arrays recovers rendering and picking.
        VertexBuffer base = new VertexBuffer();
        base.setPositions(morphQuad(), 1, null);
        base.setDefaultColor(0xff00ff00);
        VertexBuffer target = new VertexBuffer();
        target.setPositions(morphQuad(), 1, null);
        VertexArray coordinates = new VertexArray(4, 2, 1);
        target.setTexCoords(0, coordinates, 1, null);
        MorphingMesh recovered = new MorphingMesh(base, new VertexBuffer[] { target },
                                                  strip(), new Appearance());
        recovered.setWeights(new float[] { 0 });
        if (!morphRejects(renderer, recovered)) return false;
        base.setTexCoords(0, coordinates, 1, null);

        Image image = DirectUtils.createImage(10, 10, 0);
        int[] pixels = new int[100];
        renderMesh(renderer, image, recovered, pixels);
        boolean rendered = pixels[45] == 0xff00ff00;
        Group group = new Group();
        group.addChild(recovered);
        boolean picked = group.pick(-1, 0, 0, 3, 0, 0, -1, new RayIntersection());
        group.removeChild(recovered);
        return result && rendered && picked;
    }

    private static boolean morphRejects(Graphics3D renderer, MorphingMesh mesh) {
        boolean render = false;
        Image target = DirectUtils.createImage(10, 10, 0);
        try {
            renderMesh(renderer, target, mesh, new int[100]);
        } catch (IllegalStateException expected) {
            render = true;
        }
        Group group = new Group();
        group.addChild(mesh);
        boolean pick = false;
        try {
            group.pick(-1, 0, 0, 3, 0, 0, -1, new RayIntersection());
        } catch (IllegalStateException expected) {
            pick = true;
        } finally {
            group.removeChild(mesh);
        }
        return render && pick;
    }

    private static boolean poseAndTexture() {
        Group node = new Group();
        node.setTranslation(1, 2, 3);
        node.translate(3, 4, 5);
        float[] values = new float[4];
        node.getTranslation(values);
        boolean translation = values[0] == 4 && values[1] == 6 && values[2] == 8;
        node.setScale(1, 2, 3);
        node.scale(6, 5, 4);
        node.getScale(values);
        boolean scale = values[0] == 6 && values[1] == 10 && values[2] == 12;

        Group rotated = new Group();
        rotated.setOrientation(143, 1, 1, 0);
        rotated.postRotate(62, 0, 1, 0);
        Transform expected = new Transform();
        rotated.getCompositeTransform(expected);
        rotated.getOrientation(values);
        Transform restored = new Transform();
        restored.postRotate(values[0], values[1], values[2], values[3]);
        float[] a = new float[16];
        float[] b = new float[16];
        expected.get(a);
        restored.get(b);
        for (int i = 0; i < a.length; i++) {
            if (!(Math.abs(a[i] - b[i]) <= .0001f)) return false;
        }

        Texture2D texture = new Texture2D(new Image2D(Image2D.RGBA,
            DirectUtils.createImage(1, 1, 0xffff0000)));
        Image2D replacement = new Image2D(Image2D.RGBA,
            DirectUtils.createImage(1, 1, 0xff0000ff));
        texture.setImage(replacement);
        return translation && scale && texture.getImage() == replacement;
    }

    private static boolean polygonModeDefaults() {
        PolygonMode polygon = new PolygonMode();
        boolean defaults = !polygon.isPerspectiveCorrectionEnabled();
        polygon.setPerspectiveCorrectionEnable(true);
        boolean enabled = polygon.isPerspectiveCorrectionEnabled();
        polygon.setPerspectiveCorrectionEnable(false);
        boolean disabled = !polygon.isPerspectiveCorrectionEnabled();
        return defaults && enabled && disabled;
    }

    private static boolean textureFilters() {
        Texture2D texture = new Texture2D(new Image2D(Image2D.RGBA,
            DirectUtils.createImage(1, 1, 0xffff0000)));
        texture.setFiltering(Texture2D.FILTER_NEAREST, Texture2D.FILTER_NEAREST);
        if (texture.getLevelFilter() != Texture2D.FILTER_NEAREST ||
                texture.getImageFilter() != Texture2D.FILTER_NEAREST) {
            return false;
        }
        texture.setFiltering(Texture2D.FILTER_LINEAR, Texture2D.FILTER_NEAREST);
        Texture2D copy = (Texture2D) texture.duplicate();
        try {
            texture.setFiltering(Texture2D.FILTER_NEAREST, Texture2D.FILTER_BASE_LEVEL);
            return false;
        } catch (IllegalArgumentException expected) {
            return texture.getLevelFilter() == Texture2D.FILTER_LINEAR &&
                texture.getImageFilter() == Texture2D.FILTER_NEAREST &&
                copy.getLevelFilter() == Texture2D.FILTER_LINEAR &&
                copy.getImageFilter() == Texture2D.FILTER_NEAREST;
        }
    }

    private static boolean transformVectors() {
        Transform transform = new Transform();
        transform.set(new float[] { 2, 1, 0, 5, 0, 3, -1, -2, 0, 0, 4, 7, 1, 0, 0, 1 });
        float[] vectors = { 1, 2, 3, 1, 1, -2, 3, 0 };
        float[] expected = { 9, 1, 19, 2, 0, -9, 12, 1 };
        transform.transform(vectors);
        for (int i = 0; i < vectors.length; i++) {
            if (vectors[i] != expected[i]) return false;
        }
        try {
            transform.transform(new float[5]);
            return false;
        } catch (IllegalArgumentException invalidLength) {
            return true;
        }
    }

    private static boolean depthAndHints(Graphics3D renderer, Graphics graphics, Image target,
                                         int[] pixels) {
        try {
            renderer.bindTarget(graphics, true, 1);
            renderer.releaseTarget();
            return false;
        } catch (IllegalArgumentException expected) {}
        boolean first = depthPixel(renderer, graphics, target, pixels, true, 0, 0xff00ff00);
        boolean disabled = depthPixel(renderer, graphics, target, pixels, false, 30, 0xff0000ff);
        boolean enabled = depthPixel(renderer, graphics, target, pixels, true, 0, 0xff00ff00);
        return first && disabled && enabled;
    }

    private static boolean depthPixel(Graphics3D renderer, Graphics graphics, Image target,
                                      int[] pixels, boolean depth, int hints, int expected) {
        Appearance look = new Appearance();
        TriangleStripArray indices = new TriangleStripArray(0, new int[] { 4 });
        Transform near = new Transform();
        near.postTranslate(0, 0, -.5f);
        renderer.bindTarget(graphics, depth, hints);
        try {
            renderer.clear(null);
            renderer.render(quad(0xff00ff00, look).getVertexBuffer(), indices, look, near);
            renderer.render(quad(0xff0000ff, look).getVertexBuffer(), indices, look, null);
        } finally {
            renderer.releaseTarget();
        }
        target.getRGB(pixels, 0, 10, 0, 0, 10, 10);
        return pixels[45] == expected && pixels[42] == expected && pixels[46] == 0;
    }

    // The depth range places the depths of what is drawn: the blue quad, drawn
    // into the front half, stays in front of the nearer green quad drawn into
    // the back half.
    private static boolean depthRange(Graphics3D renderer, Graphics graphics, Image target,
                                      int[] pixels) {
        Appearance look = new Appearance();
        TriangleStripArray indices = new TriangleStripArray(0, new int[] { 4 });
        Transform near = new Transform();
        near.postTranslate(0, 0, -.5f);
        renderer.bindTarget(graphics, true, 0);
        try {
            renderer.clear(null);
            renderer.setDepthRange(0, .5f);
            renderer.render(quad(0xff0000ff, look).getVertexBuffer(), indices, look, null);
            renderer.setDepthRange(.5f, 1);
            renderer.render(quad(0xff00ff00, look).getVertexBuffer(), indices, look, near);
        } finally {
            renderer.setDepthRange(0, 1);
            renderer.releaseTarget();
        }
        target.getRGB(pixels, 0, 10, 0, 0, 10, 10);
        boolean halves = pixels[45] == 0xff0000ff && pixels[42] == 0xff0000ff;

        // An empty range at the far end puts every depth at the cleared value,
        // which passes the test: the quad covers the whole 12 by 12 viewport.
        // Summing the corner weights of these pixels rounds above 1.
        Image full = DirectUtils.createImage(12, 12, 0);
        renderer.bindTarget(full.getGraphics());
        try {
            renderer.clear(null);
            renderer.setDepthRange(1, 1);
            renderer.render(quad(0xff0000ff, look).getVertexBuffer(), indices, look, null);
        } finally {
            renderer.setDepthRange(0, 1);
            renderer.releaseTarget();
        }
        int[] covered = new int[144];
        full.getRGB(covered, 0, 12, 0, 0, 12, 12);
        boolean empty = true;
        for (int i = 0; i < covered.length; i++) {
            empty &= covered[i] == 0xff0000ff;
        }
        return halves && empty;
    }

    // The target keeps its pixels where a frame does not draw: without any
    // drawing, after a depth-only clear and around a cleared viewport. Each
    // frame starts from a color the renderer has not held before.
    private static boolean targetReads(Graphics3D renderer) {
        Image target = DirectUtils.createImage(10, 10, 0xffff00ff);
        Graphics graphics = target.getGraphics();
        int[] pixels = new int[100];
        renderer.bindTarget(graphics, true, 0);
        renderer.releaseTarget();
        target.getRGB(pixels, 0, 10, 0, 0, 10, 10);
        boolean untouched = pixels[52] == 0xffff00ff && pixels[57] == 0xffff00ff;

        graphics.setColor(0x00ffff);
        graphics.fillRect(0, 0, 10, 10);
        Background depthOnly = new Background();
        depthOnly.setColorClearEnable(false);
        renderer.bindTarget(graphics, true, 0);
        try {
            renderer.clear(depthOnly);
        } finally {
            renderer.releaseTarget();
        }
        target.getRGB(pixels, 0, 10, 0, 0, 10, 10);
        boolean depth = pixels[52] == 0xff00ffff && pixels[57] == 0xff00ffff;

        graphics.setColor(0xffff00);
        graphics.fillRect(0, 0, 10, 10);
        Background green = new Background();
        green.setColor(0xff00ff00);
        renderer.bindTarget(graphics, true, 0);
        try {
            renderer.setViewport(0, 0, 5, 10);
            renderer.clear(green);
        } finally {
            renderer.releaseTarget();
        }
        target.getRGB(pixels, 0, 10, 0, 0, 10, 10);
        boolean viewport = pixels[52] == 0xff00ff00 && pixels[57] == 0xffffff00;
        return untouched && depth && viewport;
    }

    // Depth clears after drawing take effect, also over a part the previous
    // clear did not cover; a clear right after another one may be skipped.
    private static boolean depthClears(Graphics3D renderer) {
        Image target = DirectUtils.createImage(10, 10, 0xff000000);
        Graphics graphics = target.getGraphics();
        Appearance look = new Appearance();
        TriangleStripArray indices = new TriangleStripArray(0, new int[] { 4 });
        VertexBuffer green = quad(0xff00ff00, look).getVertexBuffer();
        VertexBuffer blue = quad(0xff0000ff, look).getVertexBuffer();
        Transform near = new Transform();
        near.postTranslate(0, 0, -.5f);
        Background depthOnly = new Background();
        depthOnly.setColorClearEnable(false);
        int[] pixels = new int[100];

        renderer.bindTarget(graphics, true, 0);
        try {
            renderer.setCamera(new Camera(), null);
            renderer.clear(null);
            renderer.render(green, indices, look, near);
            renderer.clear(depthOnly);
            renderer.clear(depthOnly);
            renderer.render(blue, indices, look, null);
        } finally {
            renderer.releaseTarget();
        }
        target.getRGB(pixels, 0, 10, 0, 0, 10, 10);
        boolean repeated = pixels[55] == 0xff0000ff;

        renderer.bindTarget(graphics, true, 0);
        try {
            renderer.setCamera(new Camera(), null);
            renderer.render(green, indices, look, near);
            renderer.setViewport(0, 0, 5, 10);
            renderer.clear(depthOnly);
            renderer.setViewport(0, 0, 10, 10);
            renderer.clear(depthOnly);
            renderer.render(blue, indices, look, null);
        } finally {
            renderer.releaseTarget();
        }
        target.getRGB(pixels, 0, 10, 0, 0, 10, 10);
        return repeated && pixels[52] == 0xff0000ff && pixels[57] == 0xff0000ff;
    }

    // Large triangles, whose rows are long: shaded, textured, depth tested and
    // blended, partly clipped. The hash is that of the pixels before the
    // renderer left out the tests at the ends of long rows.
    private static final int HASH = 814828724;

    private static boolean wideRows(Graphics3D renderer) {
        Image target = DirectUtils.createImage(96, 80, 0xff102030);
        Appearance plain = new Appearance();
        Mesh shaded = quad(0xffffffff, plain);
        VertexArray colors = new VertexArray(4, 3, 1);
        colors.set(0, 4, new byte[] { -1, 0, 0, 0, -1, 0, 0, 0, -1, -1, -1, 0 });
        shaded.getVertexBuffer().setColors(colors);

        byte[] texels = new byte[8 * 8 * 4];
        for (int y = 0; y < 8; y++) {
            for (int x = 0; x < 8; x++) {
                int i = (y * 8 + x) * 4;
                texels[i] = (byte) (x * 32);
                texels[i + 1] = (byte) (y * 32);
                texels[i + 2] = (byte) ((x ^ y) * 30);
                texels[i + 3] = (byte) (((x + y) & 3) == 0 ? 0 : (x == 3 ? 100 : 255));
            }
        }
        Appearance modulated = new Appearance();
        Texture2D texture = new Texture2D(new Image2D(Image2D.RGBA, 8, 8, texels));
        texture.setBlending(Texture2D.FUNC_MODULATE);
        modulated.setTexture(0, texture);
        Mesh textured = quad(0xff80c0ff, modulated);
        VertexArray coordinates = new VertexArray(4, 2, 1);
        coordinates.set(0, 4, new byte[] { 0, 0, 0, 1, 1, 0, 1, 1 });
        textured.getVertexBuffer().setTexCoords(0, coordinates, 3, null);

        Appearance replacing = new Appearance();
        Texture2D copy = new Texture2D(new Image2D(Image2D.RGB, 8, 8, texels2(texels)));
        copy.setBlending(Texture2D.FUNC_REPLACE);
        replacing.setTexture(0, copy);
        CompositingMode over = new CompositingMode();
        over.setBlending(CompositingMode.ALPHA);
        over.setDepthWriteEnable(false);
        replacing.setCompositingMode(over);
        Mesh opaque = quad(0x80ffffff, replacing);
        opaque.getVertexBuffer().setTexCoords(0, coordinates, 2, null);

        Transform first = new Transform();
        first.postRotate(20, 0, 0, 1);
        first.postScale(.9f, .8f, 1);
        Transform second = new Transform();
        second.postTranslate(.2f, -.1f, -.2f);
        second.postRotate(-35, 0, 0, 1);
        second.postScale(1.3f, .5f, 1);
        Transform third = new Transform();
        third.postTranslate(-.1f, .2f, -.4f);
        third.postRotate(70, 0, 0, 1);
        third.postScale(1.1f, .6f, 1);
        renderer.bindTarget(target.getGraphics());
        try {
            renderer.clear(null);
            renderer.setCamera(new Camera(), null);
            renderer.render(shaded, first);
            renderer.render(textured, second);
            renderer.render(opaque, third);
        } finally {
            renderer.releaseTarget();
        }
        int[] pixels = new int[96 * 80];
        target.getRGB(pixels, 0, 96, 0, 0, 96, 80);
        int hash = 0;
        for (int i = 0; i < pixels.length; i++) {
            hash = hash * 31 + pixels[i];
        }
        return HASH == hash;
    }

    // The RGB bytes of RGBA texels.
    private static byte[] texels2(byte[] rgba) {
        byte[] rgb = new byte[rgba.length / 4 * 3];
        for (int i = 0; i < rgba.length / 4; i++) {
            rgb[i * 3] = rgba[i * 4 + 2];
            rgb[i * 3 + 1] = rgba[i * 4];
            rgb[i * 3 + 2] = rgba[i * 4 + 1];
        }
        return rgb;
    }

    private static boolean alphaAndHud(Graphics3D renderer, int[] pixels) {
        Image target = DirectUtils.createImage(10, 10, 0x4000ffff);
        Graphics graphics = target.getGraphics();
        graphics.translate(1, 1);
        graphics.setClip(1, 2, 4, 4);
        Appearance look = new Appearance();
        if (look.getPolygonMode() != null) return false;
        PolygonMode mode = new PolygonMode();
        look.setPolygonMode(mode);
        if (look.getPolygonMode() != mode) return false;
        CompositingMode blend = new CompositingMode();
        look.setCompositingMode(blend);
        Mesh mesh = quad(0x80ff0000, look);
        blend.setAlphaWriteEnable(false);
        renderOverHud(renderer, graphics, mesh);
        target.getRGB(pixels, 0, 10, 0, 0, 10, 10);
        boolean alphaPreserved = pixels[45] == 0x40ff0000;
        blend.setAlphaWriteEnable(true);
        renderOverHud(renderer, graphics, mesh);
        graphics.setColor(0xffff00);
        graphics.fillRect(0, 1, 2, 2);
        target.getRGB(pixels, 0, 10, 0, 0, 10, 10);
        return alphaPreserved && pixels[45] == 0x80ff0000 &&
            (pixels[32] & 0xffffff) == 0xffff00 &&
            pixels[31] == 0x4000ffff && pixels[22] == 0x4000ffff;
    }

    private static void renderOverHud(Graphics3D renderer, Graphics graphics, Mesh mesh) {
        renderer.bindTarget(graphics);
        try {
            renderer.render(mesh, null);
        } finally {
            renderer.releaseTarget();
        }
    }

    private static boolean lightingAndFog(Graphics3D renderer, Graphics graphics, Image target,
                                          int[] pixels) {
        Appearance look = new Appearance();
        Material material = new Material();
        material.setColor(Material.DIFFUSE, 0xff000000);
        material.setColor(Material.SPECULAR, 0xff0000);
        material.setShininess(4);
        look.setMaterial(material);
        Fog fog = new Fog();
        fog.setColor(0x0000ff);
        fog.setLinear(0, 1);
        look.setFog(fog);
        PolygonMode polygon = new PolygonMode();
        polygon.setCulling(PolygonMode.CULL_NONE);
        polygon.setTwoSidedLightingEnable(true);
        look.setPolygonMode(polygon);

        VertexBuffer buffer = quad(0xff000000, look).getVertexBuffer();
        // Short 32767 decodes to 65535/65535 = +Z; byte 1 would decode to
        // (1,1,3)/255 and change the intended +Z lighting case.
        VertexArray normals = new VertexArray(4, 3, 2);
        normals.set(0, 4, new short[] { 0, 0, 32767, 0, 0, 32767,
            0, 0, 32767, 0, 0, 32767 });
        buffer.setNormals(normals);
        Transform direction = new Transform();
        direction.postRotate(60, 0, 1, 0);
        renderer.addLight(new Light(), direction);
        Transform placement = new Transform();
        placement.postTranslate(0, 0, -.5f);

        int front = litPixel(renderer, graphics, target, pixels, buffer, look, placement);
        polygon.setWinding(PolygonMode.WINDING_CW);
        int back = litPixel(renderer, graphics, target, pixels, buffer, look, placement);
        renderer.resetLights();

        Transform flat = new Transform(placement);
        flat.postScale(1, 1, 0);
        look.setFog(null);
        material.setColor(Material.EMISSIVE, 0x00ff00);
        int flatModel = litPixel(renderer, graphics, target, pixels, buffer, look, flat);

        boolean singularCameraRejected = false;
        try {
            renderer.setCamera(new Camera(), flat);
        } catch (ArithmeticException expected) {
            singularCameraRejected = true;
        }

        // The highlight's intensity is cos(30 degrees)^4. Half-distance fog halves its red
        // component and adds half of the blue fog color. The reversed normal gets no highlight.
        boolean values = Math.abs((front >>> 16 & 255) - 72) <= 8 &&
            Math.abs((front & 255) - 127) <= 8 &&
            (back & 0xffff0000) == 0xff000000 && (back & 255) == (front & 255) &&
            flatModel == 0xff00ff00 && singularCameraRejected;
        return values;
    }

    private static int litPixel(Graphics3D renderer, Graphics graphics, Image target, int[] pixels,
                                VertexBuffer buffer, Appearance look, Transform placement) {
        renderer.bindTarget(graphics);
        try {
            renderer.clear(null);
            renderer.render(buffer, strip(), look, placement);
        } finally {
            renderer.releaseTarget();
        }
        target.getRGB(pixels, 0, 10, 0, 0, 10, 10);
        return pixels[45];
    }

    private static boolean directionalLighting(Graphics3D renderer) {
        Appearance look = new Appearance();
        Material material = new Material();
        material.setColor(Material.AMBIENT, 0x28140a);
        material.setColor(Material.DIFFUSE, 0xc0b4785a);
        material.setColor(Material.EMISSIVE, 0x080604);
        look.setMaterial(material);
        PolygonMode polygon = new PolygonMode();
        polygon.setShading(PolygonMode.SHADE_FLAT);
        look.setPolygonMode(polygon);
        look.setTexture(0, new Texture2D(new Image2D(Image2D.RGBA,
            DirectUtils.createImage(1, 1, 0x80ff00ff))));

        Mesh mesh = quad(0xffffffff, look);
        Transform placement = new Transform();
        placement.postScale(.5f, 1, 2);
        KeyframeSequence opacity = new KeyframeSequence(1, 1, KeyframeSequence.STEP);
        opacity.setKeyframe(0, 0, new float[] { .5f });
        opacity.setDuration(1);
        AnimationTrack fade = new AnimationTrack(opacity, AnimationTrack.ALPHA);
        fade.setController(new AnimationController());
        mesh.addAnimationTrack(fade);
        mesh.animate(0);
        VertexArray normals = new VertexArray(4, 3, 2);
        // The decode maps these to (5,1,9)/65535; after the model inverse the
        // red channel is 77, which RGB565 keeps in the 0x48 bucket.
        normals.set(0, 4, new short[] { 2, 0, 4, 2, 0, 4, 2, 0, 4, 2, 0, 4 });
        mesh.getVertexBuffer().setNormals(normals);

        Light ambient = new Light();
        ambient.setMode(Light.AMBIENT);
        ambient.setIntensity(1.046875f);
        Light directional = new Light();
        // The two addition orders use the same decoded normal; the red channel
        // is 77, which RGB565 keeps in the 0x48 bucket. The loop still checks
        // the native and Java paths for both light orders.
        directional.setIntensity(Float.intBitsToFloat(0x3ebc6d0b));
        Light extra = new Light();
        extra.setMode(Light.AMBIENT);
        extra.setIntensity(0);
        extra.setRenderingEnable(false);
        Image target = DirectUtils.createImage(10, 10, 0);
        int[] pixels = new int[100];
        int[] javaPixels = new int[100];
        try {
            for (int order = 0; order < 2; order++) {
                renderer.resetLights();
                renderer.addLight(order == 0 ? ambient : directional, null);
                renderer.addLight(order == 0 ? directional : ambient, null);
                renderer.addLight(extra, null);
                renderMesh(renderer, target, mesh, placement, pixels);
                // Activating the third light forces Java lighting and adds zero to each color channel.
                extra.setRenderingEnable(true);
                renderMesh(renderer, target, mesh, placement, javaPixels);
                extra.setRenderingEnable(false);
                int expected = 0x30480000;
                if ((javaPixels[45] & 0xfff8ff00) != expected) {
                    System.err.println("M3G directional lighting order " + order +
                        ", Java center pixel 0x" + Integer.toHexString(javaPixels[45]) +
                        ", expected masked pixel 0x" + Integer.toHexString(expected));
                    return false;
                }
                for (int i = 0; i < pixels.length; i++) {
                    if (pixels[i] != javaPixels[i]) {
                        System.err.println("M3G directional lighting order " + order +
                            ", pixel " + i + " native 0x" + Integer.toHexString(pixels[i]) +
                            ", Java 0x" + Integer.toHexString(javaPixels[i]));
                        return false;
                    }
                }
            }
            normals.set(0, 4, new short[] { 2, 0, -4, 2, 0, -4, 2, 0, -4, 2, 0, -4 });
            renderMesh(renderer, target, mesh, placement, pixels);
            if ((pixels[45] & 0xfff8ff00) != 0x30300000) {
                System.err.println("M3G directional lighting back-facing center pixel 0x" +
                    Integer.toHexString(pixels[45]) + ", expected masked pixel 0x30300000");
                return false;
            }
            return true;
        } finally {
            renderer.resetLights();
        }
    }

    // Transform multiplication and inversion give the same bits as the plain
    // Java float arithmetic below, done in the same order.
    private static boolean transformMath() {
        Random random = new Random(20261121);
        float[] got = new float[16];
        Transform left = new Transform(), right = new Transform();
        for (int round = 0; round < 500; round++) {
            float[] a = randomMatrix(random, round), b = randomMatrix(random, round + 1);
            left.set(a);
            right.set(b);
            left.postMultiply(right);
            left.get(got);
            if (!sameBits(got, product(a, b))) return false;
            left.set(a);
            left.postMultiply(left);
            left.get(got);
            if (!sameBits(got, product(a, a))) return false;
            float[] expected = inverse(a);
            left.set(a);
            try {
                left.invert();
                left.get(got);
                if (expected == null || !sameBits(got, expected)) return false;
            } catch (ArithmeticException singular) {
                left.get(got);
                if (expected != null || !sameBits(got, a)) return false;
            }
        }
        new Transform().get(got);
        for (int i = 0; i < 16; i++) {
            if (got[i] != (i % 5 == 0 ? 1 : 0)) return false;
        }
        return true;
    }

    // Every seventh matrix repeats a row and is singular.
    private static float[] randomMatrix(Random random, int round) {
        float[] m = new float[16];
        for (int i = 0; i < 16; i++) {
            m[i] = (random.nextInt(20001) - 10000) / 97f;
        }
        if (round % 7 == 0) {
            System.arraycopy(m, 0, m, 8, 4);
        }
        return m;
    }

    private static float[] product(float[] a, float[] b) {
        float[] result = new float[16];
        for (int i = 0; i < 16; i += 4) {
            for (int j = 0; j < 4; j++) {
                result[i + j] = a[i] * b[j] + a[i + 1] * b[4 + j] + a[i + 2] * b[8 + j] +
                    a[i + 3] * b[12 + j];
            }
        }
        return result;
    }

    // Gauss-Jordan elimination with partial pivoting; null when singular.
    private static float[] inverse(float[] matrix) {
        float[][] rows = new float[4][8];
        for (int i = 0; i < 4; i++) {
            System.arraycopy(matrix, i * 4, rows[i], 0, 4);
            rows[i][i + 4] = 1;
        }
        for (int column = 0; column < 4; column++) {
            int pivot = column;
            for (int candidate = column + 1; candidate < 4; candidate++) {
                if (Math.abs(rows[candidate][column]) > Math.abs(rows[pivot][column])) {
                    pivot = candidate;
                }
            }
            float[] basis = rows[pivot];
            if (basis[column] == 0) return null;
            rows[pivot] = rows[column];
            rows[column] = basis;
            float divisor = basis[column];
            for (int k = column; k < 8; k++) basis[k] /= divisor;
            for (int row = 0; row < 4; row++) {
                if (row == column) continue;
                float coefficient = rows[row][column];
                for (int k = column; k < 8; k++) rows[row][k] -= basis[k] * coefficient;
            }
        }
        float[] result = new float[16];
        for (int i = 0; i < 4; i++) {
            System.arraycopy(rows[i], 4, result, 4 * i, 4);
        }
        return result;
    }

    private static boolean sameBits(float[] a, float[] b) {
        for (int i = 0; i < 16; i++) {
            if (Float.floatToIntBits(a[i]) != Float.floatToIntBits(b[i])) return false;
        }
        return true;
    }

    // Submeshes sharing a lit vertex buffer render like meshes with their own
    // dense buffers, including when the shared buffer has gaps or fog is used.
    private static boolean submeshRanges(Graphics3D renderer, boolean sparse) {
        byte[] corners = {
            -9, 9, 0, -9, -9, 0, -1, 9, 0, -1, -9, 0,
            1, 9, 0, 1, -9, 0, 9, 9, 0, 9, -9, 0,
        };
        // Different angles to the light in the two halves.
        short[] directions = {
            0, 0, 4, 1, 0, 4, 0, 1, 4, 1, 1, 4,
            4, 0, 2, 0, 4, 1, 4, 4, 1, 3, 0, 1,
        };
        VertexBuffer buffer;
        IndexBuffer[] strips;
        if (sparse) {
            // Leave unused vertices between each strip's referenced runs and
            // interleave the strips in the shared buffer.
            int[] left = { 3, 34, 35, 69 };
            int[] right = { 7, 38, 39, 75 };
            int count = 76;
            byte[] scatteredCorners = new byte[count * 3];
            short[] scatteredDirections = new short[count * 3];
            int[][] indices = { left, right };
            for (int strip = 0; strip < indices.length; strip++) {
                for (int i = 0; i < indices[strip].length; i++) {
                    int source = (4 * strip + i) * 3, destination = indices[strip][i] * 3;
                    System.arraycopy(corners, source, scatteredCorners, destination, 3);
                    System.arraycopy(directions, source, scatteredDirections, destination, 3);
                }
            }
            buffer = litBuffer(scatteredCorners, scatteredDirections, 0, count);
            strips = new IndexBuffer[] {
                new TriangleStripArray(left, new int[] { 4 }),
                new TriangleStripArray(right, new int[] { 4 }),
            };
        } else {
            buffer = litBuffer(corners, directions, 0, 8);
            strips = new IndexBuffer[] {
                new TriangleStripArray(0, new int[] { 4 }),
                new TriangleStripArray(4, new int[] { 4 }),
            };
        }
        Appearance[] looks = { new Appearance(), new Appearance() };
        int[] diffuse = { 0xffc04020, 0xff2050c0 };
        for (int i = 0; i < 2; i++) {
            Material material = new Material();
            material.setColor(Material.DIFFUSE, diffuse[i]);
            material.setColor(Material.AMBIENT, 0x203040);
            looks[i].setMaterial(material);
        }
        Light ambient = new Light();
        ambient.setMode(Light.AMBIENT);
        ambient.setIntensity(.5f);
        Light directional = new Light();
        directional.setIntensity(.75f);
        Image target = DirectUtils.createImage(10, 10, 0);
        int[] shared = new int[100];
        int[] separate = new int[100];
        try {
            renderer.resetLights();
            renderer.addLight(ambient, null);
            renderer.addLight(directional, null);
            for (int pass = 0; pass < 2; pass++) {
                if (pass == 1) {
                    looks[1].setFog(new Fog());
                }
                Mesh mesh = new Mesh(buffer, strips, looks);
                renderNode(renderer, target, mesh, shared);
                Group group = new Group();
                for (int i = 0; i < 2; i++) {
                    group.addChild(new Mesh(litBuffer(corners, directions, 4 * i, 4),
                        new TriangleStripArray(0, new int[] { 4 }), looks[i]));
                }
                renderNode(renderer, target, group, separate);
                if (shared[42] == 0 || shared[47] == 0 || shared[42] == shared[47]) {
                    return false;
                }
                for (int i = 0; i < shared.length; i++) {
                    if (shared[i] != separate[i]) {
                        System.err.println("M3G submeshes sparse=" + sparse + " pass " + pass +
                            ", pixel " + i + " shared 0x" + Integer.toHexString(shared[i]) +
                            ", separate 0x" + Integer.toHexString(separate[i]));
                        return false;
                    }
                }
            }
            return true;
        } finally {
            renderer.resetLights();
        }
    }

    private static VertexBuffer litBuffer(byte[] corners, short[] directions, int first,
                                          int count) {
        VertexArray positions = new VertexArray(count, 3, 1);
        byte[] corner = new byte[count * 3];
        System.arraycopy(corners, first * 3, corner, 0, corner.length);
        positions.set(0, count, corner);
        VertexArray normals = new VertexArray(count, 3, 2);
        short[] direction = new short[count * 3];
        System.arraycopy(directions, first * 3, direction, 0, direction.length);
        normals.set(0, count, direction);
        VertexBuffer buffer = new VertexBuffer();
        buffer.setPositions(positions, .1f, null);
        buffer.setNormals(normals);
        buffer.setDefaultColor(0xffffffff);
        return buffer;
    }

    private static void renderNode(Graphics3D renderer, Image target, Node node, int[] pixels) {
        renderer.bindTarget(target.getGraphics());
        try {
            renderer.clear(null);
            renderer.setCamera(new Camera(), null);
            renderer.render(node, null);
        } finally {
            renderer.releaseTarget();
        }
        target.getRGB(pixels, 0, 10, 0, 0, 10, 10);
    }

    private static float x(Group group) {
        Transform transform = new Transform();
        float[] values = new float[16];
        group.getCompositeTransform(transform);
        transform.get(values);
        return values[3];
    }

    private static Mesh quad(int argb, Appearance appearance) {
        VertexArray vertices = new VertexArray(4, 3, 1);
        vertices.set(0, 4, new byte[] { -1, 1, 0, -1, -1, 0, 1, 1, 0, 1, -1, 0 });
        VertexBuffer buffer = new VertexBuffer();
        buffer.setPositions(vertices, 1, null);
        buffer.setDefaultColor(argb);
        return new Mesh(buffer, strip(), appearance);
    }

    private static TriangleStripArray strip() {
        return new TriangleStripArray(new int[] { 0, 1, 2, 3 }, new int[] { 4 });
    }
}
