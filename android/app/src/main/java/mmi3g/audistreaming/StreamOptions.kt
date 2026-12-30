package mmi3g.audistreaming

import android.content.SharedPreferences
import android.view.View
import android.widget.AdapterView
import android.widget.CompoundButton
import android.widget.Spinner

/**
 * The stream settings (res/layout/stream_options.xml): "Night mode"
 * and "Keep screen on", in [Streaming] for [AaService]. A change is saved in [prefs].
 */
class StreamOptions(
    root: View,
    private val prefs: SharedPreferences,
) {
    private val nightMode: Spinner = root.findViewById(R.id.night_mode)
    private val keepScreenOn: CompoundButton = root.findViewById(R.id.keep_screen_on)
    private var showing = false                    // set from [Streaming]: no echo

    init {
        show()
        nightMode.onItemSelectedListener = selected({ it == Streaming.nightMode.ordinal }) { pos ->
            Streaming.nightMode = NightMode.Setting.entries[pos]
            prefs.edit().putString(PREF_NIGHT_MODE, Streaming.nightMode.name).apply()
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
        // animate = false: the selection is set now, not on the next layout
        nightMode.setSelection(Streaming.nightMode.ordinal, false)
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
        private const val PREF_KEEP_SCREEN_ON = "keep_screen_on"
        private const val PREF_NIGHT_MODE = "night_mode"

        /** [Streaming]'s settings from [prefs], once at the start. */
        fun load(prefs: SharedPreferences) {
            Streaming.keepScreenOn = prefs.getBoolean(PREF_KEEP_SCREEN_ON, false)
            Streaming.nightMode = NightMode.Setting.entries
                .firstOrNull { it.name == prefs.getString(PREF_NIGHT_MODE, null) } ?: NightMode.Setting.AUTO
        }
    }
}
