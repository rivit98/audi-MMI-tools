package mmi3g.audistreaming

/** What the Android Auto mode ([AaService]) and the activity share: the MMI
 * link, the frame rate, the night mode and the MMI's deinterlacing
 * ([StreamOptions]). */
object Streaming {
    /** The open link to the MMI, set by the activity. */
    @Volatile var link: AccessoryLink? = null
    /** Frames a second at most, set by the activity (its slider). */
    @Volatile var maxFps = DEFAULT_FPS
    /** Hold the screen on while Android Auto runs, set by the activity (its checkbox). */
    @Volatile var keepScreenOn = false
    /** Android Auto's night mode ([NightMode]), set by the activity (its drop-down). */
    @Volatile var nightMode = NightMode.Setting.AUTO
    /** The MMI's deinterlacing of the picture, set by the activity (its drop-down). */
    @Volatile var deint = Deint.WEAVE

    /** In the order of res/values/strings.xml deint_modes; [wire] is the
     * STREAM_SETTINGS value the MMI acts on (`deint=`). */
    enum class Deint(val wire: String) { WEAVE("weave"), ODD_ONLY("odd") }

    const val DEFAULT_FPS = 25
    const val MIN_FPS = 1
    const val MAX_FPS = 25            // the MMI's stream runs at 25
    // The H.264 rate, fixed: the most the MMI takes (VIDEO_CAPS h264MaxKbit);
    // 6 Mbit/s looked no better, 2.5 can blur text
    const val BIT_RATE = 4_000_000
}
