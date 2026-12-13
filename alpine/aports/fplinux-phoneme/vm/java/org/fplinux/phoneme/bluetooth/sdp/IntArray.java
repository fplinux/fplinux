// SPDX-License-Identifier: GPL-2.0-only
package org.fplinux.phoneme.bluetooth.sdp;

/** Small integer-array helpers that avoid CLDC-absent library classes. */
final class IntArray {
    private IntArray() {
    }

    /** Returns a sorted copy; the caller's array is never modified. */
    static int[] sortedCopy(int[] source) {
        int[] result = new int[source.length];
        System.arraycopy(source, 0, result, 0, source.length);
        if (result.length > 1) {
            int[] scratch = new int[result.length];
            mergeSort(result, scratch, 0, result.length);
        }
        return result;
    }

    private static void mergeSort(int[] values, int[] scratch, int from, int to) {
        if (to - from < 2) {
            return;
        }
        int middle = (from + to) / 2;
        mergeSort(values, scratch, from, middle);
        mergeSort(values, scratch, middle, to);
        int left = from;
        int right = middle;
        int out = from;
        while (left < middle && right < to) {
            if (values[left] <= values[right]) {
                scratch[out++] = values[left++];
            } else {
                scratch[out++] = values[right++];
            }
        }
        while (left < middle) {
            scratch[out++] = values[left++];
        }
        while (right < to) {
            scratch[out++] = values[right++];
        }
        System.arraycopy(scratch, from, values, from, to - from);
    }

    /** True when a value occurs more than once in an already sorted array. */
    static boolean hasDuplicate(int[] sorted) {
        for (int i = 1; i < sorted.length; i++) {
            if (sorted[i - 1] == sorted[i]) {
                return true;
            }
        }
        return false;
    }

    /** Membership test in an already sorted array. */
    static boolean contains(int[] sorted, int value) {
        int low = 0;
        int high = sorted.length - 1;
        while (low <= high) {
            int middle = (low + high) / 2;
            if (sorted[middle] == value) {
                return true;
            }
            if (sorted[middle] < value) {
                low = middle + 1;
            } else {
                high = middle - 1;
            }
        }
        return false;
    }
}
