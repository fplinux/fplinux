// SPDX-License-Identifier: GPL-2.0-only
package fplinux.fixtures.canvas;

import com.nokia.mid.ui.DirectUtils;
import java.io.IOException;
import java.util.Hashtable;
import javax.microedition.lcdui.Graphics;
import javax.microedition.lcdui.Image;
import javax.microedition.m3g.AnimationController;
import javax.microedition.m3g.AnimationTrack;
import javax.microedition.m3g.Appearance;
import javax.microedition.m3g.Background;
import javax.microedition.m3g.Camera;
import javax.microedition.m3g.Fog;
import javax.microedition.m3g.Graphics3D;
import javax.microedition.m3g.Group;
import javax.microedition.m3g.Image2D;
import javax.microedition.m3g.KeyframeSequence;
import javax.microedition.m3g.Light;
import javax.microedition.m3g.Loader;
import javax.microedition.m3g.Material;
import javax.microedition.m3g.Mesh;
import javax.microedition.m3g.MorphingMesh;
import javax.microedition.m3g.Node;
import javax.microedition.m3g.Object3D;
import javax.microedition.m3g.SkinnedMesh;
import javax.microedition.m3g.Sprite3D;
import javax.microedition.m3g.Texture2D;
import javax.microedition.m3g.Transform;
import javax.microedition.m3g.Transformable;
import javax.microedition.m3g.TriangleStripArray;
import javax.microedition.m3g.VertexArray;
import javax.microedition.m3g.VertexBuffer;
import javax.microedition.m3g.World;
import javax.microedition.midlet.MIDlet;

public class M3gAnimationMIDlet extends MIDlet {
    private static final float[] RED = { 1, 0, 0 };

    // M3G 1.0 scene with a 2x1 RGB image, appearance, and cropped Sprite3D
    // carrying two user parameters.
    private static final byte[] SPRITE_SCENE = {
        -85, 74, 83, 82, 49, 56, 52, -69, 13, 10, 26, 10, 0, 30, 0, 0,
        0, 17, 0, 0, 0, 0, 12, 0, 0, 0, 1, 0, 0, -9, 0, 0,
        0, -9, 0, 0, 0, 0, 43, 2, -69, 18, 0, -51, 0, 0, 0, -64,
        0, 0, 0, 10, 36, 0, 0, 0, 6, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 99, 0, 2, 0, 0, 0, 1, 0, 0, 0, 0, 0,
        0, 0, 6, 0, 0, 0, -1, 0, 0, 0, -1, 0, 3, 33, 0, 0,
        0, 9, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 18, 108, 0, 0, 0, 42, 0, 0, 0, 0, 0, 0, 0,
        2, 0, 0, 0,
        7, 0, 0, 0, 3, 0, 0, 0, '3', '2', '0',
        -87, -53, -19, -113, 2, 0, 0, 0, 0, -2,
        1, 0, 0, 64, 64, 0, 0, 0, -64, 0, 0, -128, 64,
        0, 0, 0, 64, 0, 0, -128, 63, 0, 0, -128, 63, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -128, 63, 0, 1, 0, -128,
        7, 0, 0, 0, 0, 2, 0, 0, 0, 3, 0, 0, 0, 1, 1, 0,
        0, 0, 0, 0, 0, 0, -1, -1, -1, -1, 1, 0, 0, 0, -100, 18,
        88, -33,
    };

    private static final byte[] TEXTURE_COMPONENTS = {
        -85, 74, 83, 82, 49, 56, 52, -69, 13, 10, 26, 10, 0, 30, 0, 0,
        0, 17, 0, 0, 0, 0, 12, 0, 0, 0, 1, 0, 0, -92, 0, 0,
        0, -92, 0, 0, 0, 0, -123, 1, 49, 14, 0, 122, 0, 0, 0, 109,
        0, 0, 0, 10, 33, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 99, 0, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0,
        0, 0, 3, 0, 0, 0, -1, -1, -1, 17, 66, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 64, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, -128, 63, 0, 0, -128, 63, 0,
        0, -128, 63, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, -128, 63, 0, 2, 0, 0, 0, 0, 0, 0, -29, -15, -15, -48, -46,
        113, 12, -119, 3,
    };

    // M3G 1.0 scene: a 1x1 RGB image and a Texture2D with a projective generic
    // matrix that includes translation.
    private static final byte[] TEXTURE_PROJECTIVE = {
        -85, 74, 83, 82, 49, 56, 52, -69, 13, 10, 26, 10, 0, 30, 0, 0,
        0, 17, 0, 0, 0, 0, 12, 0, 0, 0, 1, 0, 0, -68, 0, 0,
        0, 116, 101, 115, 116, 0, -71, 2, -18, 17, 0, -110, 0, 0, 0, -123,
        0, 0, 0, 10, 33, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 99, 0, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0,
        0, 0, 3, 0, 0, 0, -1, 0, 0, 17, 90, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, -128, 63,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -128, 64, 0, 0, 0, 0,
        0, 0, -128, 63, 0, 0, 0, 0, 0, 0, -96, 64, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, -128, 63, 0, 0, -64, 64, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, -128, 63, 0, 0, -128, 63, 2, 0, 0, 0,
        0, 0, 0, -29, -15, -15, -48, -46, -38, 13, -64, 119,
    };

    // M3G 1.0 scene: one Group with two child Groups; the child with user ID
    // 101 is aligned to the child with user ID 102 on Z and to its origin on Y.
    private static final byte[] NODE_ALIGNMENT = {
        -85, 74, 83, 82, 49, 56, 52, -69, 13, 10, 26, 10, 0, 30, 0, 0,
        0, 17, 0, 0, 0, 0, 12, 0, 0, 0, 1, 0, 0, -90, 0, 0,
        0, 116, 101, 115, 116, 0, -93, 2, 40, 17, 0, 124, 0, 0, 0, 111,
        0, 0, 0, 9, 26, 0, 0, 0, 102, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 1, 1, -1, -1, -1, -1, -1, 0, 0, 0,
        0, 0, 9, 36, 0, 0, 0, 101, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 1, 1, -1, -1, -1, -1, -1, 1, -108, -111, 2,
        0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 9, 34, 0, 0, 0,
        1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1,
        -1, -1, -1, -1, -1, 0, 2, 0, 0, 0, 3, 0, 0, 0, 2, 0,
        0, 0, 91, 18, 16, 56,
    };

    // The same one-object scene with a Z target outside the Node constants.
    private static final byte[] NODE_ALIGNMENT_INVALID = {        -85, 74, 83, 82, 49, 56, 52, -69, 13, 10, 26, 10, 0, 30, 0, 0,
        0, 17, 0, 0, 0, 0, 12, 0, 0, 0, 1, 0, 0, 96, 0, 0,
        0, 116, 101, 115, 116, 0, 93, 2, -78, 14, 0, 54, 0, 0, 0, 41,
        0, 0, 0, 9, 36, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 1, 1, -1, -1, -1, -1, -1, 1, -56, -112,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -28, 6, 18, -123,
    };

    // A Group whose serialized generic matrix has a non-affine bottom row.
    private static final byte[] NODE_TRANSFORM_INVALID = {
        -85, 74, 83, 82, 49, 56, 52, -69, 13, 10, 26, 10, 0, 30, 0, 0,
        0, 17, 0, 0, 0, 0, 12, 0, 0, 0, 1, 0, 0, -106, 0, 0, 0, 0,
        0, 0, 0, 0, -45, 0, 127, 10, 0, 108, 0, 0, 0, 95, 0, 0,
        0, 9, 90, 0, 0, 0, 7, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 1, 0, 0, -128, 63, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -128, 63, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -128, 63,
        0, 0, 0, 0, 0, 0, -128, 63, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, -128, 63, 1, 1, -1, -1, -1, -1, -1, 0, 0, 0, 0,
        0, -17, 9, 56, 53,
    };

    // Serialized ALPHA background image; Background.setImage rejects it and the
    // Loader must report an ordinary loading failure.
    private static final byte[] BACKGROUND_ALPHA = {
        -85, 74, 83, 82, 49, 56, 52, -69, 13, 10, 26, 10, 0, 30, 0, 0,
        0, 17, 0, 0, 0, 0, 12, 0, 0, 0, 1, 0, 0, -120, 0, 0,
        0, 0, 0, 0, 0, 0, -59, 0, 1, 10, 0, 94, 0, 0, 0, 81,
        0, 0, 0, 10, 31, 0, 0, 0, 7, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 96, 0, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0,
        0, 0, 1, 0, 0, 0, -1, 4, 40, 0, 0, 0, 7, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, 0, 0,
        32, 32, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 1, 0,
        0, 0, 1, 1, -69, 2, 38, -97,
    };

    // Serialized 3x2 texture image; Texture2D requires power-of-two sides and
    // the Loader must report an ordinary loading failure.
    private static final byte[] TEXTURE_NPOT = {
        -85, 74, 83, 82, 49, 56, 52, -69, 13, 10, 26, 10, 0, 30, 0, 0,
        0, 17, 0, 0, 0, 0, 12, 0, 0, 0, 1, 0, 0, -117, 0, 0,
        0, 0, 0, 0, 0, 0, -56, 0, 28, 10, 0, 97, 0, 0, 0, 84,
        0, 0, 0, 10, 48, 0, 0, 0, 7, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 99, 0, 3, 0, 0, 0, 2, 0, 0, 0, 0, 0,
        0, 0, 18, 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,
        10, 11, 12, 13, 14, 15, 16, 17, 17, 26, 0, 0, 0, 7, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, 0, 0, 0,
        0, 0, -29, -15, -15, -48, -46, -91, 6, -85, -99,
    };

    private int failures;

    private void check(String scenario, boolean passed) {
        if (!passed) {
            failures++;
            System.out.println("PM-M3G-ANIMATION " + scenario + " wrong");
        }
    }

    private static AnimationTrack track(int property, float[] value, float weight) {
        KeyframeSequence sequence = new KeyframeSequence(1, value.length, KeyframeSequence.STEP);
        sequence.setKeyframe(0, 0, value);
        sequence.setDuration(1);
        AnimationController controller = new AnimationController();
        controller.setWeight(weight);
        AnimationTrack track = new AnimationTrack(sequence, property);
        track.setController(controller);
        return track;
    }

    private static void add(Object3D object, int property, float[] value) {
        object.addAnimationTrack(track(property, value, 1));
    }

    private void propertyValues() {
        Material material = new Material();
        add(material, AnimationTrack.DIFFUSE_COLOR, RED);
        add(material, AnimationTrack.ALPHA, new float[] { .5f });
        add(material, AnimationTrack.AMBIENT_COLOR, new float[] { 0, 1, 0 });
        add(material, AnimationTrack.EMISSIVE_COLOR, new float[] { 0, 0, 1 });
        add(material, AnimationTrack.SPECULAR_COLOR, RED);
        add(material, AnimationTrack.SHININESS, new float[] { 200 });
        material.animate(0);
        check("material properties", material.getColor(Material.DIFFUSE) == 0x80ff0000 &&
              material.getColor(Material.AMBIENT) == 0x00ff00 &&
              material.getColor(Material.EMISSIVE) == 0x0000ff &&
              material.getColor(Material.SPECULAR) == 0xff0000 &&
              material.getShininess() == 128);

        Background background = new Background();
        add(background, AnimationTrack.COLOR, RED);
        add(background, AnimationTrack.ALPHA, new float[] { .5f });
        add(background, AnimationTrack.CROP, new float[] { 3, 4, 5, 6 });
        background.animate(0);
        check("background properties", background.getColor() == 0x80ff0000 &&
              background.getCropX() == 3 && background.getCropY() == 4 &&
              background.getCropWidth() == 5 && background.getCropHeight() == 6);

        Fog fog = new Fog();
        add(fog, AnimationTrack.COLOR, RED);
        add(fog, AnimationTrack.DENSITY, new float[] { .25f });
        add(fog, AnimationTrack.NEAR_DISTANCE, new float[] { 2 });
        add(fog, AnimationTrack.FAR_DISTANCE, new float[] { 9 });
        fog.animate(0);
        check("fog properties", fog.getColor() == 0xff0000 && fog.getDensity() == .25f &&
              fog.getNearDistance() == 2 && fog.getFarDistance() == 9);

        Light light = new Light();
        add(light, AnimationTrack.COLOR, RED);
        add(light, AnimationTrack.INTENSITY, new float[] { -.25f });
        add(light, AnimationTrack.SPOT_ANGLE, new float[] { 30 });
        add(light, AnimationTrack.SPOT_EXPONENT, new float[] { 7 });
        light.animate(0);
        check("light properties", light.getColor() == 0xff0000 &&
              light.getIntensity() == -.25f && light.getSpotAngle() == 30 &&
              light.getSpotExponent() == 7);

        VertexBuffer vertices = new VertexBuffer();
        add(vertices, AnimationTrack.COLOR, RED);
        add(vertices, AnimationTrack.ALPHA, new float[] { 0 });
        vertices.animate(0);
        check("vertex color and alpha", vertices.getDefaultColor() == 0x00ff0000);

        Texture2D texture = new Texture2D(new Image2D(Image2D.RGB, 2, 2));
        add(texture, AnimationTrack.COLOR, RED);
        texture.animate(0);
        check("texture blend color", texture.getBlendColor() == 0xff0000);
    }

    private void weightedTracks() {
        Group group = new Group();
        group.addAnimationTrack(track(AnimationTrack.TRANSLATION, new float[] { 4, 0, 0 }, .25f));
        group.addAnimationTrack(track(AnimationTrack.TRANSLATION, new float[] { 8, 0, 0 }, .75f));
        group.addAnimationTrack(track(AnimationTrack.TRANSLATION, new float[] { 100, 0, 0 }, 0));
        group.animate(0);
        float[] translation = new float[3];
        group.getTranslation(translation);
        check("active controller weights", translation[0] == 7 && translation[1] == 0 &&
              translation[2] == 0);
    }

    private void trackAttachment() {
        Group group = new Group();
        AnimationTrack uniform = track(AnimationTrack.SCALE, new float[] { 2 }, 1);
        group.addAnimationTrack(uniform);
        try {
            group.addAnimationTrack(uniform);
            check("duplicate track rejection", false);
        } catch (IllegalArgumentException expected) {
        }
        try {
            add(group, AnimationTrack.SCALE, new float[] { 1, 2, 3 });
            check("mixed keyframe sizes rejection", false);
        } catch (IllegalArgumentException expected) {
        }
        try {
            add(new Material(), AnimationTrack.TRANSLATION, RED);
            check("incompatible property rejection", false);
        } catch (IllegalArgumentException expected) {
        }
        try {
            track(AnimationTrack.ALPHA, new float[] { .5f, 1 }, 1);
            check("incompatible sequence size rejection", false);
        } catch (IllegalArgumentException expected) {
        }
        group.animate(0);
        float[] scale = new float[3];
        group.getScale(scale);
        check("uniform scale track remains", group.getAnimationTrackCount() == 1 &&
              scale[0] == 2 && scale[1] == 2 && scale[2] == 2);
    }

    private void cameraAnimation() {
        Camera camera = new Camera();
        AnimationTrack field = track(AnimationTrack.FIELD_OF_VIEW, new float[] { 200 }, 1);
        camera.addAnimationTrack(field);
        add(camera, AnimationTrack.NEAR_DISTANCE, new float[] { -1 });
        add(camera, AnimationTrack.FAR_DISTANCE, new float[] { 3 });
        camera.animate(0);
        float[] projection = { 7, 8, 9, 10 };
        check("generic projection keeps parameters", camera.getProjection(projection) ==
              Camera.GENERIC && projection[0] == 7 && projection[1] == 8 &&
              projection[2] == 9 && projection[3] == 10);
        camera.setPerspective(45, 1, 2, 10);
        camera.animate(0);
        camera.getProjection(projection);
        check("perspective clamping", projection[0] > 179 && projection[0] < 180 &&
              projection[2] == Float.MIN_VALUE && projection[3] == 3);

        camera = new Camera();
        camera.setParallel(4, 1, 1, 2);
        add(camera, AnimationTrack.NEAR_DISTANCE, new float[] { 4 });
        add(camera, AnimationTrack.FAR_DISTANCE, new float[] { 5 });
        camera.animate(0);
        camera.getProjection(projection);
        check("animated planes update together", projection[2] == 4 && projection[3] == 5);

        camera.setParallel(4, 1, 3, 2);
        camera.getProjection(projection);
        check("reversed planes", projection[2] == 3 && projection[3] == 2);
        camera.setParallel(4, 1, 2, 2);
        check("equal planes render no pixels", center(quad(new Appearance()), camera) == 0);
        try {
            camera.getProjection(new Transform());
            check("matrix unavailable for equal planes", false);
        } catch (ArithmeticException expected) {
        }
    }

    private void serializedSprite() throws IOException {
        Object3D[] roots = Loader.load(SPRITE_SCENE, 0);
        if (roots.length != 1 || !(roots[0] instanceof Sprite3D)) {
            check("sprite root", false);
            return;
        }
        Sprite3D sprite = (Sprite3D) roots[0];
        float[] translation = new float[3];
        float[] scale = new float[3];
        sprite.getTranslation(translation);
        sprite.getScale(scale);
        check("loaded sprite node", sprite.getUserID() == 42 && sprite.isScaled() &&
              sprite.isRenderingEnabled() && !sprite.isPickingEnabled() &&
              sprite.getAlphaFactor() == .5019608f && sprite.getScope() == 7 &&
              translation[0] == 3 && translation[1] == -2 && translation[2] == 4 &&
              scale[0] == 2 && scale[1] == 1 && scale[2] == 1);
        check("loaded sprite references and crop", sprite.getImage().getUserID() == 6 &&
              sprite.getAppearance() != null && sprite.getAppearance().getUserID() == 9 &&
              sprite.getCropX() == 1 && sprite.getCropY() == 0 &&
              sprite.getCropWidth() == -1 && sprite.getCropHeight() == 1);
        Object userObject = sprite.getUserObject();
        check("loaded sprite has user parameters", userObject instanceof Hashtable);
        if (userObject instanceof Hashtable) {
            Hashtable parameters = (Hashtable) userObject;
            byte[] text = (byte[]) parameters.get(new Integer(7));
            byte[] binary = (byte[]) parameters.get(new Integer(0x8fedcba9));
            check("loaded user parameter IDs and bytes", parameters.size() == 2 &&
                  text != null && text.length == 3 &&
                  text[0] == '3' && text[1] == '2' && text[2] == '0' &&
                  binary != null && binary.length == 2 && binary[0] == 0 && binary[1] == (byte) 0xfe);
        }
        check("loaded image without user parameters", sprite.getImage().getUserObject() == null);
        add(sprite, AnimationTrack.CROP, new float[] { 0, 1 });
        sprite.animate(0);
        check("two-component sprite crop", sprite.getCropX() == 0 && sprite.getCropY() == 1 &&
              sprite.getCropWidth() == -1 && sprite.getCropHeight() == 1);
    }

    private static TriangleStripArray strip() {
        return new TriangleStripArray(0, new int[] { 4 });
    }

    private static VertexBuffer square() {
        VertexArray positions = new VertexArray(4, 3, 1);
        positions.set(0, 4, new byte[] { -1, 1, 0, -1, -1, 0, 1, 1, 0, 1, -1, 0 });
        VertexArray coordinates = new VertexArray(4, 2, 1);
        coordinates.set(0, 4, new byte[] { 0, 0, 0, 1, 1, 0, 1, 1 });
        VertexArray normals = new VertexArray(4, 3, 1);
        normals.set(0, 4, new byte[] { 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1 });
        VertexBuffer vertices = new VertexBuffer();
        vertices.setPositions(positions, 1, null);
        vertices.setNormals(normals);
        vertices.setTexCoords(0, coordinates, 1, null);
        vertices.setTexCoords(1, coordinates, 1, null);
        return vertices;
    }

    private static Mesh quad(Appearance look) {
        return new Mesh(square(), strip(), look);
    }

    private static int center(Mesh mesh, Camera camera) {
        Image target = DirectUtils.createImage(10, 10, 0);
        Graphics3D renderer = Graphics3D.getInstance();
        renderer.bindTarget(target.getGraphics());
        try {
            renderer.clear(null);
            renderer.setCamera(camera, null);
            renderer.render(mesh, null);
        } finally {
            renderer.releaseTarget();
        }
        int[] pixel = new int[1];
        target.getRGB(pixel, 0, 1, 5, 5, 1, 1);
        return pixel[0];
    }

    private static Texture2D texture(byte red, byte blue) {
        Image2D image = new Image2D(Image2D.RGB, 1, 1, new byte[] { red, 0, blue });
        Texture2D texture = new Texture2D(image);
        texture.setBlending(Texture2D.FUNC_REPLACE);
        return texture;
    }

    private void twoTextures() {
        Appearance look = new Appearance();
        look.setTexture(0, texture((byte) 255, (byte) 0));
        look.setTexture(1, texture((byte) 0, (byte) 255));
        check("two texture units draw in order", center(quad(look), new Camera()) == 0xff0000ff);
    }

    private void imageCopyAndZeroBone() {
        Image source = Image.createImage(2, 2);
        Graphics graphics = source.getGraphics();
        graphics.setColor(0xff0000);
        graphics.fillRect(0, 0, 2, 2);
        Image2D copied = new Image2D(Image2D.RGB, source);
        graphics.setColor(0x0000ff);
        graphics.fillRect(0, 0, 2, 2);
        Appearance textured = new Appearance();
        Texture2D texture = new Texture2D(copied);
        texture.setBlending(Texture2D.FUNC_REPLACE);
        textured.setTexture(0, texture);
        check("image copied at construction", center(quad(textured), new Camera()) == 0xffff0000);

        Group skeleton = new Group();
        Group bone = new Group();
        skeleton.addChild(bone);
        Appearance lit = new Appearance();
        lit.setMaterial(new Material());
        SkinnedMesh mesh = new SkinnedMesh(square(), strip(), lit, skeleton);
        mesh.addTransform(bone, 1, 0, 4);
        bone.setScale(0, 0, 0);
        try {
            center(mesh, new Camera());
        } catch (ArithmeticException singular) {
            check("zero-scale bone", false);
        }
    }

    private void morphing() {
        MorphingMesh mesh = new MorphingMesh(square(), new VertexBuffer[] { square(), square() },
                                             strip(), new Appearance());
        mesh.setWeights(new float[] { 0, 1 });
        add(mesh, AnimationTrack.MORPH_WEIGHTS, new float[] { .75f });
        mesh.animate(0);
        float[] weights = new float[2];
        mesh.getWeights(weights);
        check("missing morph weights are zero", weights[0] == .75f && weights[1] == 0);
    }

    private static boolean near(float actual, float expected) {
        return Math.abs(actual - expected) <= .0001f;
    }

    private static void animate(Object3D object, KeyframeSequence sequence, int property, int time) {
        AnimationTrack track = new AnimationTrack(sequence, property);
        track.setController(new AnimationController());
        object.addAnimationTrack(track);
        object.animate(time);
    }

    private static void animateAtPosition(Object3D object, KeyframeSequence sequence,
                                          int property, float position) {
        AnimationController controller = new AnimationController();
        controller.setPosition(position, 0);
        AnimationTrack track = new AnimationTrack(sequence, property);
        track.setController(controller);
        object.addAnimationTrack(track);
        object.animate(0);
    }

    private void expectAnimateFailure(KeyframeSequence sequence, String scenario) {
        Light light = new Light();
        try {
            animate(light, sequence, AnimationTrack.INTENSITY, 5);
            check("deferred validation " + scenario, false);
        } catch (IllegalStateException expected) {
        }
    }

    private void deferredValidation() {
        KeyframeSequence unset = new KeyframeSequence(1, 1, KeyframeSequence.STEP);
        unset.setKeyframe(0, 0, new float[] { 7 });
        expectAnimateFailure(unset, "duration unset");

        KeyframeSequence shortDuration = new KeyframeSequence(2, 1, KeyframeSequence.LINEAR);
        shortDuration.setKeyframe(0, 0, new float[] { 0 });
        shortDuration.setKeyframe(1, 100, new float[] { 100 });
        shortDuration.setDuration(50);
        expectAnimateFailure(shortDuration, "duration before last key");

        KeyframeSequence decreasing = new KeyframeSequence(2, 1, KeyframeSequence.LINEAR);
        decreasing.setKeyframe(0, 100, new float[] { 1 });
        decreasing.setKeyframe(1, 0, new float[] { 2 });
        decreasing.setDuration(100);
        expectAnimateFailure(decreasing, "decreasing key times");
    }

    private void keyframeInterpolation() {
        KeyframeSequence loop = new KeyframeSequence(2, 3, KeyframeSequence.LINEAR);
        loop.setKeyframe(0, 20, new float[] { 20, 0, 0 });
        loop.setKeyframe(1, 80, new float[] { 80, 0, 0 });
        loop.setDuration(100);
        loop.setRepeatMode(KeyframeSequence.LOOP);
        Group loopGroup = new Group();
        animate(loopGroup, loop, AnimationTrack.TRANSLATION, 0);
        float[] value = new float[3];
        loopGroup.getTranslation(value);
        check("loop seam before first key", near(value[0], 50));
        loopGroup.animate(90);
        loopGroup.getTranslation(value);
        check("loop seam after last key", near(value[0], 65));
        Group negative = new Group();
        animate(negative, loop, AnimationTrack.TRANSLATION, -100);
        negative.getTranslation(value);
        check("loop seam negative time", near(value[0], 50));

        KeyframeSequence spline = new KeyframeSequence(2, 1, KeyframeSequence.SPLINE);
        spline.setKeyframe(0, 0, new float[] { 0 });
        spline.setKeyframe(1, 100, new float[] { 1 });
        spline.setDuration(100);
        Light edge = new Light();
        animate(edge, spline, AnimationTrack.INTENSITY, 25);
        check("spline constant endpoint tangents", near(edge.getIntensity(), .15625f));

        KeyframeSequence irregular = new KeyframeSequence(4, 1, KeyframeSequence.SPLINE);
        irregular.setKeyframe(0, 0, new float[] { 0 });
        irregular.setKeyframe(1, 10, new float[] { 10 });
        irregular.setKeyframe(2, 30, new float[] { 30 });
        irregular.setKeyframe(3, 60, new float[] { 60 });
        irregular.setDuration(60);
        Light uneven = new Light();
        animate(uneven, irregular, AnimationTrack.INTENSITY, 20);
        check("spline irregular keyframe timing", near(uneven.getIntensity(), 20));

        KeyframeSequence slerp = new KeyframeSequence(2, 4, KeyframeSequence.SLERP);
        slerp.setKeyframe(0, 0, new float[] { 0, 0, 0, 1 });
        slerp.setKeyframe(1, 100, new float[] { 0, 0, .8660254f, -.5f });
        slerp.setDuration(100);
        Group rotated = new Group();
        animate(rotated, slerp, AnimationTrack.ORIENTATION, 50);
        Transform transform = new Transform();
        float[] matrix = new float[16];
        rotated.getCompositeTransform(transform);
        transform.get(matrix);
        check("slerp signed path", near(matrix[0], -.5f) && near(matrix[4], .8660254f));

        KeyframeSequence squad = new KeyframeSequence(2, 4, KeyframeSequence.SQUAD);
        squad.setKeyframe(0, 0, new float[] { 0, 0, 0, 1 });
        squad.setKeyframe(1, 100, new float[] { 0, 0, .70710677f, .70710677f });
        squad.setDuration(100);
        Group cubic = new Group();
        animate(cubic, squad, AnimationTrack.ORIENTATION, 25);
        cubic.getCompositeTransform(transform);
        transform.get(matrix);
        check("squad cubic curve", near(matrix[0], .97003126f) && near(matrix[4], .2429802f));

        float sin179 = (float) Math.sin(Math.PI * 179 / 180);
        float cos179 = (float) Math.cos(Math.PI * 179 / 180);
        KeyframeSequence nearOpposite = new KeyframeSequence(2, 4, KeyframeSequence.SLERP);
        nearOpposite.setKeyframe(0, 0, new float[] { 0, 0, 0, 1 });
        nearOpposite.setKeyframe(1, 100, new float[] { 0, 0, sin179, cos179 });
        nearOpposite.setDuration(100);
        Group opposite = new Group();
        animate(opposite, nearOpposite, AnimationTrack.ORIENTATION, 50);
        opposite.getCompositeTransform(transform);
        transform.get(matrix);
        check("slerp near antipodal midpoint", near(matrix[0], cos179) &&
              near(matrix[4], sin179));

        KeyframeSequence roundedOpposite = new KeyframeSequence(2, 4, KeyframeSequence.SLERP);
        roundedOpposite.setKeyframe(0, 0, new float[] { 0, 0, 0, 1 });
        roundedOpposite.setKeyframe(1, 100, new float[] { 0, 0, .0001f, -1 });
        roundedOpposite.setDuration(100);
        Group rounded = new Group();
        animate(rounded, roundedOpposite, AnimationTrack.ORIENTATION, 50);
        rounded.getCompositeTransform(transform);
        transform.get(matrix);
        check("slerp rounded antipodal dot", near(matrix[0], -1) &&
              Math.abs(matrix[4] - .0001f) <= 1e-6f);

        KeyframeSequence tinyRemainder = new KeyframeSequence(2, 1, KeyframeSequence.LINEAR);
        tinyRemainder.setKeyframe(0, 0, new float[] { 0 });
        tinyRemainder.setKeyframe(1, 100, new float[] { 1 });
        tinyRemainder.setDuration(100);
        tinyRemainder.setRepeatMode(KeyframeSequence.LOOP);
        Light tinyLight = new Light();
        animateAtPosition(tinyLight, tinyRemainder, AnimationTrack.INTENSITY, -.000001f);
        check("loop tiny negative remainder", near(tinyLight.getIntensity(), 1));

        KeyframeSequence tinyStep = new KeyframeSequence(3, 1, KeyframeSequence.STEP);
        tinyStep.setKeyframe(0, 0, new float[] { 0 });
        tinyStep.setKeyframe(1, 50, new float[] { 5 });
        tinyStep.setKeyframe(2, 100, new float[] { 1 });
        tinyStep.setDuration(100);
        tinyStep.setRepeatMode(KeyframeSequence.LOOP);
        Light stepLight = new Light();
        animateAtPosition(stepLight, tinyStep, AnimationTrack.INTENSITY, -.000001f);
        check("loop tiny remainder step seam side", near(stepLight.getIntensity(), 5));

        KeyframeSequence stepTinyDouble = new KeyframeSequence(2, 1, KeyframeSequence.STEP);
        stepTinyDouble.setKeyframe(0, 0, new float[] { 5 });
        stepTinyDouble.setKeyframe(1, 100, new float[] { 9 });
        stepTinyDouble.setDuration(100);
        stepTinyDouble.setRepeatMode(KeyframeSequence.LOOP);
        Light stepDoubleLight = new Light();
        animateAtPosition(stepDoubleLight, stepTinyDouble, AnimationTrack.INTENSITY, -1e-20f);
        check("loop tiny remainder left limit", near(stepDoubleLight.getIntensity(), 5));

        KeyframeSequence linearSeam = new KeyframeSequence(2, 1, KeyframeSequence.LINEAR);
        linearSeam.setKeyframe(0, 20, new float[] { 0 });
        linearSeam.setKeyframe(1, 80, new float[] { 1 });
        linearSeam.setDuration(100);
        linearSeam.setRepeatMode(KeyframeSequence.LOOP);
        Light linearLight = new Light();
        animateAtPosition(linearLight, linearSeam, AnimationTrack.INTENSITY, -1e-20f);
        check("loop seam left limit ratio", near(linearLight.getIntensity(), .5f));

        KeyframeSequence endpointGroup = new KeyframeSequence(3, 1, KeyframeSequence.LINEAR);
        endpointGroup.setKeyframe(0, 0, new float[] { 0 });
        endpointGroup.setKeyframe(1, 100, new float[] { 1 });
        endpointGroup.setKeyframe(2, 100, new float[] { 2 });
        endpointGroup.setDuration(100);
        endpointGroup.setRepeatMode(KeyframeSequence.LOOP);
        Light groupLight = new Light();
        animateAtPosition(groupLight, endpointGroup, AnimationTrack.INTENSITY, -1e-20f);
        check("loop coincident endpoint approach", near(groupLight.getIntensity(), 1));

        KeyframeSequence allCoincident = new KeyframeSequence(2, 1, KeyframeSequence.STEP);
        allCoincident.setKeyframe(0, 100, new float[] { 5 });
        allCoincident.setKeyframe(1, 100, new float[] { 9 });
        allCoincident.setDuration(100);
        allCoincident.setRepeatMode(KeyframeSequence.LOOP);
        Light constantLight = new Light();
        animateAtPosition(constantLight, allCoincident, AnimationTrack.INTENSITY, -1e-6f);
        check("loop all coincident near seam", near(constantLight.getIntensity(), 9));
        Light roundedLight = new Light();
        animateAtPosition(roundedLight, allCoincident, AnimationTrack.INTENSITY, -1e-20f);
        check("loop all coincident rounded seam", near(roundedLight.getIntensity(), 9));
        Light ratioLight = new Light();
        animateAtPosition(ratioLight, allCoincident, AnimationTrack.INTENSITY, -1e-14f);
        check("loop all coincident ratio rounding", near(ratioLight.getIntensity(), 9));
        Light exactLight = new Light();
        animateAtPosition(exactLight, allCoincident, AnimationTrack.INTENSITY, 0);
        check("loop all coincident exact key", near(exactLight.getIntensity(), 9));

        KeyframeSequence splineSeam = new KeyframeSequence(3, 1, KeyframeSequence.SPLINE);
        splineSeam.setKeyframe(0, 20, new float[] { 0 });
        splineSeam.setKeyframe(1, 50, new float[] { 1 });
        splineSeam.setKeyframe(2, 80, new float[] { 4 });
        splineSeam.setDuration(100);
        splineSeam.setRepeatMode(KeyframeSequence.LOOP);
        Light splineLight = new Light();
        animate(splineLight, splineSeam, AnimationTrack.INTENSITY, 0);
        check("spline seam previous cycle tangent", near(splineLight.getIntensity(), 15f / 7f));

        KeyframeSequence squadSeam = new KeyframeSequence(3, 4, KeyframeSequence.SQUAD);
        squadSeam.setKeyframe(0, 20, new float[] { 0, 0, 0, 1 });
        squadSeam.setKeyframe(1, 50, new float[] { 0, 0,
            (float) Math.sin(Math.PI * 7 / 180), (float) Math.cos(Math.PI * 7 / 180) });
        squadSeam.setKeyframe(2, 80, new float[] { 0, 0,
            (float) Math.sin(Math.PI * 28 / 180), (float) Math.cos(Math.PI * 28 / 180) });
        squadSeam.setDuration(100);
        squadSeam.setRepeatMode(KeyframeSequence.LOOP);
        Group squadGroup = new Group();
        animate(squadGroup, squadSeam, AnimationTrack.ORIENTATION, 0);
        squadGroup.getCompositeTransform(transform);
        transform.get(matrix);
        check("squad seam previous cycle tangent", near(matrix[0], (float) Math.cos(Math.PI / 6)) &&
              near(matrix[4], .5f));

        KeyframeSequence hugeKey = new KeyframeSequence(1, 4, KeyframeSequence.SLERP);
        hugeKey.setKeyframe(0, 0, new float[] { 0, 0, 1e20f, 1e20f });
        hugeKey.setDuration(1);
        float[] huge = new float[4];
        hugeKey.getKeyframe(0, huge);
        check("slerp huge keyframe normalization", near(huge[2], .70710677f) &&
              near(huge[3], .70710677f));
        Group hugeGroup = new Group();
        animate(hugeGroup, hugeKey, AnimationTrack.ORIENTATION, 0);
        hugeGroup.getCompositeTransform(transform);
        transform.get(matrix);
        check("slerp huge keyframe orientation", near(matrix[0], 0) && near(matrix[4], 1));

        KeyframeSequence tinyOpposite = new KeyframeSequence(2, 4, KeyframeSequence.SLERP);
        tinyOpposite.setKeyframe(0, 0, new float[] { 0, 0, 0, 1 });
        tinyOpposite.setKeyframe(1, 100, new float[] { 0, 0, 1e-30f, -1 });
        tinyOpposite.setDuration(100);
        Group tinyGroup = new Group();
        animate(tinyGroup, tinyOpposite, AnimationTrack.ORIENTATION, 50);
        tinyGroup.getCompositeTransform(transform);
        transform.get(matrix);
        check("slerp tiny antipodal midpoint", near(matrix[0], -1) && near(matrix[4], 0));

        KeyframeSequence wideTimeline = new KeyframeSequence(2, 1, KeyframeSequence.SPLINE);
        wideTimeline.setKeyframe(0, 800000000, new float[] { 0 });
        wideTimeline.setKeyframe(1, 1200000000, new float[] { 1 });
        wideTimeline.setDuration(1600000000);
        wideTimeline.setRepeatMode(KeyframeSequence.LOOP);
        Light wideLight = new Light();
        animate(wideLight, wideTimeline, AnimationTrack.INTENSITY, 1500000000);
        check("spline wide timeline seam", near(wideLight.getIntensity(), .84375f));

        KeyframeSequence normalized = new KeyframeSequence(1, 4, KeyframeSequence.SLERP);
        normalized.setKeyframe(0, 0, new float[] { 0, 0, 0, 2 });
        float[] quaternion = new float[4];
        normalized.getKeyframe(0, quaternion);
        check("slerp keyframe normalized on set", near(quaternion[3], 1));

        KeyframeSequence step = new KeyframeSequence(3, 1, KeyframeSequence.STEP);
        step.setKeyframe(0, 0, new float[] { 1 });
        step.setKeyframe(1, 0, new float[] { 2 });
        step.setKeyframe(2, 10, new float[] { 3 });
        step.setDuration(10);
        Light first = new Light();
        animate(first, step, AnimationTrack.INTENSITY, 0);
        check("step coincident first key", near(first.getIntensity(), 2));

        KeyframeSequence middle = new KeyframeSequence(4, 1, KeyframeSequence.STEP);
        middle.setKeyframe(0, 0, new float[] { 1 });
        middle.setKeyframe(1, 5, new float[] { 2 });
        middle.setKeyframe(2, 5, new float[] { 3 });
        middle.setKeyframe(3, 10, new float[] { 4 });
        middle.setDuration(10);
        Light interior = new Light();
        animate(interior, middle, AnimationTrack.INTENSITY, 5);
        check("step coincident interior key", near(interior.getIntensity(), 3));

        KeyframeSequence circular = new KeyframeSequence(3, 3, KeyframeSequence.LINEAR);
        circular.setKeyframe(0, 30, new float[] { 60, 0, 0 });
        circular.setKeyframe(1, 0, new float[] { 0, 0, 0 });
        circular.setKeyframe(2, 20, new float[] { 30, 0, 0 });
        circular.setDuration(40);
        circular.setValidRange(1, 0);
        Group wrapped = new Group();
        animate(wrapped, circular, AnimationTrack.TRANSLATION, 10);
        wrapped.getTranslation(value);
        check("wrapped valid range order", near(value[0], 15));
    }

    private void serializedTextureTransform() throws IOException {
        Object3D[] roots = Loader.load(TEXTURE_COMPONENTS, 0);
        if (roots.length != 1 || !(roots[0] instanceof Texture2D)) {
            check("texture component root", false);
            return;
        }
        Texture2D texture = (Texture2D) roots[0];
        float[] translation = new float[3];
        texture.getTranslation(translation);
        check("loaded texture translation", translation[0] == 2 &&
              translation[1] == 0 && translation[2] == 0);

        KeyframeSequence sequence = new KeyframeSequence(1, 3, KeyframeSequence.LINEAR);
        sequence.setDuration(1);
        sequence.setKeyframe(0, 0, new float[] { 5, 0, 0 });
        animate(texture, sequence, AnimationTrack.TRANSLATION, 0);
        Transform transform = new Transform();
        float[] matrix = new float[16];
        texture.getCompositeTransform(transform);
        transform.get(matrix);
        check("animated texture translation", near(matrix[3], 5));

        Object3D[] projectiveRoots = Loader.load(TEXTURE_PROJECTIVE, 0);
        if (projectiveRoots.length != 1 || !(projectiveRoots[0] instanceof Texture2D)) {
            check("projective texture root", false);
            return;
        }
        Texture2D projective = (Texture2D) projectiveRoots[0];
        projective.getTransform(transform);
        transform.get(matrix);
        check("loaded projective texture matrix",
              matrix[3] == 4 && matrix[7] == 5 && matrix[11] == 6 &&
              matrix[12] == 0 && matrix[13] == 0 && matrix[14] == 1 && matrix[15] == 1);
        projective.getTranslation(translation);
        check("projective texture has no component translation",
              translation[0] == 0 && translation[1] == 0 && translation[2] == 0);
    }

    private static float[] composite(Transformable object) {
        Transform transform = new Transform();
        object.getCompositeTransform(transform);
        float[] matrix = new float[16];
        transform.get(matrix);
        return matrix;
    }

    private static boolean sameMatrix(float[] actual, float[] expected, float tolerance) {
        for (int i = 0; i < 16; i++) {
            if (!(Math.abs(actual[i] - expected[i]) <= tolerance)) return false;
        }
        return true;
    }

    private static boolean mapsAxis(float[] matrix, int axis, float x, float y, float z) {
        return near(matrix[axis], x) && near(matrix[4 + axis], y) && near(matrix[8 + axis], z);
    }

    private void frameAlignment() {
        Group root = new Group();
        Group reference = new Group();
        Group aligned = new Group();
        root.addChild(reference);
        root.addChild(aligned);
        reference.setOrientation(30, 1, 2, 3);
        aligned.setAlignment(reference, Node.Z_AXIS, reference, Node.Y_AXIS);
        root.align(null);
        float[] matrix = composite(aligned);
        check("two-axis alignment matches reference frame",
              sameMatrix(matrix, composite(reference), .0001f));

        Group zOnly = new Group();
        root.addChild(zOnly);
        zOnly.setAlignment(reference, Node.Z_AXIS, null, Node.NONE);
        root.align(null);
        float[] referenceMatrix = composite(reference);
        check("single Z alignment", mapsAxis(composite(zOnly), 2,
              referenceMatrix[2], referenceMatrix[6], referenceMatrix[10]));

        Group yOnly = new Group();
        root.addChild(yOnly);
        yOnly.setAlignment(null, Node.NONE, reference, Node.Y_AXIS);
        root.align(null);
        check("single Y alignment", mapsAxis(composite(yOnly), 1,
              referenceMatrix[1], referenceMatrix[5], referenceMatrix[9]));
    }

    private void originAlignment() {
        Group root = new Group();
        Group reference = new Group();
        Group point = new Group();
        root.addChild(reference);
        root.addChild(point);
        reference.setTranslation(10, 0, 0);
        point.setAlignment(reference, Node.ORIGIN, null, Node.NONE);
        root.align(null);
        check("origin target direction", mapsAxis(composite(point), 2, 1, 0, 0));

        point.setTranslation(20, 0, 0);
        root.align(null);
        check("origin target subtracts node translation",
              mapsAxis(composite(point), 2, -1, 0, 0));

        Transform generic = new Transform();
        generic.postRotate(45, 0, 0, 1);
        generic.postTranslate(1, 2, 3);
        point.setScale(2, 3, 4);
        point.setOrientation(90, 1, 0, 0);
        point.setTransform(generic);
        root.align(null);
        Transform expected = new Transform();
        expected.postTranslate(20, 0, 0);
        expected.postRotate(-90, 0, 1, 0);
        expected.postScale(2, 3, 4);
        expected.postMultiply(generic);
        float[] expectedMatrix = new float[16];
        expected.get(expectedMatrix);
        check("alignment ignores scale, matrix and old orientation",
              sameMatrix(composite(point), expectedMatrix, .0001f));

        Group oppositeReference = new Group();
        Group opposite = new Group();
        root.addChild(oppositeReference);
        root.addChild(opposite);
        oppositeReference.setTranslation(20, 0, -5);
        opposite.setTranslation(20, 0, 0);
        opposite.setAlignment(oppositeReference, Node.ORIGIN, null, Node.NONE);
        root.align(null);
        float[] first = composite(opposite);
        root.align(null);
        check("opposite Z target deterministic",
              sameMatrix(first, composite(opposite), 0) &&
              mapsAxis(first, 2, 0, 0, -1));

        Group nearReference = new Group();
        Group nearOpposite = new Group();
        root.addChild(nearReference);
        root.addChild(nearOpposite);
        nearReference.setTranslation(.0002f, 0, -1);
        nearOpposite.setAlignment(nearReference, Node.ORIGIN, null, Node.NONE);
        root.align(null);
        check("near opposite target keeps its direction",
              mapsAxis(composite(nearOpposite), 2, .0002f, 0, -1));
    }

    private void alignmentDescendants() {
        Group root = new Group();
        Group middle = new Group();
        Group leaf = new Group();
        root.addChild(middle);
        middle.addChild(leaf);
        middle.setOrientation(90, 0, 1, 0);
        leaf.setOrientation(45, 1, 0, 0);
        leaf.setAlignment(null, Node.Z_AXIS, null, Node.NONE);
        root.align(null);
        check("null reference uses the align receiver",
              mapsAxis(composite(leaf), 2, -1, 0, 0));

        Group skeleton = new Group();
        Group bone = new Group();
        skeleton.addChild(bone);
        bone.setOrientation(90, 1, 0, 0);
        bone.setAlignment(null, Node.Z_AXIS, null, Node.NONE);
        SkinnedMesh mesh = new SkinnedMesh(square(), strip(), new Appearance(), skeleton);
        mesh.align(null);
        check("alignment includes the skinned skeleton",
              mapsAxis(composite(bone), 2, 0, 0, 1));
    }

    private void alignmentReferences() {
        Group root = new Group();
        Group aligned = new Group();
        Group target = new Group();
        target.setUserID(77);
        aligned.setAlignment(target, Node.Z_AXIS, null, Node.NONE);
        root.addChild(aligned);
        check("alignment is not a direct reference",
              root.getReferences(null) == 1 && aligned.getReferences(null) == 0 &&
              root.find(77) == null);
    }

    private void alignmentErrors() {
        Group root = new Group();
        Group node = new Group();
        Group foreign = new Group();
        root.addChild(node);
        try {
            node.align(foreign);
            check("alignment foreign reference", false);
        } catch (IllegalArgumentException expected) {
        }

        node.setAlignment(foreign, Node.Z_AXIS, null, Node.NONE);
        try {
            root.align(null);
            check("alignment reference outside scene", false);
        } catch (IllegalStateException expected) {
        }

        node.setAlignment(null, Node.Z_AXIS, null, Node.NONE);
        try {
            node.align(null);
            check("null reference to itself", false);
        } catch (IllegalStateException expected) {
        }

        Group child = new Group();
        root.addChild(child);
        root.setAlignment(child, Node.Z_AXIS, null, Node.NONE);
        try {
            root.align(null);
            check("alignment to descendant", false);
        } catch (IllegalStateException expected) {
        }
        root.setAlignment(null, Node.NONE, null, Node.NONE);

        try {
            node.setAlignment(foreign, Node.Z_AXIS, foreign, Node.Z_AXIS);
            check("duplicate alignment target", false);
        } catch (IllegalArgumentException expected) {
        }
        try {
            node.setAlignment(null, Node.Z_AXIS, null, Node.Z_AXIS);
            check("duplicate null alignment target", false);
        } catch (IllegalArgumentException expected) {
        }
        try {
            node.setAlignment(null, 143, null, Node.NONE);
            check("alignment target range", false);
        } catch (IllegalArgumentException expected) {
        }
        node.setAlignment(foreign, Node.Z_AXIS, foreign, Node.ORIGIN);
        check("same reference with different targets",
              node.getAlignmentReference(Node.Z_AXIS) == foreign &&
              node.getAlignmentTarget(Node.Z_AXIS) == Node.Z_AXIS &&
              node.getAlignmentTarget(Node.Y_AXIS) == Node.ORIGIN);
    }

    private void alignmentDuplication() {
        Group root = new Group();
        Group inside = new Group();
        Group sibling = new Group();
        Group outside = new Group();
        root.addChild(inside);
        root.addChild(sibling);
        inside.setUserID(101);
        sibling.setUserID(102);
        inside.setAlignment(sibling, Node.Z_AXIS, outside, Node.Y_AXIS);
        Group copy = (Group) root.duplicate();
        Group copiedInside = (Group) copy.find(101);
        Group copiedSibling = (Group) copy.find(102);
        if (copy.getParent() != null || copiedInside == null || copiedSibling == null) {
            check("duplicate copies descendants", false);
            return;
        }
        check("duplicate copies descendants",
              copiedInside != inside && copiedSibling != sibling);
        check("duplicate remaps internal alignment",
              copiedInside.getAlignmentReference(Node.Z_AXIS) == copiedSibling &&
              copiedInside.getAlignmentTarget(Node.Z_AXIS) == Node.Z_AXIS &&
              inside.getAlignmentReference(Node.Z_AXIS) == sibling);
        check("duplicate keeps external alignment",
              copiedInside.getAlignmentReference(Node.Y_AXIS) == outside);
    }

    private void nodeTransformAffinity() {
        Transform projective = new Transform();
        projective.set(new float[] {
            1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 1, 0, 0, 1,
        });
        Group group = new Group();
        try {
            group.setTransform(projective);
            check("node rejects projective matrix", false);
        } catch (IllegalArgumentException expected) {
        }
        Transform stored = new Transform();
        group.getTransform(stored);
        float[] matrix = new float[16];
        stored.get(matrix);
        check("rejected node matrix leaves identity", matrix[12] == 0 && matrix[15] == 1);

        Texture2D texture = new Texture2D(new Image2D(Image2D.RGB, 2, 2));
        texture.setTransform(projective);
        texture.getTransform(stored);
        stored.get(matrix);
        check("texture keeps projective matrix", matrix[12] == 1 && matrix[15] == 1);

        Transform affine = new Transform();
        affine.postTranslate(4, 5, 6);
        group.setTransform(affine);
        group.getTransform(stored);
        stored.get(matrix);
        check("node keeps affine matrix", matrix[3] == 4 && matrix[7] == 5 && matrix[11] == 6);
    }

    private void vertexArrayTransform() {
        Transform identity = new Transform();
        VertexArray bytes = new VertexArray(2, 3, 1);
        bytes.set(0, 2, new byte[] { -128, 127, -1, 1, -2, 3 });
        float[] out = new float[10];
        for (int i = 0; i < out.length; i++) out[i] = 99;
        identity.transform(bytes, out, true);
        check("vertex array signed bytes", out[0] == -128 && out[1] == 127 && out[2] == -1 &&
              out[3] == 1 && out[4] == 1 && out[5] == -2 && out[6] == 3 && out[7] == 1 &&
              out[8] == 99 && out[9] == 99);

        VertexArray shorts = new VertexArray(1, 3, 2);
        shorts.set(0, 1, new short[] { -32768, 32767, -2 });
        identity.transform(shorts, out, false);
        check("vertex array signed shorts and w", out[0] == -32768 && out[1] == 32767 &&
              out[2] == -2 && out[3] == 0);

        VertexArray pair = new VertexArray(1, 2, 1);
        pair.set(0, 1, new byte[] { 3, 4 });
        identity.transform(pair, out, true);
        check("two-component vertex array", out[0] == 3 && out[1] == 4 &&
              out[2] == 0 && out[3] == 1);

        Transform translated = new Transform();
        translated.postTranslate(10, 20, 30);
        translated.transform(pair, out, true);
        check("transformed point", out[0] == 13 && out[1] == 24 && out[2] == 30 && out[3] == 1);
        translated.transform(pair, out, false);
        check("transformed vector", out[0] == 3 && out[1] == 4 && out[2] == 0 && out[3] == 0);

        Transform projective = new Transform();
        projective.set(new float[] {
            1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 1, 0, 0, 1,
        });
        projective.transform(pair, out, true);
        check("projective output components", out[0] == 3 && out[1] == 4 &&
              out[2] == 0 && out[3] == 4);

        try {
            identity.transform(new VertexArray(1, 4, 1), new float[4], true);
            check("four-component vertex array rejected", false);
        } catch (IllegalArgumentException expected) {
        }
        try {
            identity.transform(pair, new float[3], true);
            check("short vertex array output rejected", false);
        } catch (IllegalArgumentException expected) {
        }
        try {
            identity.transform(null, new float[4], true);
            check("null vertex array rejected", false);
        } catch (NullPointerException expected) {
        }
        try {
            identity.transform(pair, null, true);
            check("null vertex array output rejected", false);
        } catch (NullPointerException expected) {
        }
    }

    private void serializedAlignment() throws IOException {
        Object3D[] roots = Loader.load(NODE_ALIGNMENT, 0);
        if (roots.length != 1 || !(roots[0] instanceof Group)) {
            check("alignment fixture root", false);
            return;
        }
        Group root = (Group) roots[0];
        Node aligned = (Node) root.find(101);
        Node reference = (Node) root.find(102);
        if (aligned == null || reference == null) {
            check("loaded alignment nodes", false);
            return;
        }
        check("loaded alignment references and targets",
              aligned.getAlignmentTarget(Node.Z_AXIS) == Node.Z_AXIS &&
              aligned.getAlignmentReference(Node.Z_AXIS) == reference &&
              aligned.getAlignmentTarget(Node.Y_AXIS) == Node.ORIGIN &&
              aligned.getAlignmentReference(Node.Y_AXIS) == reference &&
              aligned.getParent() == root && reference.getParent() == root);

        reference.setTranslation(0, 1, 0);
        reference.setOrientation(90, 0, 1, 0);
        root.align(null);
        check("loaded alignment applies", mapsAxis(composite(aligned), 2, 1, 0, 0));

        try {
            Loader.load(NODE_ALIGNMENT_INVALID, 0);
            check("invalid alignment target", false);
        } catch (IOException expected) {
            check("invalid alignment target message",
                  "M3G node alignment".equals(expected.getMessage()));
        }
    }

    private void serializedTransformFailure() {
        try {
            Loader.load(NODE_TRANSFORM_INVALID, 0);
            check("invalid node transform", false);
        } catch (IOException expected) {
            check("invalid node transform message",
                  "M3G transformable matrix".equals(expected.getMessage()));
        }
    }

    private void serializedImageFailures() {
        try {
            Loader.load(BACKGROUND_ALPHA, 0);
            check("invalid background image", false);
        } catch (IOException expected) {
            check("background image message",
                  "M3G background image format".equals(expected.getMessage()));
        }
        try {
            Loader.load(TEXTURE_NPOT, 0);
            check("invalid texture image", false);
        } catch (IOException expected) {
            check("texture image message",
                  "M3G texture dimensions".equals(expected.getMessage()));
        }
    }

    private void expectLoadFailure(byte[] data, String scenario, String message) {
        try {
            Loader.load(data, 0);
            check("loader rejects " + scenario, false);
        } catch (IOException expected) {
            check("loader rejects " + scenario + " message",
                  message.equals(expected.getMessage()));
        }
    }

    private void loaderValues() throws IOException {
        Object3D[] roots = Loader.load(M3gLoaderFixtures.LIGHT_PARAMETERS, 0);
        if (roots.length != 1 || !(roots[0] instanceof Light)) {
            check("light fixture root", false);
            return;
        }
        Light light = (Light) roots[0];
        check("loaded light parameters",
              light.getConstantAttenuation() == 2 && light.getLinearAttenuation() == 3 &&
              light.getQuadraticAttenuation() == 4 && light.getColor() == 0x0a141e &&
              light.getMode() == Light.SPOT && near(light.getIntensity(), .75f) &&
              near(light.getSpotAngle(), 30) && near(light.getSpotExponent(), 7));

        roots = Loader.load(M3gLoaderFixtures.MUTABLE_IMAGE, 0);
        if (roots.length != 1 || !(roots[0] instanceof Image2D)) {
            check("mutable image root", false);
            return;
        }
        Image2D image = (Image2D) roots[0];
        check("loaded mutable image", image.isMutable() &&
              image.getFormat() == Image2D.RGB && image.getWidth() == 2 &&
              image.getHeight() == 2);

        roots = Loader.load(M3gLoaderFixtures.ABSENT_CAMERA_WORLD, 0);
        if (roots.length != 1 || !(roots[0] instanceof World)) {
            check("world fixture root", false);
            return;
        }
        World world = (World) roots[0];
        check("world without active camera",
              world.getActiveCamera() == null && world.getBackground() == null);
        check("world without camera render rejects", renderRejected(world));

        roots = Loader.load(M3gLoaderFixtures.TEXCOORD_2D_UNUSED_BIAS, 0);
        if (roots.length != 1 || !(roots[0] instanceof VertexBuffer)) {
            check("2D texcoord fixture root", false);
            return;
        }
        VertexBuffer buffer = (VertexBuffer) roots[0];
        float[] scaleBias = { -1, -1, -1, 99 };
        VertexArray coordinates = buffer.getTexCoords(0, scaleBias);
        check("loaded 2D texcoord ignores unused bias",
              coordinates != null && coordinates.getComponentCount() == 2 &&
              scaleBias[0] == 1 && scaleBias[1] == 0 && scaleBias[2] == 0 &&
              scaleBias[3] == 99);
    }

    private static boolean renderRejected(World world) {
        Graphics3D renderer = Graphics3D.getInstance();
        Image target = DirectUtils.createImage(4, 4, 0);
        renderer.bindTarget(target.getGraphics());
        try {
            try {
                renderer.render(world);
                return false;
            } catch (IllegalStateException expected) {
                return true;
            }
        } finally {
            renderer.releaseTarget();
        }
    }

    private void deferredAnimation() throws IOException {
        Object3D[] roots = Loader.load(M3gLoaderFixtures.KEYFRAME_OUT_OF_ORDER, 0);
        if (roots.length != 1 || !(roots[0] instanceof KeyframeSequence)) {
            check("out-of-order keyframe root", false);
            return;
        }
        KeyframeSequence sequence = (KeyframeSequence) roots[0];
        Light light = new Light();
        AnimationController controller = new AnimationController();
        controller.setWeight(1);
        AnimationTrack track = new AnimationTrack(sequence, AnimationTrack.INTENSITY);
        track.setController(controller);
        light.addAnimationTrack(track);
        try {
            light.animate(0);
            check("out-of-order keyframes animate", false);
        } catch (IllegalStateException expected) {
            check("out-of-order keyframes animate", true);
        }
    }

    private void loaderRejections() {
        expectLoadFailure(M3gLoaderFixtures.BAD_LIGHT_MODE, "light mode",
                          "M3G light parameters");
        expectLoadFailure(M3gLoaderFixtures.BAD_LIGHT_ATTENUATION, "light attenuation",
                          "M3G light parameters");
        expectLoadFailure(M3gLoaderFixtures.BAD_BOOLEAN, "boolean", "M3G boolean");
        expectLoadFailure(M3gLoaderFixtures.BAD_FLOAT_INFINITY, "infinite float",
                          "M3G float value");
        expectLoadFailure(M3gLoaderFixtures.BAD_FLOAT_NEGATIVE_ZERO, "negative zero",
                          "M3G float value");
        expectLoadFailure(M3gLoaderFixtures.BAD_IMAGE_FORMAT, "image format",
                          "M3G Image2D format");
        expectLoadFailure(M3gLoaderFixtures.BAD_POLYGON, "polygon culling",
                          "M3G polygon parameters");
        expectLoadFailure(M3gLoaderFixtures.BAD_LAYER, "appearance layer",
                          "M3G appearance layer");
        expectLoadFailure(M3gLoaderFixtures.BAD_BLENDING, "compositing blend",
                          "M3G compositing parameters");
        expectLoadFailure(M3gLoaderFixtures.BAD_KEYFRAME, "keyframe format",
                          "M3G keyframe format");
        expectLoadFailure(M3gLoaderFixtures.BAD_KEYFRAME_RANGE, "keyframe range",
                          "M3G keyframe range");
        expectLoadFailure(M3gLoaderFixtures.INVALID_VERTEXBUFFER, "vertex buffer",
                          "M3G vertex buffer parameters");
        expectLoadFailure(M3gLoaderFixtures.NULL_TEXCOORD, "null texcoord",
                          "M3G vertex texture coordinates");
        expectLoadFailure(M3gLoaderFixtures.FORWARD_REFERENCE, "forward reference",
                          "M3G object index");
        expectLoadFailure(M3gLoaderFixtures.BAD_TYPE_REFERENCE, "reference type",
                          "M3G group child");
        expectLoadFailure(M3gLoaderFixtures.GROUP_WITH_WORLD, "world child",
                          "M3G object parameters");
        expectLoadFailure(M3gLoaderFixtures.BAD_BACKGROUND_IMAGE, "background image",
                          "M3G background image format");
        expectLoadFailure(M3gLoaderFixtures.BAD_TEXTURE_DIMENSIONS, "texture dimensions",
                          "M3G texture dimensions");
        expectLoadFailure(M3gLoaderFixtures.EMPTY_SCENE, "empty scene",
                          "empty M3G file");
        try {
            new Group().addChild(new World());
            check("world child rejection", false);
        } catch (IllegalArgumentException expected) {
        }
    }

    private static Image2D loadedImage(byte[] data, String scenario) throws IOException {
        Object3D[] roots;
        try {
            roots = Loader.load(data, 0);
        } catch (IOException invalid) {
            throw new IOException(scenario + ": " + invalid.getMessage());
        }
        if (roots.length != 1 || !(roots[0] instanceof Image2D)) {
            throw new IOException(scenario + ": root");
        }
        return (Image2D) roots[0];
    }

    private static int pngFormat(byte[] data, String scenario) throws IOException {
        return loadedImage(data, scenario).getFormat();
    }

    private static int textureAlpha(Image2D image) {
        Appearance look = new Appearance();
        Texture2D texture = new Texture2D(image);
        texture.setBlending(Texture2D.FUNC_REPLACE);
        look.setTexture(0, texture);
        return center(quad(look), new Camera()) >>> 24;
    }

    private void loaderPng() throws IOException {
        check("png grayscale", pngFormat(M3gLoaderFixtures.luminance(false), "grayscale") ==
              Image2D.LUMINANCE);
        check("png grayscale tRNS",
              pngFormat(M3gLoaderFixtures.luminance(true), "grayscale tRNS") ==
              Image2D.LUMINANCE_ALPHA);
        check("png truecolor", pngFormat(M3gLoaderFixtures.rgb(false), "truecolor") ==
              Image2D.RGB);
        check("png truecolor tRNS",
              pngFormat(M3gLoaderFixtures.rgb(true), "truecolor tRNS") == Image2D.RGBA);
        check("png indexed stays RGB",
              pngFormat(M3gLoaderFixtures.indexed(false), "indexed") == Image2D.RGB);
        check("png indexed tRNS",
              pngFormat(M3gLoaderFixtures.indexed(true), "indexed tRNS") == Image2D.RGBA);
        check("png grayscale alpha",
              pngFormat(M3gLoaderFixtures.luminanceAlpha(), "grayscale alpha") ==
              Image2D.LUMINANCE_ALPHA);
        check("png opaque RGBA stays RGBA",
              pngFormat(M3gLoaderFixtures.rgba(), "opaque RGBA") == Image2D.RGBA);

        Image2D clear = loadedImage(M3gLoaderFixtures.grayscaleTransparent(),
                                    "grayscale tRNS key");
        Image2D solid = loadedImage(M3gLoaderFixtures.grayscaleOpaque(),
                                    "grayscale tRNS non-key");
        check("png grayscale transparency", textureAlpha(clear) == 0 &&
              textureAlpha(solid) == 255);
    }

    private void loaderOffsets() throws IOException {
        byte[] data = M3gLoaderFixtures.LIGHT_PARAMETERS;
        try {
            Loader.load(data, -1);
            check("negative loader offset", false);
        } catch (IndexOutOfBoundsException expected) {
        }
        try {
            Loader.load(data, data.length);
            check("loader offset at end", false);
        } catch (IndexOutOfBoundsException expected) {
        }
        try {
            Loader.load(null, 0);
            check("null loader data", false);
        } catch (NullPointerException expected) {
        }
        Loader.load(data, 0);
    }

    protected void startApp() {
        propertyValues();
        weightedTracks();
        trackAttachment();
        cameraAnimation();
        deferredValidation();
        keyframeInterpolation();
        frameAlignment();
        originAlignment();
        alignmentDescendants();
        alignmentReferences();
        alignmentErrors();
        alignmentDuplication();
        nodeTransformAffinity();
        vertexArrayTransform();
        try {
            serializedSprite();
            serializedTextureTransform();
            serializedAlignment();
            serializedTransformFailure();
            serializedImageFailures();
            loaderValues();
            loaderPng();
            loaderOffsets();
            deferredAnimation();
        } catch (IOException invalid) {
            check("load fixture " + invalid, false);
        }
        loaderRejections();
        morphing();
        twoTextures();
        imageCopyAndZeroBone();
        System.out.println("PM-M3G-ANIMATION failures=" + failures);
        notifyDestroyed();
    }

    protected void pauseApp() {}

    protected void destroyApp(boolean unconditional) {}
}
