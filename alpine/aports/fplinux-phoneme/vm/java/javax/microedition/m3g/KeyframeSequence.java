// SPDX-License-Identifier: GPL-2.0-only
package javax.microedition.m3g;

import java.util.Hashtable;

public class KeyframeSequence extends Object3D {
    public static final int LINEAR = 176;
    public static final int SLERP = 177;
    public static final int SPLINE = 178;
    public static final int SQUAD = 179;
    public static final int STEP = 180;
    public static final int CONSTANT = 192;
    public static final int LOOP = 193;

    private final int interpolation;
    private final int components;
    private final int[] time;
    private final float[][] values;
    private int first, last, duration;
    private int repeat = CONSTANT;

    public KeyframeSequence(int frames, int components, int interpolation) {
        if (frames <= 0 || components <= 0 || interpolation < LINEAR ||
                interpolation > STEP ||
                ((interpolation == SLERP || interpolation == SQUAD) &&
                 components != 4)) {
            throw new IllegalArgumentException("keyframe format");
        }
        this.interpolation = interpolation;
        this.components = components;
        time = new int[frames];
        values = new float[frames][components];
        last = frames - 1;
    }

    public void setKeyframe(int index, int position, float[] vector) {
        if (position < 0 || vector.length < components) {
            throw new IllegalArgumentException("keyframe values");
        }
        synchronized (STATE_LOCK) {
            time[index] = position;
            System.arraycopy(vector, 0, values[index], 0, components);
            if (interpolation == SLERP || interpolation == SQUAD) {
                normalizeQuaternion(values[index]);
            }
        }
    }

    // A null vector asks for the time alone.
    public int getKeyframe(int index, float[] vector) {
        synchronized (STATE_LOCK) {
            if (vector != null) {
                if (vector.length < components) throw new IllegalArgumentException("keyframe values");
                System.arraycopy(values[index], 0, vector, 0, components);
            }
            return time[index];
        }
    }

    public int getKeyframeCount() {
        synchronized (STATE_LOCK) { return time.length; }
    }

    public int getComponentCount() {
        return components;
    }

    final int componentCountInternal() {
        return components;
    }

    public int getInterpolationType() {
        return interpolation;
    }

    public int getRepeatMode() {
        synchronized (STATE_LOCK) { return repeat; }
    }

    public int getValidRangeFirst() {
        synchronized (STATE_LOCK) { return first; }
    }

    public int getValidRangeLast() {
        synchronized (STATE_LOCK) { return last; }
    }

    public void setDuration(int length) {
        if (length <= 0) {
            throw new IllegalArgumentException("animation duration");
        }
        synchronized (STATE_LOCK) { duration = length; }
    }

    public int getDuration() {
        synchronized (STATE_LOCK) { return duration; }
    }

    public void setRepeatMode(int mode) {
        if (mode != CONSTANT && mode != LOOP) {
            throw new IllegalArgumentException("repeat mode");
        }
        synchronized (STATE_LOCK) { repeat = mode; }
    }

    public void setValidRange(int start, int end) {
        if (start < 0 || end < 0 || start >= time.length || end >= time.length) {
            throw new IndexOutOfBoundsException();
        }
        synchronized (STATE_LOCK) {
            first = start;
            last = end;
        }
    }

    // The validity of a sequence is checked when animation uses it, as
    // required by the deferred exceptions of M3G.
    void validate() {
        synchronized (STATE_LOCK) {
        if (duration <= 0) {
            throw new IllegalStateException("keyframe duration");
        }
        int index = first;
        for (int i = 1, count = validCount(); i < count; i++) {
            int following = next(index);
            if (time[following] < time[index]) {
                throw new IllegalStateException("keyframe order");
            }
            index = following;
        }
        if (duration < time[last]) {
            throw new IllegalStateException("keyframe duration");
        }
        }
    }

    float[] sample(float position) {
        synchronized (STATE_LOCK) {
        double t = position;
        boolean negative = position < 0;
        if (duration > 0 && repeat == LOOP) {
            t %= duration;
            if (t < 0) {
                t += duration;
            }
        }
        int count = validCount();
        if (count == 1) {
            return values[first];
        }
        if (repeat == LOOP) {
            // Keyframes repeat with the sequence duration, including the
            // segment that crosses the loop seam. The sign is kept separately:
            // a finite negative remainder can still be smaller than one double
            // step at the duration, so the explicit left limit is selected
            // instead of treating the rounded time as the following cycle.
            double seam = (double) duration - time[last] + time[first];
            if (negative && t >= duration) {
                if (time[last] < duration) {
                    // STEP holds the seam segment; continuous interpolation
                    // falls through to the ordinary seam branch below.
                    if (interpolation == STEP) return values[last];
                } else {
                    // duration == time[last] by validate(). Continuous
                    // interpolation approaches the first key of a coincident
                    // endpoint group; STEP holds the preceding segment.
                    int groupStart = last;
                    while (groupStart != first && time[previous(groupStart)] == time[last]) {
                        groupStart = previous(groupStart);
                    }
                    if (interpolation != STEP) return values[groupStart];
                    return groupStart == first ? values[last] : values[previous(groupStart)];
                }
            }
            if (t < time[first]) {
                if (seam <= 0) return values[last];
                // A negative remainder is the left side of the cycle; STEP
                // must not depend on a ratio that can round to 1 at the seam.
                if (negative && interpolation == STEP) return values[last];
                return between(last, first,
                    (t + duration - time[last]) / seam,
                    (double) time[last] - duration, time[first]);
            }
            if (t >= time[last]) {
                if (seam <= 0) return values[last];
                return between(last, first, (t - time[last]) / seam,
                    time[last], (double) time[first] + duration);
            }
        } else if (t < time[first]) {
            return values[first];
        }

        // At a coincident group the next segment starts with its highest index.
        int a = first;
        while (a != last && time[next(a)] == time[a]) {
            a = next(a);
        }
        for (;;) {
            if (a == last) {
                return values[a];
            }
            int b = next(a);
            double tb = time[b];
            if (t < tb) {
                return between(a, b, (t - time[a]) / (tb - time[a]),
                    time[a], tb);
            }
            a = b;
            while (a != last && time[next(a)] == time[a]) {
                a = next(a);
            }
        }
        }
    }

    private int validCount() {
        return first <= last ? last - first + 1 :
            time.length - first + last + 1;
    }

    private int next(int index) {
        if (index == last) return first;
        return index + 1 == time.length ? 0 : index + 1;
    }

    private int previous(int index) {
        if (index == first) return last;
        return index == 0 ? time.length - 1 : index - 1;
    }

    private float[] between(int a, int b, double ratio, double ta, double tb) {
        if (interpolation == STEP) {
            return ratio < 1 ? values[a] : values[b];
        }
        float[] out = new float[components];
        if (interpolation == SLERP) {
            slerp(values[a], values[b], (float) ratio, out);
        } else if (interpolation == SQUAD) {
            squad(a, b, ratio, ta, tb, out);
        } else if (interpolation == SPLINE) {
            spline(a, b, ratio, ta, tb, out);
        } else {
            for (int i = 0; i < components; i++) {
                out[i] = values[a][i] +
                    (values[b][i] - values[a][i]) * (float) ratio;
            }
        }
        return out;
    }

    private void spline(int a, int b, double ratio, double ta, double tb, float[] out) {
        int p = previous(a), n = next(b);
        double tp = time[p], tn = time[n];
        boolean firstEndpoint = a == first, lastEndpoint = b == last;
        if (repeat == LOOP) {
            if (a == first || ta < time[a]) tp -= duration;
            if (lastEndpoint || tb > time[b]) tn += duration;
        }
        double t2 = ratio * ratio, t3 = t2 * ratio;
        for (int i = 0; i < components; i++) {
            double value = values[a][i], following = values[b][i];
            // Catmull-Rom centered differences, scaled for the actual keyframe
            // intervals. CONSTANT endpoints use zero tangents.
            double incoming = repeat != LOOP && firstEndpoint ? 0 :
                (following - values[p][i]) * (tb - ta) / (tb - tp);
            double outgoing = repeat != LOOP && lastEndpoint ? 0 :
                (values[n][i] - value) * (tb - ta) / (tn - ta);
            out[i] = (float) ((2 * t3 - 3 * t2 + 1) * value +
                (t3 - 2 * t2 + ratio) * incoming +
                (-2 * t3 + 3 * t2) * following + (t3 - t2) * outgoing);
        }
    }

    // Signed spherical interpolation of unit quaternions. The keyframe sign is
    // part of the encoded rotation path and must not be preconditioned. The
    // perpendicular component keeps the path well conditioned near the
    // antipodal endpoint; only exactly opposite quaternions are undefined.
    private static void slerp(float[] a, float[] b, float ratio, float[] out) {
        double aa = 0, bb = 0, ab = 0;
        for (int i = 0; i < 4; i++) {
            double av = a[i], bv = b[i];
            aa += av * av;
            bb += bv * bv;
            ab += av * bv;
        }
        if (aa == 0 || bb == 0) {
            for (int i = 0; i < 4; i++) {
                out[i] = ratio < .5f ? a[i] : b[i];
            }
            return;
        }
        double cosine = ab / Math.sqrt(aa * bb);
        if (cosine > 1) cosine = 1;
        if (cosine < -1) cosine = -1;
        if (cosine > .9995) {
            for (int i = 0; i < 4; i++) {
                out[i] = (float) (a[i] + ((double) b[i] - a[i]) * ratio);
            }
            normalizeQuaternion(out);
            return;
        }

        double projection = ab / aa;
        double p0 = b[0] - projection * a[0];
        double p1 = b[1] - projection * a[1];
        double p2 = b[2] - projection * a[2];
        double p3 = b[3] - projection * a[3];
        double length = Math.sqrt(p0 * p0 + p1 * p1 + p2 * p2 + p3 * p3);
        if (length == 0) {
            // Exactly opposite quaternions leave the path undefined.
            for (int i = 0; i < 4; i++) {
                out[i] = ratio < .5f ? a[i] : b[i];
            }
            return;
        }

        double angle = acos(cosine);
        double theta = ratio * angle;
        double cosineTheta = Math.cos(theta), sineTheta = Math.sin(theta) / length;
        out[0] = (float) (cosineTheta * a[0] + sineTheta * p0);
        out[1] = (float) (cosineTheta * a[1] + sineTheta * p1);
        out[2] = (float) (cosineTheta * a[2] + sineTheta * p2);
        out[3] = (float) (cosineTheta * a[3] + sineTheta * p3);
        normalizeQuaternion(out);
    }

    // SQUAD uses the quaternion cubic from the specification: keyframe
    // tangents are centered quaternion-log differences, scaled for irregular
    // keyframe timing, and the segment interpolates the intermediate control
    // quaternions with a second slerp.
    private void squad(int a, int b, double ratio, double ta, double tb, float[] out) {
        int p = previous(a), n = next(b);
        double tp = time[p], tn = time[n];
        boolean firstEndpoint = a == first, lastEndpoint = b == last;
        if (repeat == LOOP) {
            if (a == first || ta < time[a]) tp -= duration;
            if (lastEndpoint || tb > time[b]) tn += duration;
        }

        float[] qa = values[a], qb = values[b];
        float[] middle = log(multiply(inverse(qa), qb));
        float[] tangentA, tangentB;
        if (repeat != LOOP && firstEndpoint) {
            tangentA = new float[3];
        } else {
            float[] previousLog = log(multiply(inverse(values[p]), qa));
            tangentA = averageTangent(previousLog, middle,
                (float) (2 * (tb - ta) / (tb - tp)));
        }
        if (repeat != LOOP && lastEndpoint) {
            tangentB = new float[3];
        } else {
            float[] nextLog = log(multiply(inverse(qb), values[n]));
            tangentB = averageTangent(middle, nextLog,
                (float) (2 * (tb - ta) / (tn - ta)));
        }

        float[] controlA = multiply(qa, exp(scale(subtract(tangentA, middle), .5f)));
        float[] controlB = multiply(qb, exp(scale(subtract(middle, tangentB), .5f)));

        float[] inner = new float[4], control = new float[4];
        slerp(qa, qb, (float) ratio, inner);
        slerp(controlA, controlB, (float) ratio, control);
        slerp(inner, control, (float) (2 * ratio * (1 - ratio)), out);
    }

    private static float[] averageTangent(float[] first, float[] second, float scale) {
        return new float[] {
            (first[0] + second[0]) * .5f * scale,
            (first[1] + second[1]) * .5f * scale,
            (first[2] + second[2]) * .5f * scale,
        };
    }

    private static float[] subtract(float[] a, float[] b) {
        return new float[] { a[0] - b[0], a[1] - b[1], a[2] - b[2] };
    }

    private static float[] scale(float[] vector, float factor) {
        return new float[] {
            vector[0] * factor, vector[1] * factor, vector[2] * factor,
        };
    }

    private static double acos(double cosine) {
        double low = 0, high = Math.PI;
        for (int i = 0; i < 24; i++) {
            double middle = (low + high) / 2;
            if (Math.cos(middle) > cosine) low = middle;
            else high = middle;
        }
        return (low + high) / 2;
    }

    private static float[] inverse(float[] q) {
        return new float[] { -q[0], -q[1], -q[2], q[3] };
    }

    private static float[] multiply(float[] a, float[] b) {
        return new float[] {
            a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1],
            a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
            a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3],
            a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2],
        };
    }

    // The SQUAD formula works with the rotation vector, so log returns the
    // full rotation angle; exp is its inverse and uses half of that angle in
    // the quaternion components.
    private static float[] log(float[] q) {
        float length = (float) Math.sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2]);
        if (length < 1e-6f) return new float[3];
        float angle = 2 * (float) acos(Math.max(-1, Math.min(1, q[3])));
        float factor = angle / length;
        return new float[] { q[0] * factor, q[1] * factor, q[2] * factor };
    }

    private static float[] exp(float[] vector) {
        float angle = (float) Math.sqrt(vector[0] * vector[0] +
            vector[1] * vector[1] + vector[2] * vector[2]);
        float factor = angle < 1e-6f ? .5f :
            (float) Math.sin(angle / 2) / angle;
        return new float[] {
            vector[0] * factor, vector[1] * factor, vector[2] * factor,
            (float) Math.cos(angle / 2),
        };
    }

    private static void normalizeQuaternion(float[] q) {
        double length2 = 0;
        for (int i = 0; i < 4; i++) {
            length2 += (double) q[i] * q[i];
        }
        double length = Math.sqrt(length2);
        if (length == 0) return;
        for (int i = 0; i < 4; i++) q[i] = (float) (q[i] / length);
    }

    Object3D newCopy() {
        return new KeyframeSequence(time.length, components, interpolation);
    }

    void copyFields(Object3D copy, Hashtable copies) {
        super.copyFields(copy, copies);
        KeyframeSequence target = (KeyframeSequence) copy;
        target.duration = duration;
        target.repeat = repeat;
        target.first = first;
        target.last = last;
        for (int i = 0; i < time.length; i++) {
            target.time[i] = time[i];
            System.arraycopy(values[i], 0, target.values[i], 0, components);
            if (interpolation == SLERP || interpolation == SQUAD) {
                normalizeQuaternion(target.values[i]);
            }
        }
    }
}
