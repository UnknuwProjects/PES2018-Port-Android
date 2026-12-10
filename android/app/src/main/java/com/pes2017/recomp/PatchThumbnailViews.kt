package com.pes2017.recomp

import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.view.View
import android.widget.HorizontalScrollView
import android.widget.ImageView
import android.widget.LinearLayout
import com.pes2017.recomp.patch.CpkThumbnail
import com.pes2017.recomp.patch.DdsDecoder
import java.util.Locale

/** Bitmaps for CPK preview thumbnails (PNG/JPG directly, DDS decoded). */
object PatchThumbnailBitmaps {

    fun bitmap(thumbnail: CpkThumbnail): Bitmap? {
        val ext = thumbnail.path.substringAfterLast('.', "").lowercase(Locale.US)
        return try {
            if (ext == "dds") {
                val image = DdsDecoder.decode(thumbnail.bytes) ?: return null
                Bitmap.createBitmap(
                    image.argb, image.width, image.height, Bitmap.Config.ARGB_8888,
                )
            } else {
                val options = BitmapFactory.Options().apply {
                    inJustDecodeBounds = true
                }
                BitmapFactory.decodeByteArray(
                    thumbnail.bytes, 0, thumbnail.bytes.size, options,
                )
                var sample = 1
                while (options.outWidth / sample > 320 ||
                    options.outHeight / sample > 320
                ) {
                    sample *= 2
                }
                BitmapFactory.decodeByteArray(
                    thumbnail.bytes, 0, thumbnail.bytes.size,
                    BitmapFactory.Options().apply { inSampleSize = sample },
                )
            }
        } catch (_: Exception) {
            null
        }
    }

    /**
     * A horizontal strip of preview images with their inner paths as
     * captions, or null when none decode. Shown above a component's
     * switch, so the player sees what enabling/installing it changes.
     */
    fun strip(context: Context, thumbnails: List<CpkThumbnail>): View? {
        val density = context.resources.displayMetrics.density
        val row = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            setPadding((28 * density).toInt(), 0, 0, (6 * density).toInt())
        }
        var shown = 0
        for (thumbnail in thumbnails) {
            val bitmap = bitmap(thumbnail) ?: continue
            val cell = LinearLayout(context).apply {
                orientation = LinearLayout.VERTICAL
                layoutParams = LinearLayout.LayoutParams(
                    (84 * density).toInt(),
                    LinearLayout.LayoutParams.WRAP_CONTENT,
                ).apply { marginEnd = (8 * density).toInt() }
            }
            cell.addView(
                ImageView(context).apply {
                    setImageBitmap(bitmap)
                    adjustViewBounds = true
                    maxHeight = (72 * density).toInt()
                    scaleType = ImageView.ScaleType.FIT_CENTER
                    contentDescription = thumbnail.path
                },
            )
            cell.addView(
                android.widget.TextView(context).apply {
                    text = thumbnail.path.substringAfterLast('/')
                    textSize = 10f
                    maxLines = 2
                },
            )
            row.addView(cell)
            shown++
        }
        if (shown == 0) return null
        return HorizontalScrollView(context).apply {
            isHorizontalScrollBarEnabled = false
            addView(row)
        }
    }
}
