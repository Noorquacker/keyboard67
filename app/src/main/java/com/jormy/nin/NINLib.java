package com.jormy.nin;

@Api
public class NINLib {
    @Api
    public static native int getUnicodeBackIndex(String str, int i);

    @Api
    public static native int getUnicodeFrontIndex(String str, int i);

    @Api
    public static native void init(int i, int i2, int i3, int i4);

    @Api
    public static native void memTestStep();

    @Api
    public static native void onChangeAppOrTextbox(String str, String str2, String str3);

    @Api
    public static native void onEditorChangeTypeClass(String str, String str2);

    @Api
    public static native void onExternalSelChange();

    @Api
    public static native void onTextSelection(String str, String str2, String str3, String str4);

    @Api
    public static native void onTouchEvent(int i, int i2, float f, float f2, float f3, float f4, long j);

    @Api
    public static native void onWordDestruction(String str, String str2);

    @Api
    public static native int processBackspaceAllowance(String str, String str2, int i);

    @Api
    public static native long processSoftKeyboardCursorMovementLeft(String str);

    @Api
    public static native long processSoftKeyboardCursorMovementRight(String str);

    @Api
    public static native void step();

    @Api
    public static native long syncTiming(long j);

    /**
     * Whether the frame just rendered differed from the previous one. Implemented by the 64-bit
     * bridge only; the original 32-bit library does not have it (UnsatisfiedLinkError).
     */
    public static native boolean frameChanged();

    /**
     * Tells the engine whether the system is in dark (0) or light (1) mode; it switches between its
     * dark and light theme on the next step(). GL thread only. 64-bit bridge only, like frameChanged().
     */
    public static native void setKeyboardStyle(int style);

    /**
     * Compiles code the engine used in earlier runs until another thread calls into it. 64-bit bridge
     * only. Meant for a background thread, right after this class was loaded.
     */
    public static native void warmUp();

    static {
        System.loadLibrary("gl2jni");
    }
}
