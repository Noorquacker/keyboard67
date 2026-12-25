package com.nqind.keyboard67

import android.content.Context
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Rect
import android.graphics.Typeface
import android.icu.lang.UCharacter
import android.icu.lang.UProperty
import android.icu.text.BreakIterator
import android.os.Build
import android.util.Log
import java.io.File
import java.io.InputStream
import kotlin.math.ceil

/**
 * Draws emoji for the engine, which cannot draw color fonts itself. Uses the device's emoji font, or a
 * font file the user picked in the settings. Called by the bridge (emoji.cpp).
 */
object EmojiRenderer {
    private const val TAG = "EmojiRenderer"
    private const val FONT_FILE = "emoji-font.ttf"
    private const val EMOJI_STYLE = '\uFE0F'

    private fun fontFile(context: Context) = File(context.filesDir, FONT_FILE)

    private val paint by lazy {
        Paint(Paint.ANTI_ALIAS_FLAG or Paint.FILTER_BITMAP_FLAG).apply {
            color = Color.WHITE // for fonts without colors; the engine's own glyphs are white as well
            // Android falls back to its own fonts for emoji the typeface does not have.
            SoftKeyboard.keyboard?.let { loadFont(fontFile(it)) }?.let { typeface = it }
        }
    }

    private fun loadFont(file: File): Typeface? {
        if (!file.exists()) return null
        return try {
            if (Build.VERSION.SDK_INT >= 26) Typeface.Builder(file).build() else Typeface.createFromFile(file)
        } catch (e: RuntimeException) {
            Log.w(TAG, "cannot load $file", e)
            null
        }
    }

    fun hasCustomFont(context: Context) = fontFile(context).exists()

    /** Returns whether [source] is a font with emoji; it is used from the next start of the keyboard on. */
    fun installFont(context: Context, source: InputStream): Boolean {
        val candidate = File(context.filesDir, "$FONT_FILE.new")
        candidate.outputStream().use { source.copyTo(it) }
        val usable = loadFont(candidate) != null && candidate.renameTo(fontFile(context))
        if (!usable) candidate.delete()
        return usable
    }

    fun removeFont(context: Context) = fontFile(context).delete()

    /**
     * Whether [emoji] is a single character that is shown as black text unless the emoji style is asked
     * for, such as U+203C. For others that would make Android prefer its own font to the user's.
     */
    private fun isTextByDefault(emoji: String): Boolean {
        if (emoji.codePointCount(0, emoji.length) != 1) return false
        return Build.VERSION.SDK_INT < 28 ||
                !UCharacter.hasBinaryProperty(emoji.codePointAt(0), UProperty.EMOJI_PRESENTATION)
    }

    /**
     * [utf8] is one emoji. Returns width, height, ascent and advance in pixels followed by the ARGB
     * pixels, or null if there is no glyph for it.
     */
    @JvmStatic
    @Synchronized
    fun draw(utf8: ByteArray, size: Int): IntArray? {
        val plain = String(utf8, Charsets.UTF_8)
        val text = (plain + EMOJI_STYLE).takeIf { isTextByDefault(plain) && paint.hasGlyph(it) } ?: plain
        if (!paint.hasGlyph(text)) return null
        paint.textSize = size.toFloat()
        val bounds = Rect()
        paint.getTextBounds(text, 0, text.length, bounds)
        val advance = ceil(paint.measureText(text)).toInt()
        val width = maxOf(advance, bounds.right)
        val height = bounds.height()
        if (width <= 0 || height <= 0) return null
        val bitmap = Bitmap.createBitmap(width, height, Bitmap.Config.ARGB_8888)
        Canvas(bitmap).drawText(text, 0f, -bounds.top.toFloat(), paint)
        val out = IntArray(4 + width * height)
        out[0] = width
        out[1] = height
        out[2] = -bounds.top
        out[3] = advance
        bitmap.getPixels(out, 4, width, 0, 0, width, height)
        bitmap.recycle()
        return out
    }

    /** Removes what this device has no glyph for from the emoji browser's list (":name:icon:emoji..." lines). */
    @JvmStatic
    @Synchronized
    fun filterList(utf8: ByteArray): ByteArray {
        val context = SoftKeyboard.keyboard ?: return utf8
        val key = listOf(utf8.contentHashCode(), Build.FINGERPRINT, fontFile(context).lastModified()).hashCode()
        val cache = File(context.cacheDir, "emoji-list-$key")
        if (cache.exists()) return cache.readBytes()
        val characters = BreakIterator.getCharacterInstance()
        val filtered = String(utf8, Charsets.UTF_8).lineSequence().joinToString("\n") { line ->
            val start = line.indexOf(':', line.indexOf(':', 1) + 1) + 1
            buildString {
                append(line, 0, start)
                val emoji = line.substring(start)
                characters.setText(emoji)
                var from = 0
                while (true) {
                    val to = characters.next()
                    if (to == BreakIterator.DONE) break
                    val one = emoji.substring(from, to)
                    if (paint.hasGlyph(one)) append(one)
                    from = to
                }
            }
        }.toByteArray(Charsets.UTF_8)
        val unfinished = File(context.cacheDir, "emoji-list.tmp")
        unfinished.writeBytes(filtered)
        unfinished.renameTo(cache)
        return filtered
    }
}
