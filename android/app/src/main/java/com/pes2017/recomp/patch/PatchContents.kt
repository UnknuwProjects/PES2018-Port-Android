package com.pes2017.recomp.patch

import java.text.Normalizer
import java.util.Locale

/**
 * What a patch component appears to be.
 *
 * The strong evidence is the CPK's own table of contents: the inner paths
 * (`.../uniform/team/...`, `common/menu/...`) say what the pack replaces,
 * whatever the CPK file itself is called. The scanner samples that table
 * from the head bytes it already reads (see [CpkToc]) and
 * [PatchContents.classifyPaths] weighs it. A descriptive CPK name
 * (`stadium_...`, `kit_...`) is the fallback hint when the table cannot
 * be sampled. A component neither source can name lands in [OTHER] and is
 * shown by its file name rather than guessed at, and one whose contents
 * genuinely span categories is [MIXED] with its composition shown. The
 * edit save is known for certain: it carries the clubs and players.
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
    /** Contents span several categories; the composition is shown. */
    MIXED,
    OTHER,
}

/**
 * What a CPK's inner files say it is: the shares of its bytes per
 * category, largest first. [category] is the single label for the menu —
 * the dominant category when one clearly wins, [PatchContentCategory.MIXED]
 * when the pack genuinely spans several, [PatchContentCategory.OTHER]
 * when nothing inside could be named.
 */
data class PatchContentVerdict(
    val shares: List<Pair<PatchContentCategory, Int>>,
    /**
     * The heaviest inner-path prefixes nothing could name, with their
     * share of the component. Shown under an unknown component and
     * logged, so the next pack that lands in OTHER says what it holds
     * instead of leaving the player (and us) guessing.
     */
    val unknownPrefixes: List<Pair<String, Int>> = emptyList(),
) {
    val category: PatchContentCategory
        get() {
            val top = shares.firstOrNull() ?: return PatchContentCategory.OTHER
            val known = shares
                .filter { it.first != PatchContentCategory.OTHER }
                .sumOf { it.second }
            return when {
                top.first != PatchContentCategory.OTHER &&
                    top.second >= DOMINANT_PERCENT -> top.first
                // Half the bytes named is a mixed pack with its
                // composition shown, even when the unnamed half is the
                // single largest share.
                known >= 50 -> PatchContentCategory.MIXED
                else -> PatchContentCategory.OTHER
            }
        }

    /** Share of intro/menu/loading, for the keep-stock choice. */
    val presentationPercent: Int
        get() = shares
            .filter { it.first in PatchContents.STOCK_PRESENTATION }
            .sumOf { it.second }

    /** Compact record form: `MENU:70,INTRO:30`. */
    fun encode(): String = shares.joinToString(",") { "${it.first.name}:${it.second}" }

    companion object {
        /** One category at or above this share names the whole component. */
        const val DOMINANT_PERCENT = 60

        fun decode(raw: String?): PatchContentVerdict? {
            if (raw.isNullOrBlank()) return null
            val shares = raw.split(',').mapNotNull { part ->
                val name = part.substringBefore(':')
                val percent = part.substringAfter(':', "").toIntOrNull()
                    ?: return@mapNotNull null
                val category = PatchContentCategory.values()
                    .firstOrNull { it.name == name } ?: return@mapNotNull null
                if (percent in 1..100) category to percent else null
            }
            return if (shares.isEmpty()) null else PatchContentVerdict(shares)
        }
    }
}

/** One selectable CPK of a patch, with what its contents say it is. */
data class PatchContentItem(
    val name: String,
    val size: Long,
    val category: PatchContentCategory,
    val listed: Boolean,
    val priority: Int?,
    /** Inner-file composition, when the CPK's table could be sampled. */
    val verdict: PatchContentVerdict? = null,
    /** Why the table could not be sampled, when it could not. */
    val diagnostic: PatchContentDiagnostic? = null,
)

/**
 * Why a component's contents could not be named from its table.
 * Structured so the menu shows it in the player's language; [logText]
 * is the English line the warnings and event log carry.
 */
data class PatchContentDiagnostic(
    val kind: Kind,
    val arg: Long = 0,
    val detail: String? = null,
) {
    enum class Kind {
        /** TOC written after the content, near the end of the file. */
        TOC_AT_END,
        /** TOC itself larger than the sample bound. */
        TOC_TOO_BIG,
        TOC_UNREADABLE,
        NO_HEADER,
        PACKAGE_ENDED,
        COMPONENT_FAR,
        PACKAGE_TABLE,
        NOT_SAMPLED,
    }

    fun logText(): String = when (kind) {
        Kind.TOC_AT_END ->
            "contents list (${arg} KB) sits at the end of the file; " +
                "its category is read once installed"
        Kind.TOC_TOO_BIG ->
            "contents list is ${arg} KB, past the sample bound"
        Kind.TOC_UNREADABLE -> "contents list unreadable"
        Kind.NO_HEADER -> "no readable CPK header in the sampled bytes"
        Kind.PACKAGE_ENDED -> "package ended before the contents list"
        Kind.COMPONENT_FAR ->
            "component starts ${arg} MB into its package, past the sample bound"
        Kind.PACKAGE_TABLE -> "package table unreadable: $detail"
        Kind.NOT_SAMPLED -> "contents not sampled"
    }
}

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

    /**
     * Whether the keep-stock choice turns this component off: a plain
     * intro/menu/loading component, or a mixed one that is mostly
     * presentation. A mixed pack with a little menu art in it stays on —
     * refusing it would lose the rest, and its composition is shown so
     * the player can still turn it off by hand.
     */
    fun keepStockOff(
        category: PatchContentCategory,
        verdict: PatchContentVerdict?,
    ): Boolean =
        category in STOCK_PRESENTATION ||
            (verdict?.presentationPercent ?: 0) >= 50

    /**
     * Categories that do not stand alone. A pack's menu and music are
     * bound to its core components: the database component carries the
     * configuration and playlist that point at them (and sits last in
     * the list, over the rest), and a component nothing could name may
     * hold more of the same. Switching menu or music off while the core
     * stays on changed nothing on the device — the patch menu and
     * songs kept playing — so the category switch moves the core with
     * it, both ways. The per-file switches stay manual for anyone who
     * wants the pieces apart anyway.
     */
    val BOUND_TO_CORE: Set<PatchContentCategory> = setOf(
        PatchContentCategory.MENU,
        PatchContentCategory.MUSIC,
    )

    /** A core component: the database, or one nothing could name. */
    fun isCore(category: PatchContentCategory): Boolean =
        category == PatchContentCategory.DATABASE ||
            category == PatchContentCategory.OTHER

    /**
     * Whether toggling [category] also toggles a component of
     * [itemCategory]: its own components always, plus the core when the
     * category is bound to it.
     */
    fun togglesWith(
        category: PatchContentCategory,
        itemCategory: PatchContentCategory,
    ): Boolean =
        itemCategory == category ||
            (category in BOUND_TO_CORE && isCore(itemCategory))

    fun items(plan: PatchPlan): List<PatchContentItem> = plan.cpks.map { cpk ->
        // The inner files outrank the file name: a numbered CPK full of
        // menu textures is a menu component, whatever it is called. The
        // name only speaks when the table could not be sampled, or when
        // nothing inside could be named but the name can.
        val verdict = cpk.verdict
        val byName = categorize(cpk.innerName)
        val category = when {
            verdict == null -> byName
            verdict.category == PatchContentCategory.OTHER &&
                byName != PatchContentCategory.OTHER -> byName
            else -> verdict.category
        }
        PatchContentItem(
            name = cpk.innerName,
            size = cpk.size,
            category = category,
            listed = cpk.listed,
            priority = cpk.priority,
            verdict = verdict,
            diagnostic = cpk.diagnostic,
        )
    }

    /**
     * Weighs a CPK's inner files into a verdict. Bytes decide, so a pack
     * of stadium models with one stray menu texture is a stadium pack;
     * files whose path names nothing count as [PatchContentCategory.OTHER]
     * and drag the verdict towards mixed/unknown honestly instead of
     * being silently dropped.
     */
    fun classifyPaths(files: List<CpkInnerFile>): PatchContentVerdict? {
        if (files.isEmpty()) return null
        val weights = HashMap<PatchContentCategory, Long>()
        val unknown = HashMap<String, Long>()
        var total = 0L
        for (file in files) {
            // A zero-size entry still votes, lightly, by count.
            val weight = maxOf(file.size, 1L)
            val category = categorizePath(file.path)
            weights[category] = (weights[category] ?: 0L) + weight
            if (category == PatchContentCategory.OTHER) {
                val prefix = file.path.lowercase(Locale.US)
                    .replace('\\', '/').trim('/')
                    .split('/').take(3).joinToString("/")
                if (prefix.isNotEmpty()) {
                    unknown[prefix] = (unknown[prefix] ?: 0L) + weight
                }
            }
            total += weight
        }
        if (total <= 0) return null
        val shares = weights.entries
            .map { it.key to ((it.value * 100 + total / 2) / total).toInt() }
            .filter { it.second > 0 }
            .sortedByDescending { it.second }
        if (shares.isEmpty()) return null
        val prefixes = unknown.entries
            .map { it.key to ((it.value * 100 + total / 2) / total).toInt() }
            .filter { it.second > 0 }
            .sortedByDescending { it.second }
            .take(3)
        return PatchContentVerdict(shares, prefixes)
    }

    /**
     * One inner path, judged by the game's own layout: the stock dt packs
     * show where each kind of content lives (`common/menu/...` is the
     * front end, `.../uniform/team/...` the kits, `common/bg/...` the
     * stadiums), and patch packs replace those same paths.
     */
    fun categorizePath(path: String): PatchContentCategory {
        val p = path.lowercase(Locale.US).replace('\\', '/')
        val name = p.substringAfterLast('/')
        return when {
            // Text first: dt17/dt20 inner files are all strings.
            "/string/" in p || name.endsWith(".str") ->
                PatchContentCategory.LANGUAGE
            // Loading before menu: the loading background lives under
            // menu/system, and it is the screen players refuse by name.
            "loading" in p -> PatchContentCategory.LOADING
            // Intro before menu: title/press-start art lives under
            // menu/general, the intro flow under script/flow.
            "/script/flow/intro" in p || "titlepressstart" in p ||
                "titlecorporate" in p || "/intro/" in p || name.startsWith("intro") ->
                PatchContentCategory.INTRO
            p.startsWith("movie/") || "/movie/" in p ->
                PatchContentCategory.INTRO
            // Competition wipes are the transition screens between menus.
            "/menu/fade/" in p -> PatchContentCategory.LOADING
            // Entrance and cutscene presentation (dt12's fixdemo tree;
            // its anime/mob subtrees are animation, not presentation).
            "/demo/fixdemo" in p || "/demo/prop/" in p ->
                PatchContentCategory.INTRO
            // Menu flow scripts; the intro flow was claimed above.
            "/script/flow/" in p || "/script/title" in p ->
                PatchContentCategory.MENU
            "game2d" in p || "cmnpartshud" in p || "scoreboard" in p ||
                "placar" in p || "/hud" in p ->
                PatchContentCategory.HUD
            "/sound/" in p || p.startsWith("sound/") ||
                name.endsWith(".acb") || name.endsWith(".awb") ||
                name.endsWith(".hca") ->
                PatchContentCategory.MUSIC
            "/menu/" in p || p.startsWith("menu/") ->
                PatchContentCategory.MENU
            // Bare emblem sizes at the pack root (`64.png`, `32.png`):
            // team-logo packs ship exactly those two sizes per club.
            name.matches(EMBLEM_PNG) -> PatchContentCategory.LOGO
            "/uniform/badge" in p || "/badge/" in p || "/emblem" in p ||
                "/symbol/flag" in p || "/symbol/emblem" in p ->
                PatchContentCategory.LOGO
            // dt15's render/symbol tree: emblems, flags, player icons.
            "/render/symbol/player" in p ->
                PatchContentCategory.CLUB_PLAYER
            "/render/symbol/" in p -> PatchContentCategory.LOGO
            "/thumbnail/edit_st" in p || "/thumbnail/stadium" in p ->
                PatchContentCategory.STADIUM
            "/thumbnail/spike" in p || "/thumbnail/boots" in p ->
                PatchContentCategory.BALL_BOOTS
            "/thumbnail/player" in p || "/thumbnail/face" in p ->
                PatchContentCategory.FACE
            "/thumbnail/team" in p || "/thumbnail/club" in p ->
                PatchContentCategory.LOGO
            "/uniform/" in p || "shirt" in name || "pants" in name ||
                "/thumbnail/edit_shirts" in p ->
                PatchContentCategory.KIT
            "/face/" in p || "/appearance/" in p || "/hair/" in p ->
                PatchContentCategory.FACE
            "/boots/" in p || "/glove" in p || "/model/ball/" in p ||
                "/thumbnail/ball" in p ->
                PatchContentCategory.BALL_BOOTS
            "/bg/model/bg/ad" in p || "/bg/model/bg/bill" in p ||
                "adboard" in p ->
                PatchContentCategory.TURF_ADBOARD
            "/bg/" in p || p.startsWith("bg/") || "/stadium" in p ||
                "estadio" in p ->
                PatchContentCategory.STADIUM
            "/pesdb/" in p || "/etc/" in p ->
                PatchContentCategory.DATABASE
            "/model/menu/" in p -> PatchContentCategory.MENU
            "/character/parts/" in p || "/symbol/coach" in p ||
                "/character" in p ->
                PatchContentCategory.FACE
            else -> PatchContentCategory.OTHER
        }
    }

    /** Components grouped by category, categories in menu order. */
    fun grouped(plan: PatchPlan): List<Pair<PatchContentCategory, List<PatchContentItem>>> {
        val byCategory = items(plan).groupBy { it.category }
        return PatchContentCategory.values()
            .mapNotNull { category -> byCategory[category]?.let { category to it } }
    }

    fun categorize(fileName: String): PatchContentCategory {
        val name = fold(fileName.removeSuffix(".cpk").removeSuffix(".CPK"))
        // The stock dt packs were read first-hand from the disc: each
        // code's own table says what it holds (dt11 menu, dt30 stadium,
        // dt34/35 kits, dt40/42 music...), and a patch CPK named for
        // the pack it replaces inherits that meaning. Codes whose
        // contents span categories (dt12 demo/anime, dt15 render) or
        // were never read are left unnamed rather than guessed.
        DT_CATEGORIES[name.substringBefore(' ')]?.let { return it }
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

    private val EMBLEM_PNG = Regex("""(16|32|48|64|96|128|256)\.png""")

    /** Stock dt pack codes whose contents were read from the disc. */
    private val DT_CATEGORIES = mapOf(
        "dt00" to PatchContentCategory.INTRO,
        "dt10" to PatchContentCategory.DATABASE,
        "dt11" to PatchContentCategory.MENU,
        "dt17" to PatchContentCategory.LANGUAGE,
        "dt20" to PatchContentCategory.LANGUAGE,
        "dt30" to PatchContentCategory.STADIUM,
        "dt32" to PatchContentCategory.FACE,
        "dt33" to PatchContentCategory.BALL_BOOTS,
        "dt34" to PatchContentCategory.KIT,
        "dt35" to PatchContentCategory.KIT,
        "dt36" to PatchContentCategory.FACE,
        "dt40" to PatchContentCategory.MUSIC,
        "dt42" to PatchContentCategory.MUSIC,
    )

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
