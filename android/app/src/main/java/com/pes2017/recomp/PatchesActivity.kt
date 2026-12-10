package com.pes2017.recomp

import android.content.Intent
import android.os.Bundle
import android.view.View
import android.widget.Button
import android.widget.LinearLayout
import android.widget.TextView
import androidx.appcompat.widget.SwitchCompat
import android.widget.Toast
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AlertDialog
import androidx.documentfile.provider.DocumentFile
import com.pes2017.recomp.patch.CpkWriteEntry
import com.pes2017.recomp.patch.CpkWriter
import com.pes2017.recomp.patch.CpkThumbnail
import com.pes2017.recomp.patch.CpkThumbnails
import com.pes2017.recomp.patch.CustomPatchTemplates
import com.pes2017.recomp.patch.InstalledContentItem
import com.pes2017.recomp.patch.PatchContentCategory
import com.pes2017.recomp.patch.PatchContentVerdict
import com.pes2017.recomp.patch.PatchContents
import com.pes2017.recomp.patch.PatchFormat
import com.pes2017.recomp.patch.PatchesDashboard
import java.io.File
import java.util.Locale
import kotlin.concurrent.thread

/**
 * PATCHES: the data pack, the edit save and the previous versions, on one
 * page. The approved layout has no tabs; the details header says what is
 * installed before the three sections do.
 *
 * The actions are wired to the real cleanup and restore operations. Their result
 * is re-read from the game folder, never held only in memory. No destructive
 * action is offered without its consequence spelled out.
 */
class PatchesActivity : LocalizedActivity() {

    private lateinit var prefs: Prefs
    private lateinit var headerStatus: TextView
    private lateinit var headerGame: TextView
    private lateinit var headerSystem: TextView
    private lateinit var selectFolder: Button

    private lateinit var patchBadge: TextView
    private lateinit var patchName: TextView
    private lateinit var patchMeta: TextView
    private lateinit var patchStats: TextView
    private lateinit var patchNone: TextView
    private lateinit var patchIncomplete: TextView
    private lateinit var patchReplace: Button
    private lateinit var patchRestore: Button
    private lateinit var patchRemove: Button
    private lateinit var contentsHeading: TextView
    private lateinit var contentsHint: TextView
    private lateinit var contentsUnreadable: TextView
    private lateinit var contentsKeepStock: Button
    private lateinit var contentsGroup: LinearLayout
    private lateinit var contentsActions: View
    private lateinit var contentsApply: Button

    /** One switch per installed CPK, keyed by file name. */
    private val contentSwitches = LinkedHashMap<String, SwitchCompat>()
    private val contentCategories = HashMap<String, PatchContentCategory>()
    private val contentVerdicts = HashMap<String, PatchContentVerdict?>()
    private val contentCategorySwitches =
        HashMap<PatchContentCategory, SwitchCompat>()
    private var syncingContents = false

    /**
     * The contents signature last drawn. A refresh that reads the same
     * folder must not rebuild the switches and throw away toggles the
     * player has not applied yet.
     */
    private var contentsSignature: String? = null

    private lateinit var editBadge: TextView
    private lateinit var editName: TextView
    private lateinit var editMeta: TextView
    private lateinit var editStats: TextView
    private lateinit var editNone: TextView
    private lateinit var editIncomplete: TextView
    private lateinit var editReplace: Button
    private lateinit var editRestore: Button
    private lateinit var editRemove: Button

    private lateinit var restorePatchGroup: View
    private lateinit var restorePatchName: TextView
    private lateinit var restorePatchMeta: TextView
    private lateinit var restoreEditGroup: View
    private lateinit var restoreEditName: TextView
    private lateinit var restoreEditMeta: TextView
    private lateinit var restoreNone: View

    private var operationRunning = false

    /** The last reading drawn; the action dialogs reuse it instead of re-reading the folder. */
    private var lastState: PatchesRepository.State? = null

    /**
     * The game folder is chosen by GameFolderActivity, the same activity the
     * launcher starts; on the way back the page is read again from the folder.
     */
    private val folderPicker = registerForActivityResult(
        ActivityResultContracts.StartActivityForResult(),
    ) {
        // A different folder is a different answer: drop the old snapshot first.
        PatchesDashboard.invalidate()
        refresh()
    }

    /** Folder of loose DDS/BIN files for the player's own patch. */
    private val customPicker = registerForActivityResult(
        ActivityResultContracts.OpenDocumentTree(),
    ) { uri ->
        if (uri == null) return@registerForActivityResult
        if (SaveBackup.gameRunning(this)) {
            message(getString(R.string.patches_game_running))
            return@registerForActivityResult
        }
        thread(name = "custom-patch-scan", isDaemon = true) {
            val entries = try {
                val root = DocumentFile.fromTreeUri(this, uri)
                    ?: throw IllegalStateException("folder cannot be read")
                val found = ArrayList<CpkWriteEntry>()
                fun walk(dir: DocumentFile, prefix: String) {
                    for (child in dir.listFiles()) {
                        val name = child.name ?: continue
                        val path = if (prefix.isEmpty()) name else "$prefix/$name"
                        when {
                            child.isDirectory -> walk(child, path)
                            child.isFile -> found.add(
                                CpkWriteEntry(path, child.length()) {
                                    contentResolver.openInputStream(child.uri)
                                        ?: throw IllegalStateException(
                                            "cannot open $path",
                                        )
                                },
                            )
                        }
                    }
                }
                walk(root, "")
                // A folder picked at common/ itself still works.
                val rooted = if (
                    found.isNotEmpty() &&
                    found.none { it.path.startsWith("common/", true) }
                ) {
                    found.map { it.copy(path = "common/" + it.path) }
                } else {
                    found
                }
                CpkWriter.validate(rooted)
            } catch (t: Throwable) {
                runOnUiThread {
                    if (!isFinishing && !isDestroyed) {
                        message(t.message ?: t.toString())
                    }
                }
                return@thread
            }
            runOnUiThread {
                if (isFinishing || isDestroyed) return@runOnUiThread
                val previewThumbs = entries
                    .filter {
                        it.size <= CpkThumbnails.MAX_IMAGE_BYTES &&
                            (it.path.endsWith(".dds", true) ||
                                it.path.endsWith(".png", true) ||
                                it.path.endsWith(".jpg", true))
                    }
                    .take(CpkThumbnails.MAX_THUMBNAILS)
                    .mapNotNull { entry ->
                        runCatching {
                            CpkThumbnail(
                                entry.path,
                                entry.open().use { it.readBytes() },
                            )
                        }.getOrNull()
                    }
                AlertDialog.Builder(this)
                    .setTitle(R.string.patches_custom_title)
                    .apply {
                        PatchThumbnailBitmaps.strip(
                            this@PatchesActivity, previewThumbs,
                        )?.let { setView(it) }
                    }
                    .setMessage(
                        getString(
                            R.string.patches_custom_body,
                            entries.size,
                            PatchFormat.formatBytes(entries.sumOf { it.size }),
                        ) + "\n\n" + CustomPatchTemplates.preview(entries)
                            .joinToString("\n") { (category, count, bytes) ->
                                "$category · $count · " +
                                    PatchFormat.formatBytes(bytes)
                            } + "\n\n" +
                            entries.take(8).joinToString("\n") { it.path } +
                            if (entries.size > 8) "\n…" else "",
                    )
                    .setNegativeButton(R.string.cancel, null)
                    .setPositiveButton(R.string.patches_custom_build) { _, _ ->
                        runOperation(
                            message = getString(R.string.patches_working),
                            action = {
                                PatchesRepository.buildCustomPatch(entries, this)
                            },
                            onSuccess = {
                                contentsSignature = null
                                refresh()
                                Toast.makeText(
                                    this,
                                    R.string.patches_custom_done,
                                    Toast.LENGTH_SHORT,
                                ).show()
                            },
                        )
                    }
                    .show()
            }
        }
    }

    /** A custom patch zip/CPK exported by this screen. */
    private val customImportPicker = registerForActivityResult(
        ActivityResultContracts.OpenDocument(),
    ) { uri ->
        if (uri == null) return@registerForActivityResult
        if (SaveBackup.gameRunning(this)) {
            message(getString(R.string.patches_game_running))
            return@registerForActivityResult
        }
        thread(name = "custom-patch-import", isDaemon = true) {
            val staged = try {
                val name = DocumentFile.fromSingleUri(this, uri)?.name
                    ?: "custom-patch.zip"
                val out = File(cacheDir, "custom-patch-import/$name")
                out.parentFile?.mkdirs()
                contentResolver.openInputStream(uri)?.use { input ->
                    out.outputStream().use { input.copyTo(it) }
                } ?: throw IllegalStateException("cannot open the picked file")
                out
            } catch (t: Throwable) {
                runOnUiThread {
                    if (!isFinishing && !isDestroyed) {
                        message(t.message ?: t.toString())
                    }
                }
                return@thread
            }
            runOnUiThread {
                if (isFinishing || isDestroyed) return@runOnUiThread
                runOperation(
                    message = getString(R.string.patches_working),
                    action = { PatchesRepository.importCustomPatch(staged, this) },
                    onSuccess = {
                        contentsSignature = null
                        refresh()
                        Toast.makeText(
                            this, R.string.patches_custom_done, Toast.LENGTH_SHORT,
                        ).show()
                    },
                )
            }
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_patches)
        applySystemBars()
        findViewById<View>(R.id.back_button).setOnClickListener { onBackPressedDispatcher.onBackPressed() }
        prefs = Prefs(this)
        title = getString(R.string.patches_title)

        headerStatus = findViewById(R.id.patches_header_status)
        headerGame = findViewById(R.id.patches_header_game)
        headerSystem = findViewById(R.id.patches_header_system)
        selectFolder = findViewById(R.id.patches_select_folder)
        selectFolder.setOnClickListener {
            folderPicker.launch(Intent(this, GameFolderActivity::class.java))
        }

        patchBadge = findViewById(R.id.patch_badge)
        patchName = findViewById(R.id.patch_name)
        patchMeta = findViewById(R.id.patch_meta)
        patchStats = findViewById(R.id.patch_stats)
        patchNone = findViewById(R.id.patch_none)
        patchIncomplete = findViewById(R.id.patch_incomplete)
        patchReplace = findViewById(R.id.patch_replace)
        patchRestore = findViewById(R.id.patch_restore)
        patchRemove = findViewById(R.id.patch_remove)
        contentsHeading = findViewById(R.id.patch_contents_heading)
        contentsHint = findViewById(R.id.patch_contents_hint)
        contentsUnreadable = findViewById(R.id.patch_contents_unreadable)
        contentsKeepStock = findViewById(R.id.patch_contents_keep_stock)
        contentsGroup = findViewById(R.id.patch_contents_group)
        contentsActions = findViewById(R.id.patch_contents_actions)
        contentsApply = findViewById(R.id.patch_contents_apply)
        contentsKeepStock.setOnClickListener {
            setContentsChecked { name ->
                PatchContents.keepStockOff(
                    contentCategories[name] ?: PatchContentCategory.OTHER,
                    contentVerdicts[name],
                )
            }
        }
        findViewById<Button>(R.id.patch_contents_all_on).setOnClickListener {
            setContentsChecked { false }
        }
        contentsApply.setOnClickListener { applyContents() }
        findViewById<Button>(R.id.patch_custom_build).setOnClickListener {
            if (SaveBackup.gameRunning(this)) {
                message(getString(R.string.patches_game_running))
            } else {
                customPicker.launch(null)
            }
        }


        findViewById<Button>(R.id.patch_custom_templates).setOnClickListener {
            val text = CustomPatchTemplates.all.joinToString("\n\n") { template ->
                template.id.uppercase() + "\n" + template.folder + "\n" +
                    template.examples.joinToString("\n") + "\n" + template.note
            }
            AlertDialog.Builder(this)
                .setTitle(R.string.patches_custom_templates)
                .setMessage(text)
                .setPositiveButton(R.string.close, null)
                .show()
        }
        findViewById<Button>(R.id.patch_custom_import).setOnClickListener {
            if (SaveBackup.gameRunning(this)) {
                message(getString(R.string.patches_game_running))
            } else {
                customImportPicker.launch(arrayOf("*/*"))
            }
        }
        findViewById<Button>(R.id.patch_custom_export).setOnClickListener {
            thread(name = "custom-patch-export", isDaemon = true) {
                val (result, file) = PatchesRepository.exportCustomPatch(this)
                runOnUiThread {
                    if (isFinishing || isDestroyed) return@runOnUiThread
                    if (!handle(result) || file == null) return@runOnUiThread
                    Toast.makeText(
                        this, file.path, Toast.LENGTH_LONG,
                    ).show()
                    // Stage in cache for the share sheet; the Download
                    // copy stays where the player can find it.
                    val staged = File(cacheDir, "diagnostics-share/" + file.name)
                    runCatching {
                        staged.parentFile?.mkdirs()
                        file.copyTo(staged, overwrite = true)
                        val uri = androidx.core.content.FileProvider.getUriForFile(
                            this, packageName + ".diagnostics", staged,
                        )
                        startActivity(
                            Intent.createChooser(
                                Intent(Intent.ACTION_SEND).apply {
                                    type = "application/zip"
                                    putExtra(Intent.EXTRA_STREAM, uri)
                                    addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
                                },
                                getString(R.string.patches_custom_export),
                            ),
                        )
                    }
                }
            }
        }
        findViewById<Button>(R.id.patch_custom_undo).setOnClickListener {
            if (SaveBackup.gameRunning(this)) {
                message(getString(R.string.patches_game_running))
            } else {
                runOperation(
                    message = getString(R.string.patches_working),
                    action = { PatchesRepository.undoCustomPatch(this) },
                    onSuccess = {
                        contentsSignature = null
                        refresh()
                    },
                )
            }
        }

        editBadge = findViewById(R.id.edit_badge)
        editName = findViewById(R.id.edit_name)
        editMeta = findViewById(R.id.edit_meta)
        editStats = findViewById(R.id.edit_stats)
        editNone = findViewById(R.id.edit_none)
        editIncomplete = findViewById(R.id.edit_incomplete)
        editReplace = findViewById(R.id.edit_replace)
        editRestore = findViewById(R.id.edit_restore)
        editRemove = findViewById(R.id.edit_remove)

        restorePatchGroup = findViewById(R.id.restore_patch_group)
        restorePatchName = findViewById(R.id.restore_patch_name)
        restorePatchMeta = findViewById(R.id.restore_patch_meta)
        restoreEditGroup = findViewById(R.id.restore_edit_group)
        restoreEditName = findViewById(R.id.restore_edit_name)
        restoreEditMeta = findViewById(R.id.restore_edit_meta)
        restoreNone = findViewById(R.id.restore_none)

        patchReplace.setOnClickListener { replace(PatchesRepository.SLOT_PATCH) }
        editReplace.setOnClickListener { replace(PatchesRepository.SLOT_EDIT) }
        patchRemove.setOnClickListener { confirmRemove(PatchesRepository.SLOT_PATCH) }
        editRemove.setOnClickListener { confirmRemove(PatchesRepository.SLOT_EDIT) }
        patchRestore.setOnClickListener { confirmRestore(PatchesRepository.SLOT_PATCH) }
        editRestore.setOnClickListener { confirmRestore(PatchesRepository.SLOT_EDIT) }
        findViewById<Button>(R.id.restore_patch_action).setOnClickListener {
            confirmRestore(PatchesRepository.SLOT_PATCH)
        }
        findViewById<Button>(R.id.restore_edit_action).setOnClickListener {
            confirmRestore(PatchesRepository.SLOT_EDIT)
        }
        findViewById<Button>(R.id.restore_patch_delete).setOnClickListener {
            confirmDeleteBackup(PatchesRepository.SLOT_PATCH)
        }
        findViewById<Button>(R.id.restore_edit_delete).setOnClickListener {
            confirmDeleteBackup(PatchesRepository.SLOT_EDIT)
        }
    }

    override fun onResume() {
        super.onResume()
        refresh()
    }

    private fun refresh() {
        PatchesDashboard.cached()?.let { render(it.state) }
        PatchesDashboard.load(this) { snapshot ->
            if (!isFinishing && !isDestroyed) render(snapshot.state)
        }
    }

    /**
     * The last drawn state, or the cached one: no folder walk from a click.
     * Before the first snapshot (a cold open, tapped within the first seconds)
     * there is nothing to draw from, so the one accurate read is taken then --
     * the action dialogs must not guess whether a backup exists.
     */
    private fun currentState(): PatchesRepository.State =
        lastState ?: PatchesDashboard.cached()?.state ?: PatchesRepository.state()

    private fun render(state: PatchesRepository.State) {
        lastState = state
        val path = prefs.gameDirectory
        val hasGame = path.isNotEmpty() && File(path, "default.xex").isFile
        // The game can be the disc image itself: patches install beside
        // it, in the same folder its saves and DLC already use.
        val isImage = path.isNotEmpty() && File(path).isFile

        headerStatus.setText(
            when {
                isImage -> R.string.patches_header_iso
                !hasGame -> R.string.patches_header_no_game
                state.patch != null && state.edited != null -> R.string.patches_header_ready
                state.patch != null -> R.string.patches_header_patch_only
                state.edited != null -> R.string.patches_header_edit_only
                else -> R.string.patches_header_empty
            },
        )
        headerStatus.setTextColor(getColor(if (hasGame || isImage) R.color.pes_blue else R.color.pes_red))
        selectFolder.visibility = if (hasGame || isImage) View.GONE else View.VISIBLE
        headerGame.text = when {
            isImage -> getString(R.string.patches_header_iso_body, path)
            hasGame -> getString(R.string.patches_header_game, path)
            else -> getString(R.string.patches_header_no_game_body)
        }
        headerSystem.text = getString(
            R.string.patches_header_system,
            getString(
                if (state.systemUpdated) R.string.patches_system_updated
                else R.string.patches_system_untouched,
            ),
        )

        refreshPatch(state)
        refreshEdited(state)
        refreshBackups(state)
    }

    private fun refreshPatch(state: PatchesRepository.State) {
        val patch = state.patch
        // Nothing installed yet: the action opens the import flow, so it says so.
        patchReplace.text = getString(
            if (patch == null) R.string.patch_import_install else R.string.patches_replace,
        )
        if (patch == null) {
            pill(patchBadge, getString(R.string.patches_status_none), Tone.EMPTY)
            patchName.text = getString(R.string.patches_patch_none_name)
            patchMeta.visibility = View.GONE
            patchStats.visibility = View.GONE
            patchNone.visibility = View.VISIBLE
            patchIncomplete.visibility = View.GONE
            patchRemove.visibility = View.GONE
        } else {
            if (patch.complete) {
                pill(patchBadge, getString(R.string.patches_status_installed), Tone.OK)
                patchIncomplete.visibility = View.GONE
            } else {
                pill(patchBadge, getString(R.string.patches_status_incomplete), Tone.WARN)
                patchIncomplete.visibility = View.VISIBLE
            }
            patchName.text = patch.name
            patchMeta.visibility = View.VISIBLE
            patchMeta.text = getString(
                R.string.patches_patch_meta,
                listOf(patch.source, patch.fileName).filter { it.isNotBlank() }.joinToString(" · "),
                patch.date,
            )
            patchStats.visibility = View.VISIBLE
            patchStats.text = getString(
                R.string.patches_patch_stats,
                patch.cpk,
                PatchFormat.formatBytes(patch.bytes),
                patch.entries,
            )
            patchNone.visibility = View.GONE
            patchRemove.visibility = View.VISIBLE
        }
        patchRestore.isEnabled = state.patchBackup != null
        patchRestore.alpha = if (state.patchBackup != null) 1f else 0.45f
        refreshContents(patch)
    }

    // ---- installed contents ------------------------------------------------
    //
    // The same category/file switches as the install summary, for the patch
    // already installed. Off only rebuilds the DpFileList so the game stops
    // loading that component; the file stays, and on restores it. No new
    // screen: it lives in the PATCH card, under the patch it changes.

    private fun refreshContents(patch: PatchesRepository.PatchData?) {
        val items = patch?.contents ?: emptyList()
        val unreadable = patch != null && !patch.contentsReadable
        contentsUnreadable.visibility = if (unreadable) View.VISIBLE else View.GONE
        val show = items.isNotEmpty()
        val visibility = if (show) View.VISIBLE else View.GONE
        contentsHeading.visibility = visibility
        contentsHint.visibility = visibility
        contentsGroup.visibility = visibility
        contentsActions.visibility = visibility
        contentsKeepStock.visibility = if (
            show && items.any { PatchContents.keepStockOff(it.category, it.verdict) }
        ) {
            View.VISIBLE
        } else {
            View.GONE
        }
        if (!show) {
            contentsSignature = null
            contentSwitches.clear()
            contentCategories.clear()
            contentVerdicts.clear()
            contentCategorySwitches.clear()
            contentsGroup.removeAllViews()
            return
        }
        contentsHeading.text = getString(R.string.patch_import_contents) +
            " · " + getString(
                R.string.patches_contents_summary,
                items.count { it.enabled },
                items.size,
            )
        val signature = items.joinToString("|") {
            "${it.name}:${it.size}:${it.enabled}:${it.category}"
        }
        if (signature == contentsSignature) return
        contentsSignature = signature
        buildContents(items)
    }

    private fun buildContents(items: List<InstalledContentItem>) {
        contentsGroup.removeAllViews()
        contentSwitches.clear()
        contentCategories.clear()
        contentVerdicts.clear()
        contentCategorySwitches.clear()
        val grouped = items.groupBy { it.category }
        for (category in PatchContentCategory.values()) {
            val group = grouped[category] ?: continue
            val categorySwitch = SwitchCompat(this).apply {
                text = getString(
                    R.string.patch_import_category_toggle,
                    categoryLabel(category),
                    group.size,
                    PatchFormat.formatBytes(group.sumOf { it.size }),
                )
                isChecked = group.all { it.enabled }
                minHeight = (48 * resources.displayMetrics.density).toInt()
                setPadding((10 * resources.displayMetrics.density).toInt(), 0, 0, 0)
            }
            contentCategorySwitches[category] = categorySwitch
            contentsGroup.addView(categorySwitch)
            val itemSwitches = group.map { item ->
                val switch = SwitchCompat(this).apply {
                    text = getString(
                        R.string.patch_import_component_toggle,
                        item.name,
                        PatchFormat.formatBytes(item.size),
                    ) + composition(item.category, item.verdict)
                    isChecked = item.enabled
                    minHeight = (48 * resources.displayMetrics.density).toInt()
                    setPadding((28 * resources.displayMetrics.density).toInt(), 0, 0, 0)
                    setOnCheckedChangeListener { _, _ ->
                        if (!syncingContents) {
                            syncingContents = true
                            categorySwitch.isChecked = group.all {
                                contentSwitches[it.name]?.isChecked == true
                            }
                            syncingContents = false
                            syncContentsApply()
                        }
                    }
                }
                contentSwitches[item.name] = switch
                contentCategories[item.name] = category
                contentVerdicts[item.name] = item.verdict
                // Preview strip above the switch, loaded off-thread:
                // a few stored images seeked out of the CPK itself.
                val stripHost = LinearLayout(this).apply {
                    orientation = LinearLayout.VERTICAL
                }
                contentsGroup.addView(stripHost)
                val patchDir = PatchesRepository.installedPatchDir(this)
                if (patchDir != null) {
                    val signatureAtLoad = contentsSignature
                    thread(name = "patch-thumbnails", isDaemon = true) {
                        val thumbnails = CpkThumbnails.fromFile(
                            java.io.File(patchDir, item.name),
                        )
                        if (thumbnails.isEmpty()) return@thread
                        runOnUiThread {
                            if (isFinishing || isDestroyed) return@runOnUiThread
                            if (contentsSignature != signatureAtLoad) {
                                return@runOnUiThread
                            }
                            PatchThumbnailBitmaps.strip(this, thumbnails)?.let {
                                stripHost.addView(it)
                            }
                        }
                    }
                }
                contentsGroup.addView(switch)
                switch
            }
            categorySwitch.setOnCheckedChangeListener { _, checked ->
                if (!syncingContents) {
                    syncingContents = true
                    itemSwitches.forEach { it.isChecked = checked }
                    syncingContents = false
                    syncContentsApply()
                }
            }
        }
        syncContentsApply()
    }

    /** Turns off every component [off] accepts by name; on for the rest. */
    private fun setContentsChecked(off: (String) -> Boolean) {
        syncingContents = true
        contentSwitches.forEach { (name, switch) ->
            switch.isChecked = !off(name)
        }
        // Category switches follow their files.
        contentCategorySwitches.forEach { (category, switch) ->
            switch.isChecked = contentSwitches.entries
                .filter { contentCategories[it.key] == category }
                .all { it.value.isChecked }
        }
        syncingContents = false
        syncContentsApply()
    }

    /** APPLY only when the switches differ from what is installed. */
    private fun syncContentsApply() {
        val installed = lastState?.patch?.contents ?: return
        val changed = installed.any { item ->
            contentSwitches[item.name]?.isChecked != item.enabled
        }
        contentsApply.isEnabled = changed
        contentsApply.alpha = if (changed) 1f else 0.45f
    }

    private fun applyContents() {
        if (SaveBackup.gameRunning(this)) {
            message(getString(R.string.patches_game_running))
            return
        }
        val enabled = contentSwitches
            .filter { it.value.isChecked }
            .keys
            .toSet()
        runOperation(
            message = getString(R.string.patches_working),
            action = { PatchesRepository.setPatchContents(enabled, this) },
            onSuccess = {
                contentsSignature = null
                refresh()
                Toast.makeText(
                    this,
                    R.string.patches_contents_applied,
                    Toast.LENGTH_SHORT,
                ).show()
            },
        )
    }

    /**
     * A mixed component's composition, largest shares first, so the
     * player sees what turning it off would also lose.
     */
    private fun composition(
        category: PatchContentCategory,
        verdict: PatchContentVerdict?,
    ): String {
        if (category == PatchContentCategory.MIXED && verdict != null) {
            return verdict.shares.take(3).joinToString(
                separator = " · ",
                prefix = "\n",
            ) { (shareCategory, percent) ->
                "${categoryLabel(shareCategory)} $percent%"
            }
        }
        if (category != PatchContentCategory.OTHER ||
            verdict == null ||
            verdict.unknownPrefixes.isEmpty()
        ) {
            return ""
        }
        // An unknown component names the inner paths it holds.
        return "\n" + verdict.unknownPrefixes.joinToString(", ") {
            "${it.first} ${it.second}%"
        }
    }

    private fun categoryLabel(category: PatchContentCategory): String = getString(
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

    private fun refreshEdited(state: PatchesRepository.State) {
        val edited = state.edited
        if (edited == null) {
            pill(editBadge, getString(R.string.patches_status_none), Tone.EMPTY)
            editName.text = getString(R.string.patches_edit_none_name)
            editMeta.visibility = View.GONE
            editStats.visibility = View.GONE
            editNone.visibility = View.VISIBLE
            editIncomplete.visibility = View.GONE
            editRemove.visibility = View.GONE
        } else {
            if (edited.complete) {
                pill(editBadge, getString(R.string.patches_status_installed), Tone.OK)
                editIncomplete.visibility = View.GONE
            } else {
                pill(editBadge, getString(R.string.patches_status_incomplete), Tone.WARN)
                editIncomplete.visibility = View.VISIBLE
            }
            editName.text = edited.name
            editMeta.visibility = View.VISIBLE
            editMeta.text = getString(R.string.patches_edit_meta, edited.fileName, edited.date)
            editStats.visibility = View.VISIBLE
            editStats.text = getString(
                R.string.patches_edit_stats,
                edited.version,
                String.format(Locale.US, "%,d", edited.players),
                edited.teams,
                PatchFormat.formatBytes(edited.bytes),
            )
            editNone.visibility = View.GONE
            editRemove.visibility = View.VISIBLE
        }
        editRestore.isEnabled = state.editBackup != null
        editRestore.alpha = if (state.editBackup != null) 1f else 0.45f
    }

    private fun refreshBackups(state: PatchesRepository.State) {
        val patchBackup = state.patchBackup
        restorePatchGroup.visibility = if (patchBackup == null) View.GONE else View.VISIBLE
        if (patchBackup != null) {
            restorePatchName.text = patchBackup.name
            restorePatchMeta.text = getString(
                R.string.patches_backup_meta,
                patchBackup.date,
                PatchFormat.formatBytes(patchBackup.bytes),
            )
        }

        val editBackup = state.editBackup
        restoreEditGroup.visibility = if (editBackup == null) View.GONE else View.VISIBLE
        if (editBackup != null) {
            restoreEditName.text = editBackup.name
            restoreEditMeta.text = getString(
                R.string.patches_backup_meta,
                editBackup.date,
                PatchFormat.formatBytes(editBackup.bytes),
            )
        }

        restoreNone.visibility = if (patchBackup == null && editBackup == null) View.VISIBLE else View.GONE
    }

    // ---- replacing ---------------------------------------------------------

    /**
     * At replace time the old data has three possible fates. They are named
     * here rather than assumed: keeping it as the one backup, freeing the
     * backup already there before keeping it, or giving up the undo.
     */
    private fun replace(slot: String) {
        if (SaveBackup.gameRunning(this)) {
            message(getString(R.string.patches_game_running))
            return
        }
        val state = currentState()
        val currentName = if (slot == PatchesRepository.SLOT_PATCH) state.patch?.name else state.edited?.name
        if (currentName == null) {
            startImport(slot, PatchesRepository.BackupPolicy.NONE)
            return
        }
        val title = if (slot == PatchesRepository.SLOT_PATCH) {
            R.string.patches_replace_patch_title
        } else {
            R.string.patches_replace_edit_title
        }
        val names = arrayOf(
            getString(R.string.patches_keep_backup),
            getString(R.string.patches_free_old),
            getString(R.string.patches_no_backup_option),
        )
        // AlertDialog drops the setItems list when a message is set, which left
        // this dialog with nothing but CANCEL. The explanation travels in a
        // custom title above the three choices instead.
        val pad = (20 * resources.displayMetrics.density).toInt()
        val header = android.widget.LinearLayout(this).apply {
            orientation = android.widget.LinearLayout.VERTICAL
            setPadding(pad, pad, pad, 0)
        }
        header.addView(TextView(this, null, 0, R.style.DialogTitle).apply {
            text = getString(title)
        })
        header.addView(TextView(this, null, 0, R.style.DialogBody).apply {
            text = getString(R.string.patches_replace_body, currentName)
            setPadding(0, (6 * resources.displayMetrics.density).toInt(), 0, 0)
        })
        AlertDialog.Builder(this)
            .setCustomTitle(header)
            .setItems(names) { _, which ->
                val policy = when (which) {
                    0 -> PatchesRepository.BackupPolicy.KEEP
                    1 -> PatchesRepository.BackupPolicy.FREE_OLD
                    else -> PatchesRepository.BackupPolicy.NONE
                }
                startImport(slot, policy)
            }
            .setNegativeButton(R.string.cancel, null)
            .show()
    }

    private fun startImport(slot: String, policy: PatchesRepository.BackupPolicy) {
        startActivity(
            Intent(this, PatchImportActivity::class.java)
                .putExtra(PatchImportActivity.EXTRA_SLOT, slot)
                .putExtra(PatchImportActivity.EXTRA_BACKUP, policy.name),
        )
    }

    // ---- destructive actions ----------------------------------------------

    private fun confirmRemove(slot: String) {
        if (SaveBackup.gameRunning(this)) {
            message(getString(R.string.patches_game_running))
            return
        }
        val state = currentState()
        val patch = slot == PatchesRepository.SLOT_PATCH
        val hasBackup = if (patch) state.patchBackup != null else state.editBackup != null
        val body = when {
            patch && hasBackup -> R.string.patches_remove_patch_backup
            patch -> R.string.patches_remove_patch_body
            hasBackup -> R.string.patches_remove_edit_backup
            else -> R.string.patches_remove_edit_body
        }
        AlertDialog.Builder(this)
            .setTitle(
                getString(
                    if (patch) R.string.patches_remove_patch_title
                    else R.string.patches_remove_edit_title,
                ),
            )
            .setMessage(getString(body))
            .setNegativeButton(R.string.cancel, null)
            .setPositiveButton(
                getString(if (patch) R.string.patches_remove_patch else R.string.patches_remove_edit),
            ) { _, _ ->
                runOperation(
                    message = getString(R.string.patches_working),
                    action = {
                        if (patch) {
                            PatchesRepository.removePatch(this)
                        } else {
                            PatchesRepository.removeEdited(this)
                        }
                    },
                    onSuccess = {
                        refresh()
                        Toast.makeText(this, R.string.patches_removed, Toast.LENGTH_SHORT).show()
                    },
                )
            }
            .show()
    }

    private fun confirmRestore(slot: String) {
        if (SaveBackup.gameRunning(this)) {
            message(getString(R.string.patches_game_running))
            return
        }
        val state = currentState()
        val patch = slot == PatchesRepository.SLOT_PATCH
        val backup = if (patch) state.patchBackup else state.editBackup
        if (backup == null) {
            message(getString(R.string.patches_no_backup))
            return
        }
        AlertDialog.Builder(this)
            .setTitle(
                getString(
                    if (patch) R.string.patches_restore_patch_title
                    else R.string.patches_restore_edit_title,
                ),
            )
            .setMessage(
                getString(
                    if (patch) R.string.patches_restore_patch_body
                    else R.string.patches_restore_edit_body,
                    backup.name,
                ),
            )
            .setNegativeButton(R.string.cancel, null)
            .setPositiveButton(R.string.patches_restore) { _, _ ->
                runOperation(
                    message = getString(R.string.patches_working),
                    action = {
                        if (patch) {
                            PatchesRepository.restorePatch(this)
                        } else {
                            PatchesRepository.restoreEdited(this)
                        }
                    },
                )
            }
            .show()
    }

    private fun confirmDeleteBackup(slot: String) {
        if (SaveBackup.gameRunning(this)) {
            message(getString(R.string.patches_game_running))
            return
        }
        val state = currentState()
        val patch = slot == PatchesRepository.SLOT_PATCH
        val backup = if (patch) state.patchBackup else state.editBackup
        if (backup == null) {
            message(getString(R.string.patches_no_backup))
            return
        }
        AlertDialog.Builder(this)
            .setTitle(R.string.patches_delete_backup_title)
            .setMessage(getString(R.string.patches_delete_backup_body, PatchFormat.formatBytes(backup.bytes)))
            .setNegativeButton(R.string.cancel, null)
            .setPositiveButton(R.string.patches_delete_backup) { _, _ ->
                runOperation(
                    message = getString(R.string.patches_working),
                    action = {
                        if (patch) {
                            PatchesRepository.deletePatchBackup(this)
                        } else {
                            PatchesRepository.deleteEditBackup(this)
                        }
                    },
                )
            }
            .show()
    }

    private fun message(text: String) {
        AlertDialog.Builder(this).setMessage(text).setPositiveButton(R.string.close, null).show()
    }

    /** Explains a refused file operation; true when it succeeded. */
    private fun handle(result: PatchesRepository.OperationResult): Boolean {
        if (result.ok) return true
        val text = when (result.failure) {
            PatchesRepository.Failure.GAME_RUNNING -> getString(R.string.patches_game_running)
            PatchesRepository.Failure.BUSY -> getString(R.string.patch_import_busy)
            PatchesRepository.Failure.NO_BACKUP -> getString(R.string.patches_no_backup)
            PatchesRepository.Failure.NO_GAME_FOLDER -> getString(R.string.patches_header_no_game_body)
            else -> getString(R.string.patch_import_result_failed_body, result.detail ?: getString(R.string.unknown_reason))
        }
        message(text)
        return false
    }

    /**
     * REMOVE/RESTORE/DELETE walk tens of gigabytes. Doing that on the main
     * thread froze the page long enough for Android to show an ANR dialog, so
     * the operation runs on a small thread and the screen shows what it is
     * doing.
     */
    private fun runOperation(
        message: String,
        action: () -> PatchesRepository.OperationResult,
        onSuccess: () -> Unit = { refresh() },
    ) {
        if (operationRunning) return
        operationRunning = true
        val dialog = AlertDialog.Builder(this)
            .setMessage(message)
            .setCancelable(false)
            .create()
        dialog.show()
        thread(name = "patch-files", isDaemon = true) {
            val result = try {
                action()
            } catch (t: Throwable) {
                PatchesRepository.OperationResult(
                    PatchesRepository.Failure.FAILED,
                    t.message ?: t.toString(),
                )
            }
            runOnUiThread {
                operationRunning = false
                if (isFinishing || isDestroyed) {
                    runCatching { dialog.dismiss() }
                    return@runOnUiThread
                }
                runCatching { dialog.dismiss() }
                if (handle(result)) onSuccess()
            }
        }
    }

    // ---- small pieces ------------------------------------------------------

    private enum class Tone { OK, EMPTY, WARN }

    /** The word is the status; the colour only reinforces it. */
    private fun pill(view: TextView, text: String, tone: Tone) {
        view.text = text
        when (tone) {
            Tone.OK -> {
                view.setBackgroundResource(R.drawable.bg_pill_badge)
                view.setTextColor(getColor(R.color.pes_gold))
            }

            Tone.EMPTY -> {
                view.setBackgroundResource(R.drawable.bg_setting_row)
                view.setTextColor(getColor(R.color.pes_muted))
            }

            Tone.WARN -> {
                view.setBackgroundResource(R.drawable.bg_pill_warning)
                view.setTextColor(getColor(R.color.pes_on_dark))
            }
        }
    }
}
