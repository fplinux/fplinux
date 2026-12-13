// SPDX-License-Identifier: GPL-2.0-only
package javax.microedition.m3g;

import java.util.Vector;

final class Rasterizer {
    // Shared with fplinux-pm-m3g.c: xyzw, both texture coordinate pairs, alpha,
    // front RGB, back RGB, fog, and the two texture projective divisors.
    private static final int COMPONENTS = 18;
    private static final CompositingMode DEFAULT_COMPOSITING = new CompositingMode();
    private static final PolygonMode DEFAULT_POLYGON = new PolygonMode();
    private static final int[] SPRITE_STRIPS = { 4 };
    private static final int[] SPRITE_INDICES = { 0, 1, 2, 3 };

    int[] pixels = new int[0];
    private float[] vertices = new float[0];
    private final float[] spriteOrigin = new float[4];
    private final float[] spriteReference = new float[4];
    private final float[] spriteCenter = new float[4];
    // Shared with fplinux-pm-m3g.c: image size, viewport, and the bits of the
    // floats that depth 0 and 1 map to.
    private final int[] view = new int[8];
    private final int[] state = new int[17];
    private final int[] secondState = new int[17];
    private final int[] backgroundView = new int[8];
    // Per-draw scratch storage; draw does not keep it after returning.
    private final Transform scratchTexture = new Transform();
    private final Transform scratchSecondTexture = new Transform();
    private final Transform scratchNormals = new Transform();
    private final Transform scratchModelView = new Transform();
    private final Transform scratchLight = new Transform();
    private final float[] scratchDirection = new float[3];
    private final float[] scratchEye = new float[4];
    private final float[] scratchEyePoint = new float[3];
    private final float[] scratchPoint = new float[3];
    private final float[] scratchNormal = new float[3];
    private final float[] scratchBackNormal = new float[3];
    private final double[] scratchSprite = new double[5];
    private final double[] scratchTextureCoordinates = new double[3];
    private final Graphics3D.SceneLight[] selectedLights =
        new Graphics3D.SceneLight[Graphics3D.MAX_LIGHTS];
    private final float[] selectedPositions = new float[Graphics3D.MAX_LIGHTS * 3];
    private final float[] selectedAxes = new float[Graphics3D.MAX_LIGHTS * 3];
    private final float[] selectedRawAxes = new float[Graphics3D.MAX_LIGHTS * 3];
    private final float[] selectedRawPositions = new float[Graphics3D.MAX_LIGHTS * 3];
    private final float[] selectedCutoffs = new float[Graphics3D.MAX_LIGHTS];
    private final boolean[] selectedInfinite = new boolean[Graphics3D.MAX_LIGHTS];
    private int selectedCount;
    private int left, top, right, bottom;
    private boolean depthEnabled;

    Rasterizer() {
        depthRange(0, 1);
    }

    void depthRange(float near, float far) {
        view[6] = Float.floatToIntBits(near);
        view[7] = Float.floatToIntBits(far);
    }

    void bind(int width, int height, boolean depthBuffer) {
        synchronized (Object3D.STATE_LOCK) {
            view[0] = width;
            view[1] = height;
            int count = width * height;
            if (count > pixels.length) {
                int[] newPixels = new int[count];
                bindDepth0(count);
                pixels = newPixels;
            }
            depthEnabled = depthBuffer;
        }
    }

    void viewport(int x, int y, int width, int height) {
        synchronized (Object3D.STATE_LOCK) {
            view[2] = x;
            view[3] = y;
            view[4] = width;
            view[5] = height;
            left = Math.max(0, x);
            top = Math.max(0, y);
            right = (int) Math.min(view[0], (long) x + width);
            bottom = (int) Math.min(view[1], (long) y + height);
        }
    }

    void resetDepth() {
        synchronized (Object3D.STATE_LOCK) {
            clear0(pixels, view, 0, false, true, null, null, false);
        }
    }

    void clear(Background background, boolean alpha) {
        synchronized (Object3D.STATE_LOCK) {
        if (left >= right || top >= bottom) return;
        Image2D image = background == null ? null : background.image;
        int color = background == null ? 0 : background.color;
        boolean clearDepth = depthEnabled && (background == null || background.depthClear);
        boolean clearColor = background == null || background.colorClear;
        int opaque = alpha ? 0 : 0xff000000;
        int[] imagePixels = null;
        if (image != null && clearColor && background.width > 0 && background.height > 0) {
            imagePixels = image.pixels();
            backgroundView[0] = image.widthInternal();
            backgroundView[1] = image.heightInternal();
            backgroundView[2] = background.x;
            backgroundView[3] = background.y;
            backgroundView[4] = background.width;
            backgroundView[5] = background.height;
            backgroundView[6] = background.modeX;
            backgroundView[7] = background.modeY;
        }
        clear0(pixels, view, color | opaque, clearColor, clearDepth,
               imagePixels, backgroundView, !alpha);
        }
    }

    void draw(VertexBuffer buffer, TriangleStripArray triangles, Appearance look,
              Transform projection, Transform model, Transform cameraView, float alpha,
              Vector lights, int scope, Mesh mesh) {
        int count = buffer.vertexCountInternal();
        if (count == 0) {
            throw new IllegalStateException("mesh vertex indices");
        }
        Mesh.validateGeometry(buffer, triangles);
        if (left >= right || top >= bottom) return;
        if (vertices.length < count * COMPONENTS) vertices = new float[count * COMPONENTS];
        int first = triangles.minIndex, end = triangles.maxIndex + 1;
        if (first >= end) return; // no strips
        int[] ranges = triangles.vertexRanges;
        SkinnedMesh skin = mesh instanceof SkinnedMesh ? (SkinnedMesh) mesh : null;
        MorphingMesh morph = mesh instanceof MorphingMesh ? (MorphingMesh) mesh : null;
        boolean deformed = skin != null || morph != null;
        Texture2D texture0 = look.textures[0];
        Texture2D texture1 = look.textures[1];
        // One image reference per unit for the whole draw: a concurrent
        // setImage may replace the texture's image, but the levels, state and
        // pixel array used here must stay the same one.
        Image2D image0 = texture0 == null ? null : texture0.image;
        Image2D image1 = texture1 == null ? null : texture1.image;
        Transform texture = null;
        int[] mipmaps = null;
        if (texture0 != null) {
            texture = scratchTexture;
            texture0.compositeTransform(texture);
            if (texture0.levelFilterInternal() != Texture2D.FILTER_BASE_LEVEL) {
                mipmaps = image0.levels();
            }
        }
        Transform secondTexture = null;
        int[] secondMipmaps = null;
        if (texture1 != null) {
            secondTexture = scratchSecondTexture;
            texture1.compositeTransform(secondTexture);
            if (texture1.levelFilterInternal() != Texture2D.FILTER_BASE_LEVEL) {
                secondMipmaps = image1.levels();
            }
        }
        VertexArray texCoords = texture0 == null ? null : buffer.texCoords[0];
        VertexArray secondCoords = texture1 == null ? null : buffer.texCoords[1];
        PolygonMode polygon = look.polygon == null ? DEFAULT_POLYGON : look.polygon;
        boolean local = look.material != null && polygon.localCameraLighting;
        boolean backLighting = look.material != null && polygon.twoSidedLighting;
        boolean constantColor = look.material == null && look.fog == null && buffer.colors == null;
        boolean needPoint = deformed || local ||
            (buffer.normals != null && look.material != null) || look.fog != null;
        float[] point = needPoint ? scratchPoint : null;
        Material material = look.material;
        Transform modelView = scratchModelView;
        modelView.copyInternal(cameraView);
        modelView.postMultiply(model);
        boolean affineModelView = isAffine(modelView.matrix);
        selectedCount = 0;
        if (material != null) selectLights(lights, scope, cameraView);

        float[] inverse = null;
        if (buffer.normals != null && material != null) {
            Transform normalTransform = scratchNormals;
            normalTransform.copyInternal(modelView);
            try {
                normalTransform.invert();
                inverse = normalTransform.matrix;
            } catch (ArithmeticException singularModel) {
                // Continue drawing with ambient and emissive lighting when no normal matrix exists.
            }
        }
        if (skin != null) skin.prepareSkinning();
        if (morph != null) morph.prepareMorphing();
        int defaultColor = buffer.defaultColor;
        if (morph != null && buffer.colors == null) defaultColor = morph.blendDefaultColor();
        boolean morphTexture0 = morph != null && texture0 != null && morph.hasTargetTexture(0);
        boolean morphTexture1 = morph != null && texture1 != null && morph.hasTargetTexture(1);
        prepareVertices0(vertices, end, buffer.positions.data, buffer.positions.components,
                         buffer.position, projection.matrix,
                         texCoords == null ? null : texCoords.data,
                         texCoords == null ? 0 : texCoords.components, buffer.texTransform[0],
                         texture == null ? null : texture.matrix,
                         secondCoords == null ? null : secondCoords.data,
                         secondCoords == null ? 0 : secondCoords.components,
                         buffer.texTransform[1],
                         secondTexture == null ? null : secondTexture.matrix,
                         constantColor, defaultColor, alpha, first, ranges,
                         polygon.perspective);
        boolean shaded = inverse != null && affineModelView && !deformed &&
            look.fog == null && !local && !backLighting &&
            shadeDirectional(buffer, count, first, end, ranges, inverse, material, alpha);
        int shadeEnd = shaded || (constantColor && !deformed) ? first : end;
        float[] normal = scratchNormal;
        normal[0] = normal[1] = normal[2] = 0;
        scratchDirection[0] = 0;
        scratchDirection[1] = 0;
        scratchDirection[2] = 1;
        for (int i = first, offset = first * COMPONENTS; i < shadeEnd; i++, offset += COMPONENTS) {
            if (point != null) buffer.point(i, point);
            float a = 0, b = 0, c = 0;
            if (inverse != null) {
                a = buffer.normals.normalComponent(i, 0);
                b = buffer.normals.normalComponent(i, 1);
                c = buffer.normals.normalComponent(i, 2);
            }
            if (deformed) {
                normal[0] = a;
                normal[1] = b;
                normal[2] = c;
                float[] meshNormal = inverse == null ? null : normal;
                if (skin != null) skin.skin(i, point, meshNormal);
                else morph.morph(i, point, meshNormal);
                a = normal[0];
                b = normal[1];
                c = normal[2];
                projection.apply(point[0], point[1], point[2], 1, vertices, offset);
            }
            if (morphTexture0) {
                morph.textureCoordinates(i, 0, buffer.texTransform[0], texture.matrix,
                                        scratchTextureCoordinates, 0);
                morphedTexture(offset, 4, 16, polygon.perspective);
            }
            if (morphTexture1) {
                morph.textureCoordinates(i, 1, buffer.texTransform[1], secondTexture.matrix,
                                        scratchTextureCoordinates, 0);
                morphedTexture(offset, 6, 17, polygon.perspective);
            }
            if (constantColor) continue;
            int color = morph == null ? buffer.color(i) :
                buffer.colors == null ? defaultColor : morph.color(i);
            boolean eyeValid = true;
            if (point != null) {
                modelView.apply(point[0], point[1], point[2], 1, scratchEye);
                if (scratchEye[3] == 0) {
                    eyeValid = false;
                } else {
                    scratchEyePoint[0] = scratchEye[0] / scratchEye[3];
                    scratchEyePoint[1] = scratchEye[1] / scratchEye[3];
                    scratchEyePoint[2] = scratchEye[2] / scratchEye[3];
                }
            } else {
                scratchEyePoint[0] = 0;
                scratchEyePoint[1] = 0;
                scratchEyePoint[2] = 0;
            }
            if (look.material != null) {
                if (local && eyeValid) {
                    scratchDirection[0] = 0;
                    scratchDirection[1] = 0;
                    scratchDirection[2] = 1;
                    float length = (float) Math.sqrt(scratchEyePoint[0] * scratchEyePoint[0] +
                        scratchEyePoint[1] * scratchEyePoint[1] +
                        scratchEyePoint[2] * scratchEyePoint[2]);
                    if (length > 0) {
                        scratchDirection[0] = -scratchEyePoint[0] / length;
                        scratchDirection[1] = -scratchEyePoint[1] / length;
                        scratchDirection[2] = -scratchEyePoint[2] / length;
                    }
                }
                if (inverse != null) {
                    float d = -(a * point[0] + b * point[1] + c * point[2]);
                    for (int axis = 0; axis < 3; axis++) {
                        normal[axis] = a * inverse[axis] + b * inverse[4 + axis] +
                            c * inverse[8 + axis] + d * inverse[12 + axis];
                    }
                    Graphics3D.normalize(normal);
                }
                if (eyeValid) {
                    if (backLighting) {
                        scratchBackNormal[0] = -normal[0];
                        scratchBackNormal[1] = -normal[1];
                        scratchBackNormal[2] = -normal[2];
                        rgb(offset + 12, light(color, look.material, scratchBackNormal,
                            scratchDirection, scratchEyePoint));
                    }
                    color = light(color, look.material, normal, scratchDirection,
                        scratchEyePoint);
                } else {
                    color = look.material.emissive | (color & 0xff000000);
                }
            }
            vertices[offset + 8] = channel(color, 24) * alpha;
            rgb(offset + 9, color);
            if (look.fog != null) {
                vertices[offset + 15] = eyeValid ?
                    look.fog.visibility(Math.abs(scratchEyePoint[2])) : 0;
            }
        }
        setupState(look, polygon, backLighting);
        if (texture0 != null) setupTexture(state, texture0, image0);
        if (texture1 != null) setupTexture(secondState, texture1, image1);
        draw0(pixels, view, vertices, count, triangles.strips, triangles.indices,
              image0 == null ? null : image0.pixels(), state, mipmaps,
              image1 == null ? null : image1.pixels(), secondState, secondMipmaps);
    }

    void drawSprite(Sprite3D sprite, Appearance look, Transform modelView,
                    Transform projection, float alpha) {
        if (left >= right || top >= bottom) return;
        Image2D image = sprite.imageInternal();
        int cropX = sprite.cropXInternal(), cropY = sprite.cropYInternal();
        int cropWidth = Math.abs(sprite.cropWidthInternal()), cropHeight = Math.abs(sprite.cropHeightInternal());
        if (cropWidth == 0 || cropHeight == 0) return;
        int sourceLeft = Math.max(0, cropX);
        int sourceTop = Math.max(0, cropY);
        int sourceRight = (int) Math.min(image.widthInternal(), (long) cropX + cropWidth);
        int sourceBottom = (int) Math.min(image.heightInternal(), (long) cropY + cropHeight);
        if (sourceLeft >= sourceRight || sourceTop >= sourceBottom) return;

        if (!spriteGeometry(sprite, modelView, projection, spriteOrigin, spriteReference,
                spriteCenter, scratchSprite)) return;
        double centerX = scratchSprite[0];
        double centerY = scratchSprite[1];
        float depth = (float) scratchSprite[2];
        double width, height, x, y;
        if (sprite.scaledInternal()) {
            width = scratchSprite[3];
            height = scratchSprite[4];
            if (!(width > 0 && height > 0)) return;
            x = centerX - width * .5;
            y = centerY + height * .5;
        } else {
            // Snap unscaled corners to pixel boundaries to keep their exact dimensions.
            double zoomX = 2.0 / view[4], zoomY = 2.0 / view[5];
            width = cropWidth * zoomX;
            height = cropHeight * zoomY;
            x = Math.floor((centerX + 1) / zoomX - cropWidth * .5 + .5) * zoomX - 1;
            y = 1 - Math.floor((1 - centerY) / zoomY - cropHeight * .5 + .5) * zoomY;
        }

        // Trim off-image texels from the quad so they cannot write color or depth.
        boolean flipX = sprite.cropWidthInternal() < 0, flipY = sprite.cropHeightInternal() < 0;
        double xScale = width / cropWidth, yScale = height / cropHeight;
        double x0 = x + xScale * (flipX ? cropWidth - (sourceRight - cropX) : sourceLeft - cropX);
        double y0 = y - yScale * (flipY ? cropHeight - (sourceBottom - cropY) : sourceTop - cropY);
        double x1 = x0 + xScale * (sourceRight - sourceLeft);
        double y1 = y0 - yScale * (sourceBottom - sourceTop);
        float u0 = (flipX ? sourceRight : sourceLeft) / (float) image.widthInternal();
        float u1 = (flipX ? sourceLeft : sourceRight) / (float) image.widthInternal();
        float v0 = (flipY ? sourceBottom : sourceTop) / (float) image.heightInternal();
        float v1 = (flipY ? sourceTop : sourceBottom) / (float) image.heightInternal();
        float fog = look.fog == null ? 1 :
            look.fog.visibility(Math.abs(spriteOrigin[2] / spriteOrigin[3]));

        if (vertices.length < 4 * COMPONENTS) vertices = new float[4 * COMPONENTS];
        spriteVertex(0, (float) x0, (float) y0, depth, u0, v0, alpha, fog);
        spriteVertex(1, (float) x0, (float) y1, depth, u0, v1, alpha, fog);
        spriteVertex(2, (float) x1, (float) y0, depth, u1, v0, alpha, fog);
        spriteVertex(3, (float) x1, (float) y1, depth, u1, v1, alpha, fog);
        setupState(look, DEFAULT_POLYGON, false);
        setupTexture(state, image, Texture2D.WRAP_CLAMP, Texture2D.WRAP_CLAMP,
                     Texture2D.FUNC_MODULATE, 0, Texture2D.FILTER_NEAREST,
                     Texture2D.FILTER_BASE_LEVEL);
        draw0(pixels, view, vertices, 4, SPRITE_STRIPS, SPRITE_INDICES,
              image.pixels(), state, null, null, secondState, null);
    }

    private static double distance(float[] a, float[] b) {
        double aw = a[3], bw = b[3];
        double x = a[0] / aw - b[0] / bw;
        double y = a[1] / aw - b[1] / bw;
        double z = a[2] / aw - b[2] / bw;
        return Math.sqrt(x * x + y * y + z * z);
    }

    // Fills geometry with NDC center x/y, depth, and, for scaled sprites, the
    // NDC width/height. Callers provide the scratch arrays and retain no result.
    static boolean spriteGeometry(Sprite3D sprite, Transform modelView, Transform projection,
                                  float[] origin, float[] reference, float[] center,
                                  double[] geometry) {
        modelView.apply(0, 0, 0, 1, origin);
        projection.apply(origin[0], origin[1], origin[2], origin[3], center);
        if (!(center[3] > 0)) return false;
        geometry[0] = center[0] / (double) center[3];
        geometry[1] = center[1] / (double) center[3];
        geometry[2] = center[2] / (double) center[3];
        if (!sprite.scaledInternal()) return true;
        modelView.apply(1, 0, 0, 1, reference);
        float dx = (float) distance(origin, reference);
        modelView.apply(0, 1, 0, 1, reference);
        float dy = (float) distance(origin, reference);
        float ox = origin[0], oy = origin[1];
        float oz = origin[2], ow = origin[3];
        projection.apply(ox + dx, oy, oz, ow, reference);
        double width = distance(center, reference);
        projection.apply(ox, oy + dy, oz, ow, reference);
        double height = distance(center, reference);
        if (!(width > 0 && height > 0)) return false;
        geometry[3] = width;
        geometry[4] = height;
        return true;
    }

    private void morphedTexture(int offset, int sSlot, int qSlot, boolean perspective) {
        double[] stq = scratchTextureCoordinates;
        if (perspective) {
            vertices[offset + sSlot] = (float) stq[0];
            vertices[offset + sSlot + 1] = (float) stq[1];
            vertices[offset + qSlot] = (float) stq[2];
        } else {
            float u = (float) stq[0], v = (float) stq[1], q = (float) stq[2];
            vertices[offset + sSlot] = u / q;
            vertices[offset + sSlot + 1] = v / q;
            vertices[offset + qSlot] = 1;
        }
    }

    private void spriteVertex(int index, float x, float y, float depth, float u, float v,
                              float alpha, float fog) {
        int offset = index * COMPONENTS;
        vertices[offset] = x;
        vertices[offset + 1] = y;
        vertices[offset + 2] = depth;
        vertices[offset + 3] = 1;
        vertices[offset + 4] = u;
        vertices[offset + 5] = v;
        vertices[offset + 8] = alpha * 255;
        rgb(offset + 9, 0xffffff);
        vertices[offset + 15] = fog;
        vertices[offset + 16] = 1;
        vertices[offset + 17] = 1;
    }

    private void rgb(int offset, int color) {
        vertices[offset] = channel(color, 16);
        vertices[offset + 1] = channel(color, 8);
        vertices[offset + 2] = channel(color, 0);
    }

    private void setupState(Appearance look, PolygonMode polygon, boolean backLighting) {
        CompositingMode blend = look.compositing == null ? DEFAULT_COMPOSITING : look.compositing;
        // Layout shared with fplinux-pm-m3g.c. Flags select the inner loop's operations.
        state[0] = polygon.culling;
        state[1] = polygon.winding;
        state[2] = (polygon.shading == PolygonMode.SHADE_SMOOTH ? 1 : 0) |
            (polygon.perspective ? 2 : 0) | (depthEnabled && blend.depthTest ? 4 : 0) |
            (depthEnabled && blend.depthWrite ? 8 : 0) | (blend.colorWrite ? 16 : 0) |
            (blend.alphaWrite ? 32 : 0) | (backLighting ? 64 : 0) |
            (look.fog != null ? 128 : 0);
        state[3] = blend.blend;
        state[4] = (int) (blend.alphaThreshold * 255 + .5f);
        state[5] = Float.floatToIntBits(blend.depthOffsetUnits);
        state[12] = Float.floatToIntBits(blend.depthOffsetFactor);
        if (look.fog != null) state[15] = look.fog.colorInternal();
    }

    private void setupTexture(int[] target, Texture2D texture, Image2D image) {
        setupTexture(target, image, texture.wrapS, texture.wrapT,
                     texture.blending, texture.blendColor, texture.imageFilter,
                     texture.levelFilterInternal());
    }

    // Layout shared with fplinux-pm-m3g.c. The second texture unit uses the
    // same fields in its own array; shared rendering flags stay in state.
    private static void setupTexture(int[] target, Image2D image, int wrapS, int wrapT,
                                     int function, int color, int filter, int levelFilter) {
        target[6] = image.widthInternal();
        target[7] = image.heightInternal();
        target[8] = wrapS;
        target[9] = wrapT;
        target[10] = function;
        target[11] = color;
        target[13] = image.format;
        target[14] = filter;
        target[16] = levelFilter;
    }

    private boolean shadeDirectional(VertexBuffer buffer, int count, int first, int end,
                                     int[] ranges, float[] inverse, Material material,
                                     float alpha) {
        VertexArray normals = buffer.normals;
        VertexArray colors = buffer.colors;
        if (material.vertexColorTracking || material.specular != 0 || normals.components != 3 ||
                (colors != null && (colors.components < 3 || colors.vertices < count))) {
            return false;
        }

        Light ambient = null;
        int directional = -1;
        for (int i = 0; i < selectedCount; i++) {
            Light light = selectedLights[i].light;
            if (light.mode == Light.AMBIENT && ambient == null) {
                ambient = light;
            } else if (light.mode == Light.DIRECTIONAL && directional < 0) {
                directional = i;
            } else {
                return false;
            }
        }
        if (ambient == null || directional < 0 || !selectedInfinite[directional]) return false;
        System.arraycopy(selectedPositions, directional * 3, scratchDirection, 0, 3);
        return shadeDirectional0(vertices, end, normals.data, inverse,
                              material.emissive, material.ambient, material.diffuse,
                              ambient.color, ambient.intensity,
                              selectedLights[directional].light.color,
                              selectedLights[directional].light.intensity,
                              scratchDirection, directional == 0, alpha, first, ranges,
                              normals.componentSize);
    }

    private void selectLights(Vector lights, int scope, Transform cameraView) {
        selectedCount = 0;
        for (int i = 0; i < lights.size() && selectedCount < Graphics3D.MAX_LIGHTS; i++) {
            Graphics3D.SceneLight source = (Graphics3D.SceneLight) lights.elementAt(i);
            if (source == null) continue;
            Light light = source.light;
            if (!light.rendering || (light.scope & scope) == 0) continue;
            int index = selectedCount;
            int base = index * 3;
            boolean directional = light.mode == Light.DIRECTIONAL;
            boolean spot = light.mode == Light.SPOT;
            boolean positional = light.mode == Light.OMNI || spot;
            boolean infinite = false;
            float axisX = 0, axisY = 0, axisZ = 0;
            if (positional) {
                scratchLight.copyInternal(cameraView);
                scratchLight.postMultiply(source.transform);
            }
            if (directional) {
                source.transform.apply(0, 0, 1, 0, scratchEye);
                // The light pose supplies a direction, not a position.
                cameraView.apply(scratchEye[0], scratchEye[1], scratchEye[2], 0, scratchEye);
                if (scratchEye[3] == 0) {
                    float length = (float) Math.sqrt(scratchEye[0] * scratchEye[0] +
                        scratchEye[1] * scratchEye[1] + scratchEye[2] * scratchEye[2]);
                    infinite = true;
                    if (length > 0) {
                        selectedPositions[base] = scratchEye[0] / length;
                        selectedPositions[base + 1] = scratchEye[1] / length;
                        selectedPositions[base + 2] = scratchEye[2] / length;
                    } else {
                        selectedPositions[base] = 0;
                        selectedPositions[base + 1] = 0;
                        selectedPositions[base + 2] = 0;
                    }
                } else {
                    selectedPositions[base] = scratchEye[0] / scratchEye[3];
                    selectedPositions[base + 1] = scratchEye[1] / scratchEye[3];
                    selectedPositions[base + 2] = scratchEye[2] / scratchEye[3];
                }
            } else if (positional) {
                scratchLight.apply(0, 0, 0, 1, scratchEye);
                selectedRawPositions[base] = scratchEye[0];
                selectedRawPositions[base + 1] = scratchEye[1];
                selectedRawPositions[base + 2] = scratchEye[2];
                if (scratchEye[3] == 0) {
                    infinite = true;
                    float length = (float) Math.sqrt(scratchEye[0] * scratchEye[0] +
                        scratchEye[1] * scratchEye[1] + scratchEye[2] * scratchEye[2]);
                    if (length > 0) {
                        selectedPositions[base] = scratchEye[0] / length;
                        selectedPositions[base + 1] = scratchEye[1] / length;
                        selectedPositions[base + 2] = scratchEye[2] / length;
                    } else {
                        selectedPositions[base] = 0;
                        selectedPositions[base + 1] = 0;
                        selectedPositions[base + 2] = 0;
                    }
                } else {
                    selectedPositions[base] = scratchEye[0] / scratchEye[3];
                    selectedPositions[base + 1] = scratchEye[1] / scratchEye[3];
                    selectedPositions[base + 2] = scratchEye[2] / scratchEye[3];
                }
            }
            if (spot) {
                scratchLight.apply(0, 0, 1, 0, scratchEye);
                axisX = scratchEye[0];
                axisY = scratchEye[1];
                axisZ = scratchEye[2];
                selectedRawAxes[base] = axisX;
                selectedRawAxes[base + 1] = axisY;
                selectedRawAxes[base + 2] = axisZ;
                float length = (float) Math.sqrt(axisX * axisX + axisY * axisY + axisZ * axisZ);
                if (length > 0) {
                    selectedAxes[base] = axisX / length;
                    selectedAxes[base + 1] = axisY / length;
                    selectedAxes[base + 2] = axisZ / length;
                } else {
                    selectedAxes[base] = 0;
                    selectedAxes[base + 1] = 0;
                    selectedAxes[base + 2] = 0;
                }
                float angle = light.spotAngleInternal();
                selectedCutoffs[index] = angle >= 90 ? 0 :
                    (float) Math.cos(angle * Math.PI / 180);
            }
            selectedInfinite[index] = infinite;
            selectedLights[selectedCount++] = source;
        }
    }

    void releaseLights() {
        for (int i = 0; i < selectedLights.length; i++) selectedLights[i] = null;
        selectedCount = 0;
    }

    private int light(int color, Material material, float[] normal, float[] eyeDirection,
                      float[] pointEye) {
        int diffuse = material.vertexColorTracking ? color : material.diffuse;
        int ambient = material.vertexColorTracking ? color : material.ambient;
        float r = channel(material.emissive, 16), g = channel(material.emissive, 8);
        float b = channel(material.emissive, 0);
        for (int i = 0; i < selectedCount; i++) {
            Light light = selectedLights[i].light;
            int reflected = light.mode == Light.AMBIENT ? ambient : diffuse;
            float gain = light.intensity / 255;
            float lightFactor = gain;
            float specularFactor = 0;
            float lx = 0, ly = 0, lz = 0;
            float rawX = 0, rawY = 0, rawZ = 0;
            if (light.mode != Light.AMBIENT) {
                int base = i * 3;
                float attenuation = 1;
                float cone = 1;
                if (light.mode == Light.DIRECTIONAL) {
                    if (selectedInfinite[i]) {
                        lx = selectedPositions[base];
                        ly = selectedPositions[base + 1];
                        lz = selectedPositions[base + 2];
                        if (lx == 0 && ly == 0 && lz == 0) continue;
                    } else {
                        lx = selectedPositions[base] - pointEye[0];
                        ly = selectedPositions[base + 1] - pointEye[1];
                        lz = selectedPositions[base + 2] - pointEye[2];
                        float length = (float) Math.sqrt(lx * lx + ly * ly + lz * lz);
                        if (length == 0) continue;
                        lx /= length;
                        ly /= length;
                        lz /= length;
                    }
                } else if (selectedInfinite[i]) {
                    // A projective transform may put a positional light at w=0.
                    // Its normalized eye XYZ is then the vertex-to-light
                    // direction and distance attenuation does not apply.
                    lx = selectedPositions[base];
                    ly = selectedPositions[base + 1];
                    lz = selectedPositions[base + 2];
                    rawX = selectedRawPositions[base];
                    rawY = selectedRawPositions[base + 1];
                    rawZ = selectedRawPositions[base + 2];
                    if (lx == 0 && ly == 0 && lz == 0) continue;
                } else {
                    rawX = selectedPositions[base] - pointEye[0];
                    rawY = selectedPositions[base + 1] - pointEye[1];
                    rawZ = selectedPositions[base + 2] - pointEye[2];
                    float distance2 = rawX * rawX + rawY * rawY + rawZ * rawZ;
                    if (distance2 == 0) continue;
                    float distance = (float) Math.sqrt(distance2);
                    float denominator = light.constantInternal() +
                        light.linearInternal() * distance +
                        light.quadraticInternal() * distance2;
                    if (denominator <= 0) continue;
                    attenuation = 1 / denominator;
                    lx = rawX / distance;
                    ly = rawY / distance;
                    lz = rawZ / distance;
                }
                if (light.mode == Light.SPOT) {
                    float cutoff = selectedCutoffs[i];
                    if (light.spotAngleInternal() == 0) {
                        // The zero-degree cone is exact collinearity of the
                        // represented vectors, without widening it by a dot
                        // product tolerance.
                        double ax = selectedRawAxes[base];
                        double ay = selectedRawAxes[base + 1];
                        double az = selectedRawAxes[base + 2];
                        if (ax == 0 && ay == 0 && az == 0) continue;
                        if (selectedInfinite[i]) {
                            rawX = selectedRawPositions[base];
                            rawY = selectedRawPositions[base + 1];
                            rawZ = selectedRawPositions[base + 2];
                        }
                        double cx = (double) rawY * az - (double) rawZ * ay;
                        double cy = (double) rawZ * ax - (double) rawX * az;
                        double cz = (double) rawX * ay - (double) rawY * ax;
                        if (cx != 0 || cy != 0 || cz != 0) continue;
                        if ((double) rawX * ax + (double) rawY * ay +
                                (double) rawZ * az <= 0) {
                            continue;
                        }
                        cone = 1;
                    } else {
                        float alignment = lx * selectedAxes[base] +
                            ly * selectedAxes[base + 1] + lz * selectedAxes[base + 2];
                        if (alignment < -1) alignment = -1;
                        if (alignment > 1) alignment = 1;
                        if (alignment < cutoff) continue;
                        cone = pow0(alignment, light.spotExponentInternal());
                    }
                }
                float facing = normal[0] * lx + normal[1] * ly + normal[2] * lz;
                if (facing <= 0) continue;
                lightFactor = attenuation * cone * facing * gain;
                specularFactor = attenuation * cone * gain;
            }
            float highlight = 0;
            if (light.mode != Light.AMBIENT && material.specular != 0) {
                if (material.shininess == 0) {
                    // 0^0 is 1: a zero exponent keeps the specular term even
                    // when the half-vector dot product is nonpositive.
                    highlight = specularFactor;
                } else {
                    float hx = lx + eyeDirection[0];
                    float hy = ly + eyeDirection[1];
                    float hz = lz + eyeDirection[2];
                    float length = (float) Math.sqrt(hx * hx + hy * hy + hz * hz);
                    if (length > 0) {
                        float alignment = (normal[0] * hx + normal[1] * hy +
                            normal[2] * hz) / length;
                        if (alignment > 0) {
                            highlight = specularFactor *
                                pow0(Math.min(1, alignment), material.shininess);
                        }
                    }
                }
            }
            int lightRed = channel(light.color, 16);
            int lightGreen = channel(light.color, 8);
            int lightBlue = channel(light.color, 0);
            int materialRed = channel(material.specular, 16);
            int materialGreen = channel(material.specular, 8);
            int materialBlue = channel(material.specular, 0);
            r += lightRed * (lightFactor * channel(reflected, 16) +
                highlight * materialRed);
            g += lightGreen * (lightFactor * channel(reflected, 8) +
                highlight * materialGreen);
            b += lightBlue * (lightFactor * channel(reflected, 0) +
                highlight * materialBlue);
        }
        return diffuse & 0xff000000 | clamp(r) << 16 | clamp(g) << 8 | clamp(b);
    }

    private static boolean isAffine(float[] matrix) {
        return matrix[12] == 0 && matrix[13] == 0 && matrix[14] == 0 && matrix[15] == 1;
    }

    private static int channel(int color, int shift) {
        return color >>> shift & 255;
    }

    private static int clamp(float value) {
        return Math.min(255, Math.max(0, (int) (value + .5f)));
    }

    // Grows the native depth buffer to at least count values.
    private static native void bindDepth0(int count);

    private static native void clear0(int[] pixels, int[] view,
                                      int color, boolean colorClear, boolean depthClear,
                                      int[] image, int[] crop, boolean opaque);

    // Null ranges select the whole [first, end) interval.
    private static native void prepareVertices0(float[] vertices, int end,
                                               short[] positions, int positionComponents,
                                               float[] positionScaleBias, float[] projection,
                                               short[] texCoords, int texComponents,
                                               float[] texScaleBias, float[] textureMatrix,
                                               short[] secondTexCoords, int secondTexComponents,
                                               float[] secondTexScaleBias,
                                               float[] secondTextureMatrix,
                                               boolean constantColor, int color, float alpha,
                                               int first, int[] ranges,
                                               boolean perspectiveCorrection);

    private static native boolean shadeDirectional0(float[] vertices, int end, short[] normals,
                                                    float[] inverse, int emissive, int ambient,
                                                    int diffuse, int ambientColor, float ambientIntensity,
                                                    int directionalColor, float directionalIntensity,
                                                    float[] direction, boolean directionalFirst, float alpha,
                                                    int first, int[] ranges, int normalSize);

    private static native void draw0(int[] pixels, int[] view,
                                    float[] vertices, int vertexCount, int[] strips, int[] indices,
                                    int[] texture, int[] state, int[] mipmaps,
                                    int[] secondTexture, int[] secondState, int[] secondMipmaps);

    private static native float pow0(float value, float exponent);
}
