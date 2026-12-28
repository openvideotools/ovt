// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

package org.openvideotools.studio

import android.content.Context
import android.graphics.Color
import android.graphics.Typeface
import android.view.Gravity
import android.view.ViewGroup
import android.widget.Button
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView

/**
 * Debug-only overlay of WI-0.051: an "Open file…" button (the Qt shell has no file UI until WI-A.450) and the JSON
 * of the picked file from [OvtNative.infoJson]. [MainActivity] adds it only to debuggable builds.
 *
 * WI-A.452 adds the Storage Access Framework flows of §11.5.6 here: an "Export info…" button
 * (`ACTION_CREATE_DOCUMENT`) and the recent list, one tappable row per entry. WI-A.452b brings the same flows to the
 * QML shell; this overlay stays as the debug probe. So that it no longer covers the shell's menu bar and Welcome page
 * (Pixel Fold, 2026-12-21), it sits in the bottom-end corner above the status bar and shows only its buttons; the
 * "Details" button shows the recent list and the info JSON.
 *
 * #1567: even three buttons covered the shell's bottom tabs on a phone and the Syntax panel on the unfolded Pixel
 * Fold, so the overlay starts as one small "Debug" handle; a tap shows the buttons ([expanded]) and a second tap
 * hides them and the details again. The handle's content description is [HANDLE_DESCRIPTION]
 * (tools/android/uiautomator/pick_file.py taps it before it looks for [OPEN_LABEL]).
 */
internal class DebugInfoOverlay(
    context: Context,
    onOpenClicked: () -> Unit,
    onExportClicked: () -> Unit,
    private val onRecentClicked: (RecentFiles.Entry) -> Unit,
) : LinearLayout(context) {
    private val info =
        TextView(context).apply {
            typeface = Typeface.MONOSPACE
            textSize = INFO_SP
            setTextColor(Color.WHITE)
            contentDescription = "ovt-debug-info"
            text = EMPTY
        }
    private val recentList = LinearLayout(context).apply { orientation = VERTICAL }
    private val details = LinearLayout(context).apply { orientation = VERTICAL }
    private val buttons = LinearLayout(context).apply { orientation = HORIZONTAL }
    private val handle =
        Button(context).apply {
            text = HANDLE_LABEL
            contentDescription = HANDLE_DESCRIPTION
            setOnClickListener { expanded = !expanded }
        }

    /** Whether the buttons show (true) or only the handle (false, the start state; #1567). */
    var expanded: Boolean = false
        set(value) {
            field = value
            buttons.visibility = if (value) VISIBLE else GONE
            if (!value) details.visibility = GONE
            handle.text = if (value) HIDE_LABEL else HANDLE_LABEL
        }

    init {
        orientation = VERTICAL
        // Touch only: none of these buttons may take the key focus, or Android gives it to the first of them when the
        // window regains focus in keyboard mode, and the keys meant for Qt reach a button instead (#1366).
        descendantFocusability = FOCUS_BLOCK_DESCENDANTS
        isFocusable = false
        setBackgroundColor(Color.argb(160, 0, 0, 0))
        setPadding(PAD, PAD, PAD, PAD)
        gravity = Gravity.END
        addView(handle, LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT))
        addView(
            buttons.apply {
                addView(
                    Button(context).apply {
                        text = OPEN_LABEL
                        setOnClickListener { onOpenClicked() }
                    },
                )
                addView(
                    Button(context).apply {
                        text = EXPORT_LABEL
                        setOnClickListener { onExportClicked() }
                    },
                )
                addView(
                    Button(context).apply {
                        text = DETAILS_LABEL
                        setOnClickListener {
                            details.visibility = if (details.visibility == VISIBLE) GONE else VISIBLE
                        }
                    },
                )
            },
            LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT),
        )
        details.addView(
            recentList,
            LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT),
        )
        details.addView(
            ScrollView(context).apply { addView(info) },
            LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, MAX_INFO_HEIGHT),
        )
        details.visibility = GONE
        buttons.visibility = GONE
        addView(details, LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT))
        // MainActivity.applyInsets keeps the overlay clear of the system bars and display cutout (margins).
    }

    /** Test hook (WindowInsetsTest, #1567): a tap on the handle. */
    internal fun tapHandleForTest() = handle.performClick()

    /** Test hook (WindowInsetsTest, #1567): whether the Open file… / Export info… / Details row is laid out. */
    internal val buttonsShownForTest: Boolean
        get() = buttons.visibility == VISIBLE

    /** Shows the JSON for the file just opened. */
    fun show(json: String?) {
        info.text = json ?: EMPTY
    }

    /** Shows the recent list (§11.5.6): display name and codec, newest first; a tap reopens the entry. */
    fun showRecent(entries: List<RecentFiles.Entry>) {
        recentList.removeAllViews()
        if (entries.isEmpty()) return
        recentList.addView(label(RECENT_HEADING))
        entries.take(MAX_RECENT_ROWS).forEachIndexed { index, entry ->
            recentList.addView(
                label(if (entry.codec.isEmpty()) entry.displayName else "${entry.displayName}  ·  ${entry.codec}").apply {
                    contentDescription = "ovt-recent-$index"
                    setPadding(0, ROW_PAD, 0, ROW_PAD)
                    setOnClickListener { onRecentClicked(entry) }
                },
            )
        }
    }

    private fun label(value: String): TextView =
        TextView(context).apply {
            text = value
            textSize = 14f
            setTextColor(Color.WHITE)
        }

    /**
     * Layout parameters that pin the overlay to the bottom-end corner of a FrameLayout, [bottomMargin] px above the
     * bottom (the shell's status bar).
     */
    fun bottomEndParams(bottomMargin: Int): FrameLayout.LayoutParams =
        FrameLayout
            .LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT,
                Gravity.BOTTOM or Gravity.END,
            ).apply { this.bottomMargin = bottomMargin }

    /** Re-applies the text size after a font-scale change, which no longer recreates the Activity (#1416). */
    fun applyFontScale() {
        info.textSize = INFO_SP
    }

    companion object {
        private const val INFO_SP = 12f

        /** Text of the button; tools/android/uiautomator/pick_file.py finds it by this text. */
        const val OPEN_LABEL = "Open file…"
        const val EXPORT_LABEL = "Export info…"
        const val DETAILS_LABEL = "Details"

        /** The collapsed overlay's one button (#1567), and its label while the buttons show. */
        const val HANDLE_LABEL = "Debug"
        const val HIDE_LABEL = "Hide"
        const val HANDLE_DESCRIPTION = "ovt-debug-handle"
        private const val RECENT_HEADING = "Recent files"
        private const val MAX_RECENT_ROWS = 5
        private const val ROW_PAD = 12
        private const val EMPTY = "no file"
        private const val PAD = 16
        private const val MAX_INFO_HEIGHT = 600
    }
}
