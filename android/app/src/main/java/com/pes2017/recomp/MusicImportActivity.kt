package com.pes2017.recomp

import android.content.Intent
import android.net.Uri
import android.os.Bundle
import android.provider.DocumentsContract
import android.provider.OpenableColumns
import android.text.format.Formatter
import android.view.View
import android.widget.Button
import android.widget.LinearLayout
import android.widget.ProgressBar
import android.widget.ScrollView
import android.widget.TextView
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AlertDialog
import androidx.core.content.ContextCompat
import androidx.documentfile.provider.DocumentFile
import java.io.File
import java.util.concurrent.atomic.AtomicBoolean
import kotlin.concurrent.thread

/**
 * Import songs into the music folder beside the game, from the launcher
 * or the pause panel. The player picks files or a whole folder, then
 * chooses copy or move; move deletes each source only after its copy is
 * verified, so a failure or cancel keeps every song where it was.
 */
class MusicImportActivity : LocalizedActivity() {

    private lateinit var status: TextView
    private lateinit var progress: ProgressBar
    private lateinit var progressText: TextView
    private lateinit var pickFilesButton: Button
    private lateinit var pickFolderButton: Button
    private lateinit var cancelButton: Button
    private lateinit var doneButton: Button
    private val cancelled = AtomicBoolean(false)
    @Volatile private var importing = false

    private val pickFiles = registerForActivityResult(
        ActivityResultContracts.StartActivityForResult(),
    ) { result ->
        val uris = mutableListOf<Uri>()
        result.data?.clipData?.let { clip ->
            for (i in 0 until clip.itemCount) clip.getItemAt(i).uri?.let(uris::add)
        }
        result.data?.data?.let { if (it !in uris) uris += it }
        if (uris.isNotEmpty()) {
            uris.forEach(::takePersistable)
            confirm(uris.map(::documentSource))
        }
    }

    private val pickFolder = registerForActivityResult(
        ActivityResultContracts.OpenDocumentTree(),
    ) { uri ->
        if (uri != null) {
            takePersistable(uri)
            status.text = getString(R.string.music_import_scanning)
            thread {
                val sources = mutableListOf<MusicImport.Source>()
                collect(DocumentFile.fromTreeUri(this, uri), 0, sources)
                runOnUiThread {
                    if (sources.isEmpty()) {
                        status.text = getString(R.string.music_import_none)
                    } else confirm(sources)
                }
            }
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(ContextCompat.getColor(context, R.color.pes_panel_deep))
            setPadding(dp(16), dp(16), dp(16), dp(16))
        }
        root.addView(TextView(this).apply {
            text = getString(R.string.music_import_title)
            setTextColor(ContextCompat.getColor(context, R.color.pes_on_dark))
            textSize = 20f
            setTypeface(typeface, android.graphics.Typeface.BOLD_ITALIC)
        })
        val dest = SharedStorage.dir(this, "music")
        root.addView(hint(getString(R.string.music_import_hint, dest.absolutePath)))
        status = TextView(this).apply {
            setBackgroundResource(R.drawable.bg_pause_row)
            setPadding(dp(10), dp(10), dp(10), dp(10))
            setTextColor(ContextCompat.getColor(context, R.color.pes_on_dark))
            textSize = 14f
            text = getString(R.string.music_import_ready)
        }
        root.addView(status, matchWrap(top = 12))
        pickFilesButton = button(R.string.music_import_pick_files) {
            val intent = Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
                addCategory(Intent.CATEGORY_OPENABLE)
                putExtra(Intent.EXTRA_ALLOW_MULTIPLE, true)
                // Write is requested up front so the move choice can
                // delete sources after a verified copy; copy never uses it.
                addFlags(
                    Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION or
                        Intent.FLAG_GRANT_READ_URI_PERMISSION or
                        Intent.FLAG_GRANT_WRITE_URI_PERMISSION,
                )
                // Providers label songs differently; everything is
                // offered and unsupported files are reported, not hidden.
                type = "*/*"
            }
            pickFiles.launch(intent)
        }
        root.addView(pickFilesButton, matchWrap(top = 12))
        pickFolderButton = button(R.string.music_import_pick_folder) {
            pickFolder.launch(null)
        }
        root.addView(pickFolderButton, matchWrap(top = 8))
        progress = ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal).apply {
            max = 100
            visibility = View.GONE
        }
        root.addView(progress, matchWrap(top = 16))
        progressText = hint("")
        root.addView(progressText, matchWrap(top = 4))
        cancelButton = button(R.string.cancel) { cancelled.set(true) }.apply {
            visibility = View.GONE
        }
        root.addView(cancelButton, matchWrap(top = 8))
        doneButton = button(R.string.close) { finish() }
        root.addView(doneButton, matchWrap(top = 8))
        setContentView(ScrollView(this).apply { addView(root) })
    }

    private fun collect(folder: DocumentFile?, depth: Int, out: MutableList<MusicImport.Source>) {
        if (folder == null || depth > 4 || out.size >= 500) return
        for (child in folder.listFiles()) {
            if (out.size >= 500) return
            when {
                child.isDirectory -> collect(child, depth + 1, out)
                child.isFile -> out += source(child.uri, child.name ?: "song", child.length())
            }
        }
    }

    private fun documentSource(uri: Uri): MusicImport.Source {
        var name = "song"
        var size = -1L
        runCatching {
            contentResolver.query(uri, null, null, null, null)?.use { cursor ->
                if (cursor.moveToFirst()) {
                    val nameAt = cursor.getColumnIndex(OpenableColumns.DISPLAY_NAME)
                    val sizeAt = cursor.getColumnIndex(OpenableColumns.SIZE)
                    if (nameAt >= 0) cursor.getString(nameAt)?.let { name = it }
                    if (sizeAt >= 0 && !cursor.isNull(sizeAt)) size = cursor.getLong(sizeAt)
                }
            }
        }
        return source(uri, name, size)
    }

    private fun source(uri: Uri, name: String, size: Long) = MusicImport.Source(
        name = name,
        size = size,
        open = { contentResolver.openInputStream(uri) },
        delete = {
            runCatching { DocumentsContract.deleteDocument(contentResolver, uri) }
                .getOrDefault(false)
        },
    )

    private fun confirm(sources: List<MusicImport.Source>) {
        val songs = sources.filter { MusicImport.isSupported(it.name) && it.size != 0L }
        if (songs.isEmpty()) {
            status.text = getString(R.string.music_import_none)
            return
        }
        val dest = SharedStorage.dir(this, "music")
        val total = songs.sumOf { it.size.coerceAtLeast(0) }
        val free = runCatching { dest.usableSpace }.getOrDefault(Long.MAX_VALUE)
        if (total > 0 && free in 1 until total) {
            status.text = getString(
                R.string.music_import_no_space,
                Formatter.formatFileSize(this, total),
                Formatter.formatFileSize(this, free),
            )
            return
        }
        AlertDialog.Builder(this)
            .setTitle(R.string.music_import_copy_move_title)
            .setMessage(
                getString(
                    R.string.music_import_copy_move_body,
                    songs.size,
                    Formatter.formatFileSize(this, total),
                    dest.absolutePath,
                ),
            )
            .setPositiveButton(R.string.music_import_copy) { _, _ ->
                start(sources, dest, move = false)
            }
            .setNeutralButton(R.string.music_import_move) { _, _ ->
                start(sources, dest, move = true)
            }
            .setNegativeButton(R.string.cancel) { _, _ ->
                status.text = getString(R.string.music_import_ready)
            }
            .show()
    }

    private fun start(sources: List<MusicImport.Source>, dest: File, move: Boolean) {
        if (importing) return
        importing = true
        cancelled.set(false)
        pickFilesButton.isEnabled = false
        pickFolderButton.isEnabled = false
        doneButton.isEnabled = false
        cancelButton.visibility = View.VISIBLE
        progress.visibility = View.VISIBLE
        progress.progress = 0
        val totalBytes = sources.sumOf { it.size.coerceAtLeast(0) }
        status.text = getString(
            if (move) R.string.music_import_moving else R.string.music_import_copying,
        )
        thread {
            val result = MusicImport.importAll(
                sources, dest, move,
                shouldContinue = { !cancelled.get() },
                onProgress = { name, index, total, bytes ->
                    runOnUiThread {
                        progress.progress = when {
                            totalBytes > 0 -> (bytes * 100 / totalBytes).toInt().coerceIn(0, 100)
                            total > 0 -> (index * 100 / total).coerceIn(0, 100)
                            else -> 0
                        }
                        progressText.text = getString(
                            R.string.music_import_progress,
                            name, index + 1, total,
                            Formatter.formatFileSize(this, bytes),
                        )
                    }
                },
            )
            runOnUiThread {
                importing = false
                pickFilesButton.isEnabled = true
                pickFolderButton.isEnabled = true
                doneButton.isEnabled = true
                cancelButton.visibility = View.GONE
                progress.progress = 100
                OwnMusicPlayer.refresh(this)
                status.text = when {
                    result.cancelled -> getString(
                        R.string.music_import_cancelled, result.imported,
                    )
                    result.keptSources > 0 -> getString(
                        R.string.music_import_done_kept,
                        result.imported, result.keptSources,
                    )
                    else -> getString(
                        R.string.music_import_done,
                        result.imported, result.skipped, result.failed,
                    )
                }
                progressText.text = dest.absolutePath
            }
        }
    }

    private fun takePersistable(uri: Uri) {
        runCatching {
            contentResolver.takePersistableUriPermission(
                uri,
                Intent.FLAG_GRANT_READ_URI_PERMISSION or
                    Intent.FLAG_GRANT_WRITE_URI_PERMISSION,
            )
        }
        runCatching {
            contentResolver.takePersistableUriPermission(
                uri, Intent.FLAG_GRANT_READ_URI_PERMISSION,
            )
        }
    }

    private fun hint(text: String) = TextView(this).apply {
        this.text = text
        setPadding(dp(2), dp(6), dp(2), dp(4))
        setTextColor(ContextCompat.getColor(context, R.color.pes_panel_muted))
        textSize = 12f
    }

    private fun button(label: Int, action: () -> Unit) = Button(this).apply {
        text = getString(label)
        setOnClickListener { action() }
        setBackgroundResource(R.drawable.bg_pause_button)
        setTextColor(ContextCompat.getColor(context, R.color.pes_on_dark))
        textSize = 14f
        minHeight = dp(48)
    }

    private fun matchWrap(top: Int = 0) = LinearLayout.LayoutParams(
        LinearLayout.LayoutParams.MATCH_PARENT,
        LinearLayout.LayoutParams.WRAP_CONTENT,
    ).apply { topMargin = dp(top) }

    private fun dp(value: Int) = (value * resources.displayMetrics.density).toInt()
}
