package com.pes2017.recomp

import android.app.Activity
import android.content.Intent
import android.net.Uri
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.StatFs
import android.provider.OpenableColumns
import android.view.View
import android.widget.Button
import android.widget.CheckBox
import android.widget.ProgressBar
import android.widget.RadioButton
import android.widget.RadioGroup
import android.widget.TextView
import androidx.activity.OnBackPressedCallback
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AlertDialog
import java.io.File
import kotlin.concurrent.thread

/**
 * Copying the player's own copy of the game into the app's storage.
 *
 * The work is the runtime's (runtime/install/install.cpp): it reads a disc
 * image or a folder, copies what the game needs, checks every file against
 * a known hash as it goes, and can be interrupted and carried on later.
 * This screen is a source, a progress bar and a cancel button.
 *
 * Two ways to name the source, because Android has two and neither covers
 * everyone:
 *
 *   Files      the system picker. No permission at all, works with a phone
 *              whose storage is locked down, and works with cloud entries --
 *              but it hands over a document rather than a path, so the file
 *              has to be copied into the app's folder before the installer
 *              can read it. That costs the disc image's size again.
 *   Browse     a plain directory listing over real paths. Nothing is copied
 *              twice, and a folder of already-extracted files can be used
 *              as it stands -- but reading outside the app's own folder
 *              needs the all-files permission.
 */
class InstallActivity : LocalizedActivity() {

    private lateinit var prefs: Prefs
    private lateinit var sourceText: TextView
    private lateinit var progress: ProgressBar
    private lateinit var progressText: TextView
    private lateinit var begin: Button
    private lateinit var choose: Button
    private lateinit var pick: Button
    private lateinit var pickFolder: Button
    private lateinit var cancel: Button
    private lateinit var destinationLabel: TextView
    private lateinit var destinationGroup: RadioGroup
    private lateinit var destinationDirect: RadioButton
    private lateinit var destinationBeside: RadioButton
    private lateinit var destinationApp: RadioButton
    private lateinit var destinationHint: TextView
    private lateinit var deleteIso: CheckBox

    private val handler = Handler(Looper.getMainLooper())
    private var source: String = ""
    private val required get() = intent.getBooleanExtra(EXTRA_REQUIRED, false)

    @Volatile
    private var running = false

    @Volatile
    private var copying = false

    /** The player's choice in the extract dialog; the image goes only if this is set. */
    private var deleteIsoAfter = false

    @Volatile
    private var activeCopyStream: java.io.InputStream? = null

    private val values = LongArray(2)

    private val browse = registerForActivityResult(
        ActivityResultContracts.StartActivityForResult()
    ) { result ->
        if (result.resultCode != Activity.RESULT_OK) return@registerForActivityResult
        val path = result.data?.getStringExtra(FileBrowserActivity.EXTRA_PATH)
            ?: return@registerForActivityResult
        useSource(path)
    }

    private val document = registerForActivityResult(
        ActivityResultContracts.StartActivityForResult()
    ) { result ->
        if (result.resultCode != Activity.RESULT_OK) return@registerForActivityResult
        val uri = result.data?.data ?: return@registerForActivityResult
        importDocument(uri)
    }

    private val tree = registerForActivityResult(
        ActivityResultContracts.OpenDocumentTree()
    ) { uri -> if (uri != null) importTree(uri) }

    private val tick = object : Runnable {
        override fun run() {
            if (!running) return
            val file = NativeBridge.nativeInstallProgress(values)
            val done = values[0]
            val total = values[1]
            val percent = if (total > 0) ((done * 100) / total).toInt() else 0
            progress.progress = if (total > 0) ((done * 1000) / total).toInt() else 0
            progressText.text = getString(R.string.installing, file, percent)
            handler.postDelayed(this, 250)
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_install)
        applySystemBars()
        // BACK on the strip along the top; through the dispatcher, so a screen's own back handling (the install's
        // "stop copying?") applies to it too.
        findViewById<android.view.View>(R.id.back_button).setOnClickListener { onBackPressedDispatcher.onBackPressed() }
        // Opened because there is no game yet: no menu to go back to until it is installed.
        if (required) (findViewById<View>(R.id.back_button).parent as View).visibility = View.GONE
        prefs = Prefs(this)
        // Normally the launcher loaded it; a process rebuilt straight into
        // this screen has not, and Begin would stay dead with no reason.
        NativeBridge.load(this)
        title = getString(R.string.install_game)

        sourceText = findViewById(R.id.source)
        progress = findViewById(R.id.progress)
        progressText = findViewById(R.id.progress_text)
        begin = findViewById(R.id.begin)
        choose = findViewById(R.id.choose)
        pick = findViewById(R.id.pick)
        pickFolder = findViewById(R.id.pick_folder)
        cancel = findViewById(R.id.cancel)
        destinationLabel = findViewById(R.id.destination_label)
        destinationGroup = findViewById(R.id.destination_group)
        destinationDirect = findViewById(R.id.destination_direct)
        destinationBeside = findViewById(R.id.destination_beside)
        destinationApp = findViewById(R.id.destination_app)
        destinationHint = findViewById(R.id.destination_hint)
        deleteIso = findViewById(R.id.delete_iso)
        destinationGroup.setOnCheckedChangeListener { _, _ -> refreshDestinationHint() }

        sourceText.text = getString(R.string.no_source)

        pick.setOnClickListener {
            val intent = Intent(Intent.ACTION_OPEN_DOCUMENT)
            intent.addCategory(Intent.CATEGORY_OPENABLE)
            intent.type = "*/*"
            document.launch(intent)
        }
        pickFolder.setOnClickListener { tree.launch(null) }
        choose.setOnClickListener {
            browse.launch(Intent(this, FileBrowserActivity::class.java))
        }
        begin.setOnClickListener { start() }
        cancel.setOnClickListener {
            if (running && NativeBridge.isLoaded()) NativeBridge.nativeCancelInstall()
            copying = false
            try { activeCopyStream?.close() } catch (_: Throwable) {}
            cancel.isEnabled = false
        }

        onBackPressedDispatcher.addCallback(this, object : OnBackPressedCallback(true) {
            override fun handleOnBackPressed() {
                if (!running && !copying) {
                    if (required) finishAffinity() else finish()
                    return
                }
                AlertDialog.Builder(this@InstallActivity)
                    .setMessage(R.string.install_running_warning)
                    .setNegativeButton(R.string.cancel, null)
                    .setPositiveButton(R.string.close) { _, _ ->
                        copying = false
                        try { activeCopyStream?.close() } catch (_: Throwable) {}
                        if (NativeBridge.isLoaded()) NativeBridge.nativeCancelInstall()
                    }
                    .show()
            }
        })

        // A folder the launcher could not run in place: copy its files in.
        intent.data?.let { tree ->
            if (intent.getStringExtra(EXTRA_INITIAL_PATH) == null) importTree(tree)
        }
        val initial = intent.getStringExtra(EXTRA_INITIAL_PATH)
        if (!initial.isNullOrEmpty() && File(initial).exists()) {
            useSource(initial)
            if (intent.getBooleanExtra(EXTRA_AUTO_START, false)) {
                start()
            }
        }
    }

    companion object {
        const val EXTRA_INITIAL_PATH = "initial_path"
        const val EXTRA_AUTO_START = "auto_start"
        const val EXTRA_REQUIRED = "required"
        const val EXTRA_EXTRACT = "extract"
    }

    private fun useSource(path: String) {
        source = path
        sourceText.text = getString(R.string.chosen, path)
        begin.isEnabled = NativeBridge.isLoaded()
        refreshDestination(resetChoice = true)
    }

    /** Beside the ISO is offered only for a real image the app can write next to. */
    private fun besideTarget(): File? {
        val file = File(source)
        if (!IsoExtract.isIso(file) || inImport(file)) return null
        val parent = file.absoluteFile.parentFile ?: return null
        return if (parent.isDirectory && parent.canWrite()) IsoExtract.targetFor(file) else null
    }

    private fun appTarget(): File =
        File(getExternalFilesDir(null) ?: filesDir, "game")

    private fun selectedTarget(): File =
        if (destinationBeside.isChecked) besideTarget() ?: appTarget() else appTarget()

    /** Reading the ISO where it sits: only a real image, not an imported copy. */
    private fun directIso(): File? {
        val file = File(source)
        return if (IsoExtract.isIso(file) && !inImport(file)) file else null
    }

    private fun refreshDestination(resetChoice: Boolean = false) {
        val beside = besideTarget()
        val direct = directIso()
        destinationLabel.visibility = View.VISIBLE
        destinationGroup.visibility = View.VISIBLE
        destinationHint.visibility = View.VISIBLE
        destinationDirect.isEnabled = direct != null
        destinationBeside.isEnabled = beside != null
        // Playing the ISO as it is is the first-run default: nothing is
        // copied and no second 7 GB lands on the phone. Extracting beside
        // the ISO or into the app stays one tap away.
        if (resetChoice) {
            when {
                // The player already picked extracting in the launcher:
                // do not quietly turn that back into playing the ISO.
                direct != null && !intent.getBooleanExtra(EXTRA_EXTRACT, false) ->
                    destinationDirect.isChecked = true
                beside != null -> destinationBeside.isChecked = true
                else -> destinationApp.isChecked = true
            }
        } else if (destinationDirect.isChecked && direct == null) {
            if (beside != null) destinationBeside.isChecked = true
            else destinationApp.isChecked = true
        } else if (destinationBeside.isChecked && beside == null) {
            destinationApp.isChecked = true
        }
        val iso = direct != null
        deleteIso.visibility = if (iso && !destinationDirect.isChecked) View.VISIBLE else View.GONE
        if (!iso || destinationDirect.isChecked) deleteIso.isChecked = false
        begin.text = getString(
            if (destinationDirect.isChecked) R.string.play_direct_iso else R.string.begin_install,
        )
        refreshDestinationHint()
    }

    private fun refreshDestinationHint() {
        if (!::destinationHint.isInitialized || source.isEmpty()) return
        val beside = besideTarget()
        val direct = directIso()
        destinationHint.text = when {
            destinationDirect.isChecked && direct != null ->
                getString(R.string.install_destination_direct_hint, direct.absolutePath)
            destinationBeside.isChecked && beside != null ->
                getString(R.string.install_destination_beside_hint, beside.absolutePath)
            else -> getString(R.string.install_destination_app_hint, appTarget().absolutePath)
        }
        // The delete tick and the button follow the choice too.
        if (::deleteIso.isInitialized) {
            deleteIso.visibility =
                if (direct != null && !destinationDirect.isChecked) View.VISIBLE else View.GONE
            if (destinationDirect.isChecked) deleteIso.isChecked = false
        }
        if (::begin.isInitialized) {
            begin.text = getString(
                if (destinationDirect.isChecked) R.string.play_direct_iso else R.string.begin_install,
            )
        }
    }

    private fun importDir(): File = File(getExternalFilesDir(null) ?: filesDir, "import")

    private fun inImport(file: File): Boolean = try {
        file.canonicalPath.startsWith(importDir().canonicalPath + File.separator)
    } catch (_: Throwable) { false }

    private fun gameDirectory(): File = appTarget()

    // ---- bringing a document in ------------------------------------------------

    /**
     * A document provider hands over a stream, not a path, and the runtime's
     * installer reads paths. So it is copied in first -- with the size said
     * out loud, because for a disc image this is gigabytes and the phone
     * needs room for both copies at once.
     */
    private fun importDocument(uri: Uri) {
        val name = documentName(uri)
        val size = documentSize(uri)
        val target = File(getExternalFilesDir(null) ?: filesDir, "import")
        target.mkdirs()
        val destination = File(target, name)

        val free = StatFs(target.absolutePath).availableBytes
        val needed = if (size > 0) size + 7L * 1024 * 1024 * 1024 else 0L
        val message = if (size > 0) {
            getString(
                R.string.import_explained,
                android.text.format.Formatter.formatFileSize(this, size),
                android.text.format.Formatter.formatFileSize(this, free),
            )
        } else {
            getString(R.string.import_explained_unknown)
        }

        AlertDialog.Builder(this)
            .setTitle(R.string.import_file)
            .setMessage(message)
            .setNegativeButton(R.string.cancel, null)
            .setPositiveButton(R.string.import_file) { _, _ ->
                if (needed > 0 && free < needed) {
                    AlertDialog.Builder(this)
                        .setMessage(
                            getString(
                                R.string.no_space,
                                android.text.format.Formatter.formatFileSize(this, free),
                            )
                        )
                        .setPositiveButton(R.string.close, null)
                        .show()
                    return@setPositiveButton
                }
                copyIn(uri, destination, size)
            }
            .show()
    }

    private fun copyIn(uri: Uri, destination: File, size: Long) {
        copying = true
        setBusy(true)
        progress.isIndeterminate = size <= 0
        thread(name = "import") {
            var failure: String? = null
            var copied = 0L
            try {
                contentResolver.openInputStream(uri).use { input ->
                    if (input == null) throw IllegalStateException(getString(R.string.copy_no_stream))
                    activeCopyStream = input
                    destination.outputStream().use { output ->
                        val buffer = ByteArray(1 shl 20)
                        var shown = 0L
                        while (copying) {
                            val read = input.read(buffer)
                            if (read <= 0) break
                            output.write(buffer, 0, read)
                            copied += read
                            if (copied - shown > 8L * 1024 * 1024) {
                                shown = copied
                                val done = copied
                                handler.post {
                                    if (size > 0) progress.progress = ((done * 1000) / size).toInt()
                                    progressText.text = getString(
                                        R.string.copying,
                                        android.text.format.Formatter.formatFileSize(this, done),
                                    )
                                }
                            }
                        }
                    }
                }
                if (!copying) {
                    destination.delete()
                    failure = getString(R.string.install_cancelled)
                } else if (size > 0 && copied < size) {
                    destination.delete()
                    failure = getString(R.string.copy_incomplete, size, copied)
                }
            } catch (error: Throwable) {
                destination.delete()
                failure = if (!copying) getString(R.string.install_cancelled) else (error.message ?: getString(R.string.copy_failed))
            } finally {
                activeCopyStream = null
            }
            handler.post {
                copying = false
                progress.isIndeterminate = false
                setBusy(false)
                if (failure == null) {
                    progressText.text = ""
                    useSource(destination.absolutePath)
                } else {
                    progressText.text = failure
                }
            }
        }
    }

    // ---- an extracted folder, through the system picker ---------------------------

    /**
     * The folder picker hands over a tree of documents, no paths and no
     * permission to ask for. The files the game needs are copied straight into
     * the game folder -- no second copy -- after default.xex has been checked
     * against the executable this build was recompiled from, so a wrong game
     * costs seconds, not six gigabytes.
     */
    private fun importTree(uri: Uri) {
        val root = androidx.documentfile.provider.DocumentFile.fromTreeUri(this, uri) ?: return
        val wanted = root.listFiles().filter { f ->
            val n = (f.name ?: "").lowercase()
            f.isFile && (n == "default.xex" || n == "nxeart" || n.endsWith(".cpk"))
        }
        val xex = wanted.firstOrNull { it.name.equals("default.xex", ignoreCase = true) }
        if (xex == null) { message(getString(R.string.folder_no_xex)); return }
        val total = wanted.sumOf { it.length() }
        val target = gameDirectory().apply { mkdirs() }
        val free = StatFs(target.absolutePath).availableBytes
        AlertDialog.Builder(this)
            .setTitle(R.string.pick_folder)
            .setMessage(getString(
                R.string.folder_import_explained,
                android.text.format.Formatter.formatFileSize(this, total),
                android.text.format.Formatter.formatFileSize(this, free)))
            .setNegativeButton(R.string.cancel, null)
            .setPositiveButton(R.string.import_file) { _, _ ->
                if (free < total) {
                    message(getString(R.string.no_space, android.text.format.Formatter.formatFileSize(this, free)))
                } else copyTree(wanted, xex, target, total)
            }
            .show()
    }

    private fun message(text: String) {
        AlertDialog.Builder(this).setMessage(text).setPositiveButton(R.string.close, null).show()
    }

    private fun copyTree(
        files: List<androidx.documentfile.provider.DocumentFile>,
        xex: androidx.documentfile.provider.DocumentFile,
        target: File, total: Long,
    ) {
        copying = true
        setBusy(true)
        thread(name = "import-folder") {
            var failure: String? = null
            var done = 0L
            try {
                // default.xex first: it decides whether anything else is worth copying.
                val digest = java.security.MessageDigest.getInstance("SHA-256")
                contentResolver.openInputStream(xex.uri)!!.use { input ->
                    val buffer = ByteArray(1 shl 20)
                    while (true) { val n = input.read(buffer); if (n <= 0) break; digest.update(buffer, 0, n) }
                }
                val hex = digest.digest().joinToString("") { "%02x".format(it) }
                if (!hex.equals(BuildConfig.PES_XEX_SHA256, ignoreCase = true)) {
                    failure = getString(R.string.folder_wrong_game)
                } else {
                    for (file in files) {
                        if (!copying) break
                        val name = file.name ?: continue   // keep the disc's own spelling
                        val out = File(target, name)
                        if (out.isFile && out.length() == file.length()) { done += file.length(); continue }
                        val part = File(target, "$name.part")
                        contentResolver.openInputStream(file.uri)!!.use { input ->
                            activeCopyStream = input
                            part.outputStream().use { output ->
                                val buffer = ByteArray(4 shl 20)
                                var shown = 0L
                                while (copying) {
                                    val n = input.read(buffer)
                                    if (n <= 0) break
                                    output.write(buffer, 0, n)
                                    done += n
                                    if (done - shown > 16L * 1024 * 1024) {
                                        shown = done
                                        val percent = if (total > 0) ((done * 100) / total).toInt() else 0
                                        val d = done
                                        handler.post {
                                            progress.progress = if (total > 0) ((d * 1000) / total).toInt() else 0
                                            progressText.text = getString(R.string.copying_file, name, percent)
                                        }
                                    }
                                }
                            }
                        }
                        if (!copying || part.length() != file.length()) { part.delete(); break }
                        if (!part.renameTo(out)) { part.delete(); failure = getString(R.string.copy_could_not_write, name); break }
                    }
                    if (failure == null && !copying) failure = getString(R.string.install_cancelled)
                }
            } catch (error: Throwable) {
                failure = if (!copying) getString(R.string.install_cancelled) else (error.message ?: getString(R.string.copy_failed))
            } finally {
                activeCopyStream = null
            }
            handler.post {
                copying = false
                setBusy(false)
                if (failure == null && safelyInstalled(target)) installedDone(target)
                else {
                    progressText.text = failure ?: getString(R.string.install_failed, getString(R.string.install_copied_not_recognised))
                    message(progressText.text.toString())
                }
            }
        }
    }

    private fun documentName(uri: Uri): String {
        var name: String? = null
        try {
            contentResolver.query(uri, null, null, null, null)?.use { cursor ->
                val column = cursor.getColumnIndex(OpenableColumns.DISPLAY_NAME)
                if (column >= 0 && cursor.moveToFirst()) name = cursor.getString(column)
            }
        } catch (_: Throwable) {
        }
        val cleaned = (name ?: uri.lastPathSegment ?: "source.iso")
            .substringAfterLast('/')
            .map { if (it.isLetterOrDigit() || it == '.' || it == '-' || it == '_') it else '_' }
            .joinToString("")
        return cleaned.ifEmpty { "source.iso" }
    }

    private fun documentSize(uri: Uri): Long {
        try {
            contentResolver.query(uri, null, null, null, null)?.use { cursor ->
                val column = cursor.getColumnIndex(OpenableColumns.SIZE)
                if (column >= 0 && cursor.moveToFirst() && !cursor.isNull(column)) {
                    return cursor.getLong(column)
                }
            }
        } catch (_: Throwable) {
        }
        return 0
    }

    // ---- installing ---------------------------------------------------------------

    private fun start() {
        if (!NativeBridge.isLoaded() || running) return
        if (destinationDirect.isChecked) {
            directIso()?.let { useDirectIso(it); return }
        }
        val sourceFile = File(source)
        // The image goes only on the player's tick, and only after the
        // installed game is verified; any failure keeps it.
        deleteIsoAfter = deleteIso.isChecked &&
            IsoExtract.isIso(sourceFile) && !inImport(sourceFile)
        checkSpaceAndStart(selectedTarget())
    }

    /**
     * Play straight from the ISO: the executable inside the image is
     * verified by hash where it sits, nothing is extracted or copied, and
     * the image itself becomes the chosen game (saves, DLC, patches and
     * logs gather beside it, as they already do for a direct-ISO game).
     */
    private fun useDirectIso(iso: File) {
        running = true
        setBusy(true)
        progress.isIndeterminate = true
        progressText.text = getString(R.string.extract_verifying)
        thread(name = "verify-image") {
            val digest = try {
                NativeBridge.nativeDiscXexSha256(iso.absolutePath)
            } catch (_: Throwable) {
                null
            }
            handler.post {
                running = false
                progress.isIndeterminate = false
                setBusy(false)
                when {
                    digest == null -> {
                        progressText.text = getString(R.string.folder_not_image)
                        message(getString(R.string.folder_not_image))
                    }
                    !digest.equals(BuildConfig.PES_XEX_SHA256, ignoreCase = true) -> {
                        progressText.text = getString(R.string.folder_wrong_game)
                        message(getString(R.string.folder_wrong_game))
                    }
                    else -> {
                        prefs.gameDirectory = iso.absolutePath
                        prefs.lastSource = iso.absolutePath
                        progressText.text = getString(R.string.direct_iso_ready)
                        if (intent.getBooleanExtra(EXTRA_AUTO_START, false)) {
                            GameActivity.start(this)
                            finish()
                        } else {
                            AlertDialog.Builder(this)
                                .setTitle(R.string.install_game)
                                .setMessage(R.string.direct_iso_ready)
                                .setPositiveButton(R.string.play) { _, _ ->
                                    GameActivity.start(this)
                                    finish()
                                }
                                .setNegativeButton(R.string.close) { _, _ -> finish() }
                                .show()
                        }
                    }
                }
            }
        }
    }

    private fun checkSpaceAndStart(target: File) {
        target.mkdirs()

        val free = StatFs(target.absolutePath).availableBytes
        if (free < 7L * 1024 * 1024 * 1024) {
            AlertDialog.Builder(this)
                .setTitle(R.string.install_game)
                .setMessage(
                    getString(
                        R.string.no_space,
                        android.text.format.Formatter.formatFileSize(this, free),
                    )
                )
                .setNegativeButton(R.string.cancel, null)
                .setPositiveButton(R.string.begin_install) { _, _ -> reallyStart(target) }
                .show()
            return
        }
        reallyStart(target)
    }

    private fun reallyStart(target: File) {
        running = true
        setBusy(true)
        handler.post(tick)

        // The runtime's installer blocks: it is copying gigabytes. It runs
        // on a thread of its own and the screen polls it.
        thread(name = "install") {
            val error = try {
                NativeBridge.nativeInstall(source, target.absolutePath)
            } catch (failure: Throwable) {
                failure.message ?: getString(R.string.install_unexpected_failure)
            }
            handler.post { finished(error, target) }
        }
    }

    private fun setBusy(busy: Boolean) {
        begin.isEnabled = !busy && source.isNotEmpty() && NativeBridge.isLoaded()
        choose.isEnabled = !busy
        pick.isEnabled = !busy
        pickFolder.isEnabled = !busy
        // Out of the way while it works, so the progress and cancel fit without scrolling.
        val choosing = if (busy) View.GONE else View.VISIBLE
        for (button in listOf(pick, pickFolder, choose, begin)) button.visibility = choosing
        for (view in listOf(destinationLabel, destinationGroup, destinationHint, deleteIso)) {
            if (busy) view.visibility = View.GONE
        }
        if (!busy && source.isNotEmpty()) refreshDestination()
        progress.visibility = if (busy) View.VISIBLE else View.GONE
        cancel.visibility = if (busy) View.VISIBLE else View.GONE
        cancel.isEnabled = busy
    }

    private fun finished(error: String?, target: File) {
        running = false
        handler.removeCallbacks(tick)
        setBusy(false)

        if (error == null) {
            verifyAndFinish(target)
        } else {
            // A failed extract keeps the image, whatever was chosen.
            deleteIsoAfter = false
            progressText.text = getString(R.string.install_failed, error)
            AlertDialog.Builder(this)
                .setTitle(R.string.install_game)
                .setMessage(getString(R.string.install_failed, error))
                .setPositiveButton(R.string.close, null)
                .show()
        }
    }

    private fun safelyInstalled(target: File): Boolean = try {
        NativeBridge.isLoaded() && NativeBridge.nativeGameInstalled(target.absolutePath)
    } catch (_: Throwable) {
        false
    }

    /**
     * The extract is believed only once its executable is present, hashes
     * to this build's game, and the runtime calls the folder installed.
     * Until then the image stays and the chosen game does not change.
     */
    private fun verifyAndFinish(target: File) {
        val iso = File(source)
        val choseDelete = deleteIsoAfter
        deleteIsoAfter = false
        progressText.text = getString(R.string.extract_verifying)
        thread(name = "verify-extract") {
            val verified = try {
                val xex = File(target, GameFolder.XEX)
                xex.isFile && xex.length() > 0 &&
                    GameFolder.sha256(xex).equals(BuildConfig.PES_XEX_SHA256, ignoreCase = true) &&
                    safelyInstalled(target)
            } catch (_: Throwable) { false }
            handler.post {
                if (!verified) {
                    progressText.text = getString(R.string.extract_verify_failed)
                    AlertDialog.Builder(this@InstallActivity)
                        .setTitle(R.string.install_game)
                        .setMessage(R.string.extract_verify_failed)
                        .setPositiveButton(R.string.close, null)
                        .show()
                    return@post
                }
                // Switch first, delete second: at no point is the chosen
                // game a file that is about to disappear.
                prefs.gameDirectory = target.absolutePath
                val note = when {
                    !IsoExtract.shouldDelete(choseDelete, true, true, iso, target) ->
                        R.string.install_done
                    iso.delete() -> R.string.extract_done_deleted
                    else -> R.string.extract_delete_failed
                }
                installedDone(target, note)
            }
        }
    }

    private fun installedDone(target: File, note: Int = R.string.install_done) {
        prefs.gameDirectory = target.absolutePath
        progressText.text = getString(note)
        // The imported copy has done its job and is the size of a disc --
        // unless the game itself landed in there, which it must not lose.
        if (!inImport(target)) importDir().deleteRecursively()
        if (intent.getBooleanExtra(EXTRA_AUTO_START, false)) {
            GameActivity.start(this)
            finish()
        } else {
            AlertDialog.Builder(this)
                .setTitle(R.string.install_game)
                .setMessage(note)
                .setPositiveButton(R.string.play) { _, _ ->
                    GameActivity.start(this)
                    finish()
                }
                .setNegativeButton(R.string.close) { _, _ -> finish() }
                .show()
        }
    }

    override fun onDestroy() {
        super.onDestroy()
        handler.removeCallbacksAndMessages(null)
        copying = false
        try { activeCopyStream?.close() } catch (_: Throwable) {}
        // An install that outlives its screen would write into a folder
        // nobody is watching; it is stopped, and what was copied is kept
        // for next time.
        if (running && NativeBridge.isLoaded()) NativeBridge.nativeCancelInstall()
    }
}
