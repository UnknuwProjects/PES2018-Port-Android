package com.pes2017.recomp.patch

import java.text.Normalizer
import java.util.Locale

/**
 * What a patch component appears to be, judged only from its CPK name.
 *
 * Patch packs usually name their CPKs after their contents
 * (`stadium_...`, `kit_...`, `scoreboard_...`), but a name is a hint, not
 * proof: the CPK contents are not opened during the scan, so a component
 * whose name says nothing lands in [OTHER] and is shown by its file name
 * rather than guessed at. The edit save is the one component whose contents
 * are known for certain: it carries the clubs and players.
 */
enum class PatchContentCategory {
    CLUB_PLAYER,
    KIT,
    FACE,
    STADIUM,
    HUD,
    INTRO,
    MENU,
    LOADING,
    MUSIC,
    BALL_BOOTS,
    TURF_ADBOARD,
    LOGO,
    DATABASE,
    LANGUAGE,
    OTHER,
}

/** One selectable CPK of a patch, with the category its name suggests. */
data class PatchContentItem(
    val name: String,
    val size: Long,
    val category: PatchContentCategory,
    val listed: Boolean,
    val priority: Int?,
)

object PatchContents {

    /**
     * The presentation categories a player may want to keep stock while
     * installing the rest of a patch. They install by default like every
     * other component; the summary names them and offers one tap to leave
     * them out, which is the choice that keeps the stock intro, menu and
     * loading screens.
     */
    val STOCK_PRESENTATION: Set<PatchContentCategory> = setOf(
        PatchContentCategory.INTRO,
        PatchContentCategory.MENU,
        PatchContentCategory.LOADING,
    )

    fun items(plan: PatchPlan): List<PatchContentItem> = plan.cpks.map { cpk ->
        PatchContentItem(
            name = cpk.innerName,
            size = cpk.size,
            category = categorize(cpk.innerName),
            listed = cpk.listed,
            priority = cpk.priority,
        )
    }

    /** Components grouped by category, categories in menu order. */
    fun grouped(plan: PatchPlan): List<Pair<PatchContentCategory, List<PatchContentItem>>> {
        val byCategory = items(plan).groupBy { it.category }
        return PatchContentCategory.values()
            .mapNotNull { category -> byCategory[category]?.let { category to it } }
    }

    fun categorize(fileName: String): PatchContentCategory {
        val name = fold(fileName.removeSuffix(".cpk").removeSuffix(".CPK"))
        // The language packs are the one dt-code family this port knows
        // first-hand: dt20_<lang> is the game text, dt17 the system text.
        if (name.startsWith("dt20") || name.startsWith("dt17")) {
            return PatchContentCategory.LANGUAGE
        }
        return when {
            name.hasAny(
                "scoreboard", "placar", "hud", "replay", "broadcast", "tvlogo",
                "watermark", "namebar", "matchbar",
            ) -> PatchContentCategory.HUD
            name.hasAny(
                "stadium", "estadio", "stadion", "stade", "arena", "pitchside",
            ) -> PatchContentCategory.STADIUM
            name.hasAny(
                "kit", "uniform", "uniforme", "jersey", "shirt", "camisa",
                "seragam", "gkkit", "referee",
            ) -> PatchContentCategory.KIT
            name.hasAny(
                "face", "rosto", "wajah", "hair", "cabelo", "tattoo", "skin",
                "head", "body",
            ) -> PatchContentCategory.FACE
            name.hasAny(
                "boot", "chuteira", "sepatu", "ball", "bola", "glove", "luva",
                "sarung",
            ) -> PatchContentCategory.BALL_BOOTS
            name.hasAny(
                "turf", "gramado", "rumput", "pitch", "grass", "adboard",
                "placa", "banner", "led",
            ) -> PatchContentCategory.TURF_ADBOARD
            name.hasAny(
                "logo", "emblem", "badge", "escudo", "crest", "flag", "bandeira",
            ) -> PatchContentCategory.LOGO
            name.hasAny(
                "music", "musica", "musik", "sound", "audio", "commentary",
                "narracao", "komentar", "chant", "song", "anthem", "hino",
            ) -> PatchContentCategory.MUSIC
            name.hasAny(
                "database", "basededados", "db", "edit", "transfer", "squad",
                "roster", "elenco", "formation",
            ) -> PatchContentCategory.DATABASE
            name.hasAny(
                "club", "clube", "klub", "team", "time", "tim", "player",
                "jogador", "pemain", "league", "liga", "competition",
            ) -> PatchContentCategory.CLUB_PLAYER
            // Intro, menu and loading are their own categories: a patch
            // restyling them is the change players most often want to
            // refuse while keeping the rest of the pack, so the summary
            // can offer "keep the stock intro/menu/loading" in one tap.
            name.hasAny(
                "intro", "opening", "movie", "video", "cutscene", "splash",
                "bootlogo", "startscreen",
            ) -> PatchContentCategory.INTRO
            name.hasAny(
                "loading", "loadscreen", "loadingscreen", "nowloading",
                "carregando", "memuat",
            ) -> PatchContentCategory.LOADING
            name.hasAny(
                "menu", "mainmenu", "title", "tela", "screen", "background",
                "wallpaper", "theme", "tema", "front", "ui", "interface",
            ) -> PatchContentCategory.MENU
            name.hasAny(
                "language", "idioma", "bahasa", "text", "texto", "string",
                "eng", "por", "spa", "fra", "deu", "ita", "nld", "rus", "tur",
            ) -> PatchContentCategory.LANGUAGE
            else -> PatchContentCategory.OTHER
        }
    }

    /** Lowercase, accents stripped, separators collapsed to one space. */
    private fun fold(raw: String): String {
        val plain = Normalizer.normalize(raw, Normalizer.Form.NFD)
            .replace(Regex("\\p{Mn}+"), "")
            .lowercase(Locale.US)
        return plain.replace(Regex("[^a-z0-9]+"), " ").trim()
    }

    /**
     * A keyword matches a whole word or the start of one (`kit` matches
     * `kits`, `kit2026`), never the middle of an unrelated word, so `db`
     * cannot fire inside a random pack name.
     */
    private fun String.hasAny(vararg keywords: String): Boolean {
        val words = split(' ')
        return keywords.any { keyword ->
            words.any { it == keyword || it.startsWith(keyword) }
        }
    }
}
