package com.pes2017.recomp

import android.content.Context
import android.view.ViewGroup
import android.widget.LinearLayout
import android.widget.TextView
import com.pes2017.recomp.patch.PatchContentCategory
import com.pes2017.recomp.patch.PatchContentVerdict

/**
 * The words for a patch-contents category, shared by the install summary
 * and the installed-patch contents menu so both screens explain a
 * category the same way: what it holds, and what turning it off loses.
 */
object PatchCategoryText {

    fun label(context: Context, category: PatchContentCategory): String =
        context.getString(
            when (category) {
                PatchContentCategory.CLUB_PLAYER -> R.string.patch_category_club_player
                PatchContentCategory.KIT -> R.string.patch_category_kit
                PatchContentCategory.FACE -> R.string.patch_category_face
                PatchContentCategory.STADIUM -> R.string.patch_category_stadium
                PatchContentCategory.HUD -> R.string.patch_category_hud
                PatchContentCategory.INTRO -> R.string.patch_category_intro
                PatchContentCategory.MENU -> R.string.patch_category_menu
                PatchContentCategory.LOADING -> R.string.patch_category_loading
                PatchContentCategory.MUSIC -> R.string.patch_category_music
                PatchContentCategory.BALL_BOOTS -> R.string.patch_category_ball_boots
                PatchContentCategory.TURF_ADBOARD -> R.string.patch_category_turf_adboard
                PatchContentCategory.LOGO -> R.string.patch_category_logo
                PatchContentCategory.DATABASE -> R.string.patch_category_database
                PatchContentCategory.LANGUAGE -> R.string.patch_category_language
                PatchContentCategory.MIXED -> R.string.patch_category_mixed
                PatchContentCategory.OTHER -> R.string.patch_category_other
            },
        )

    /** What the category holds and what switching it off gives back. */
    fun description(context: Context, category: PatchContentCategory): String =
        context.getString(
            when (category) {
                PatchContentCategory.CLUB_PLAYER ->
                    R.string.patch_category_club_player_desc
                PatchContentCategory.KIT -> R.string.patch_category_kit_desc
                PatchContentCategory.FACE -> R.string.patch_category_face_desc
                PatchContentCategory.STADIUM -> R.string.patch_category_stadium_desc
                PatchContentCategory.HUD -> R.string.patch_category_hud_desc
                PatchContentCategory.INTRO -> R.string.patch_category_intro_desc
                PatchContentCategory.MENU -> R.string.patch_category_menu_desc
                PatchContentCategory.LOADING -> R.string.patch_category_loading_desc
                PatchContentCategory.MUSIC -> R.string.patch_category_music_desc
                PatchContentCategory.BALL_BOOTS ->
                    R.string.patch_category_ball_boots_desc
                PatchContentCategory.TURF_ADBOARD ->
                    R.string.patch_category_turf_adboard_desc
                PatchContentCategory.LOGO -> R.string.patch_category_logo_desc
                PatchContentCategory.DATABASE -> R.string.patch_category_database_desc
                PatchContentCategory.LANGUAGE -> R.string.patch_category_language_desc
                PatchContentCategory.MIXED -> R.string.patch_category_mixed_desc
                PatchContentCategory.OTHER -> R.string.patch_category_other_desc
            },
        )

    /** The explanation line shown under a category switch. */
    fun explanationView(
        context: Context,
        category: PatchContentCategory,
    ): TextView = TextView(context, null, 0, R.style.SettingHint).apply {
        text = description(context, category)
        val density = resources.displayMetrics.density
        setPadding(
            (38 * density).toInt(),
            0,
            (10 * density).toInt(),
            (6 * density).toInt(),
        )
        layoutParams = LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT,
            ViewGroup.LayoutParams.WRAP_CONTENT,
        )
    }

    /**
     * What one component holds beyond its group label. A mixed file
     * lists its shares; so does a file named by its dominant category
     * when a second kind is a real part of it, because switching that
     * file off loses the second kind too. An unrecognized file names
     * the inner paths found inside it.
     */
    fun composition(
        context: Context,
        category: PatchContentCategory,
        verdict: PatchContentVerdict?,
    ): String {
        if (verdict == null) return ""
        val secondShare = verdict.shares.getOrNull(1)?.second ?: 0
        if (category == PatchContentCategory.MIXED || secondShare >= 10) {
            val shares = verdict.shares.take(3).joinToString(" · ") {
                (shareCategory, percent) ->
                "${label(context, shareCategory)} $percent%"
            }
            return "\n" + context.getString(
                R.string.patch_contents_file_contains,
                shares,
            )
        }
        if (category != PatchContentCategory.OTHER ||
            verdict.unknownPrefixes.isEmpty()
        ) {
            return ""
        }
        return "\n" + verdict.unknownPrefixes.joinToString(", ") {
            "${it.first} ${it.second}%"
        }
    }
}
