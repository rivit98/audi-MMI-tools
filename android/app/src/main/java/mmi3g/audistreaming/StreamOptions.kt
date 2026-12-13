package mmi3g.audistreaming

import android.content.SharedPreferences
import android.view.View
import android.widget.AdapterView
import android.widget.CompoundButton
import android.widget.SeekBar
import android.widget.Spinner
import android.widget.TextView

/**
 * The stream settings (res/layout/stream_options.xml): "Max fps",
 * "Night mode", "Lines" (the MMI's deinterlacing) and "Keep
 * screen on", in [Streaming] for [AaService]. A change is saved in [prefs].
 */
class StreamOptions(
    private val root: View,
    private val prefs: SharedPreferences,
    private val fpsText: (Int) -> String,
) {
    private val fpsLabel: TextView = root.findViewById(R.id.fps_label)
    private val fps: SeekBar = root.findViewById(R.id.fps)
    private val nightMode: Spinner = root.findViewById(R.id.night_mode)
    private val deint: Spinner = root.findViewById(R.id.deint)
    private val keepScreenOn: CompoundButton = root.findViewById(R.id.keep_screen_on)
    private var showing = false                    // set from [Streaming]: no echo

    init {
        fps.max = Streaming.MAX_FPS - Streaming.MIN_FPS     // no setMin before API 26
        show()
        fps.setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
            override fun onProgressChanged(bar: SeekBar, value: Int, fromUser: Boolean) {
                fpsLabel.text = fpsText(value + Streaming.MIN_FPS)
                if (showing) return
                Streaming.maxFps = value + Streaming.MIN_FPS
                prefs.edit().putInt(PREF_FPS, Streaming.maxFps).apply()
            }
            override fun onStartTrackingTouch(bar: SeekBar) {}
            override fun onStopTrackingTouch(bar: SeekBar) {}
        })
        nightMode.onItemSelectedListener = selected({ it == Streaming.nightMode.ordinal }) { pos ->
            Streaming.nightMode = NightMode.Setting.entries[pos]
            prefs.edit().putString(PREF_NIGHT_MODE, Streaming.nightMode.name).apply()
        }
        deint.onItemSelectedListener = selected({ it == Streaming.deint.ordinal }) { pos ->
            Streaming.deint = Streaming.Deint.entries[pos]
            prefs.edit().putString(PREF_DEINT, Streaming.deint.name).apply()
        }
        keepScreenOn.setOnCheckedChangeListener { _, on ->
            if (!showing) {
                Streaming.keepScreenOn = on
                prefs.edit().putBoolean(PREF_KEEP_SCREEN_ON, on).apply()
            }
        }
    }

    /** The controls from [Streaming]. */
    fun show() {
        showing = true
        fps.progress = Streaming.maxFps - Streaming.MIN_FPS
        fpsLabel.text = fpsText(Streaming.maxFps)
        // animate = false: the selection is set now, not on the next layout
        nightMode.setSelection(Streaming.nightMode.ordinal, false)
        deint.setSelection(Streaming.deint.ordinal, false)
        keepScreenOn.isChecked = Streaming.keepScreenOn
        showing = false
    }

    // A Spinner reports its selection again after a layout, also when set
    // from code: only a real change counts.
    private fun selected(current: (Int) -> Boolean, apply: (Int) -> Unit) = object : AdapterView.OnItemSelectedListener {
        override fun onItemSelected(parent: AdapterView<*>, view: View?, pos: Int, id: Long) {
            if (current(pos)) return
            apply(pos)
        }
        override fun onNothingSelected(parent: AdapterView<*>) {}
    }

    companion object {
        private const val PREF_FPS = "max_fps"
        private const val PREF_KEEP_SCREEN_ON = "keep_screen_on"
        private const val PREF_NIGHT_MODE = "night_mode"
        private const val PREF_DEINT = "deint"

        /** [Streaming]'s settings from [prefs], once at the start. */
        fun load(prefs: SharedPreferences) {
            Streaming.maxFps = prefs.getInt(PREF_FPS, Streaming.DEFAULT_FPS)
                .coerceIn(Streaming.MIN_FPS, Streaming.MAX_FPS)
            Streaming.keepScreenOn = prefs.getBoolean(PREF_KEEP_SCREEN_ON, false)
            Streaming.nightMode = NightMode.Setting.entries
                .firstOrNull { it.name == prefs.getString(PREF_NIGHT_MODE, null) } ?: NightMode.Setting.AUTO
            Streaming.deint = Streaming.Deint.entries
                .firstOrNull { it.name == prefs.getString(PREF_DEINT, null) } ?: Streaming.Deint.WEAVE
        }
    }
}
