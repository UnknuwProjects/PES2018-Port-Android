package com.pes2017.recomp.patch

import java.util.Locale

/** A starting point for the player's own patch: where files belong. */
data class CustomPatchTemplate(
    val id: String,
    val folder: String,
    val examples: List<String>,
    val note: String,
)

/**
 * Category templates with real inner paths from the disc's own packs,
 * so a player building a ball/kit/face/stadium/HUD/menu/music pack
 * copies the folder shape instead of guessing it. The preview groups
 * selected files by these categories before anything is built.
 */
object CustomPatchTemplates {

    val all = listOf(
        CustomPatchTemplate(
            "ball",
            "common/render/model/ball/ball000/",
            listOf(
                "common/render/model/ball/ball000/ball000_c.dds",
                "common/render/model/ball/ball000/ball000_n.dds",
                "common/render/model/ball/ball000/ball.model",
                "common/render/model/ball/ball000/ball.mtl",
                "common/etc/pesdb/Ball.bin",
            ),
            "ball000 is the first ball; ball001, ball002 and so on are the rest",
        ),
        CustomPatchTemplate(
            "kit",
            "common/character0/model/character/uniform/team/",
            listOf(
                "common/character0/model/character/uniform/team/UniColor.bin",
                "common/character0/model/character/uniform/team/101/101_DEF_1st.bin",
            ),
            "the number folder is the team id; DDS kit textures keep their pack paths",
        ),
        CustomPatchTemplate(
            "face",
            "common/character1/model/character/face/",
            listOf(
                "common/character1/model/character/face/common/eye_color.dds",
                "common/character1/model/character/face/face_config.xml",
            ),
            "player faces keep their own id folders under face/",
        ),
        CustomPatchTemplate(
            "stadium",
            "common/bg/model/bg/",
            listOf(
                "common/bg/model/bg/ad/texture/ad_002.dds",
                "common/bg/model/bg/ad/ad_condition.xml",
            ),
            "adboards live under bg/ad/texture; stadium models keep their bg folders",
        ),
        CustomPatchTemplate(
            "hud",
            "common/render/model/game2d/",
            listOf(
                "common/menu/general/game2d.bin",
                "common/menu/general/game2dLayout.bin",
            ),
            "scorebug and match HUD pieces keep their game2d paths",
        ),
        CustomPatchTemplate(
            "menu",
            "common/menu/",
            listOf(
                "common/menu/general/titlePressStart.bin",
                "common/menu/system/cmnTexture.bin",
                "common/menu/font/pes_fnt.bin",
            ),
            "title, loading and menu art keep their menu folders",
        ),
        CustomPatchTemplate(
            "music",
            "common/sound/",
            listOf(
                "common/sound/menu/bgm.awb",
                "common/sound/menu/bgm.acb",
            ),
            "music and sound banks keep their sound folders",
        ),
        CustomPatchTemplate(
            "boots",
            "common/character0/model/character/boots/",
            listOf(
                "common/character0/model/character/boots/BootsList.bin",
                "common/character0/model/character/boots/k0051/k0051_c.dds",
            ),
            "each boot model keeps its k-number folder",
        ),
    )

    /** Category id for one inner path, for the preview grouping. */
    fun categoryOf(path: String): String {
        val p = path.lowercase(Locale.US)
        return when {
            "/ball/" in p || p.endsWith("/ball.bin") -> "ball"
            "/uniform/" in p -> "kit"
            "/face/" in p -> "face"
            "/boots/" in p -> "boots"
            p.startsWith("common/bg/") -> "stadium"
            "game2d" in p -> "hud"
            p.startsWith("common/menu/") -> "menu"
            p.startsWith("common/sound/") -> "music"
            else -> "other"
        }
    }

    /** Preview lines: category, file count and bytes, largest first. */
    fun preview(entries: List<CpkWriteEntry>): List<Triple<String, Int, Long>> =
        entries.groupBy { categoryOf(it.path) }
            .map { (category, files) ->
                Triple(category, files.size, files.sumOf { it.size })
            }
            .sortedByDescending { it.third }
}
